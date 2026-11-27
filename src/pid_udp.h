#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
// V1.25: time-adaptive PID filtering, anti-windup, crosshair-relative error, and zero-delta suppression.
// Direct-cable LAN packet: CSCTRL2|sequence|dx|dy|sender_unix_ms.
// No firing, keyboard injection, process memory inspection or anti-cheat interaction.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>
#include <string>
#include "makcu_serial.h"

struct ClassAimSettings {
    bool enabled=false;
    int priority=100;              // lower number = higher priority
    double xRatio=0.50;            // point inside the detection box, 0..1
    double yRatio=0.50;
    double minConfidence=0.35;
};

struct PidSettings {
    double kpX=0.12,kiX=0.0,kdX=0.0;
    double kpY=0.12,kiY=0.0,kdY=0.0;
    double deadzone=1.5;
    double maxMove=0.0; // 0 = no user-configured step clamp; packet remains int16-safe.
    bool directionBrake=false; // optional stability guard; legacy behavior remains default.
    double smooth=0.45; // EMA alpha calibrated at 60 Hz; converted to time-adaptive alpha.
    double derivativeFilterMs=8.0;
    double minConfidence=0.35; // global floor; class threshold may be stricter
    std::array<ClassAimSettings,7> classes{{
        {true,  2,0.50,0.30,0.35}, // 0 BODY
        {true,  1,0.50,0.50,0.35}, // 1 HEAD
        {false,100,0.50,0.50,0.35}, // 2 TEAMMATE
        {false,100,0.50,0.50,0.35}, // 3 AI
        {false,100,0.50,0.50,0.35}, // 4 TOOL
        {false,100,0.50,0.50,0.35}, // 5 DOWN
        {false,100,0.50,0.50,0.35}  // 6 FYB
    }};
    // Timestamp-based lead compensation. It predicts only the measured target
    // motion over the observed frame age plus a small downstream-latency budget.
    bool predictionEnabled=true;
    double latencyCompMs=8.0;
    double maxPredictionMs=35.0;
    double maxLeadPx=12.0;
    double velocityAlpha=0.35; // EMA alpha at a 10 ms / 100 Hz reference interval.
    double maxTargetSpeed=2500.0;
};

class BoundedPidAxis {
    double integral_=0.0;
    double previousError_=0.0;
    double previousOutput_=0.0;
    double filteredDerivative_=0.0;
    bool hasPrevious_=false;
public:
    void reset() {
        integral_=0.0;
        previousError_=0.0;
        previousOutput_=0.0;
        filteredDerivative_=0.0;
        hasPrevious_=false;
    }

    double update(double error,double dt,double kp,double ki,double kd,
                  const PidSettings& settings) {
        if(!std::isfinite(error) || !std::isfinite(dt)) {
            reset();
            return 0.0;
        }
        dt=std::clamp(dt,0.001,0.10);
        if(std::abs(error)<=std::max(0.0,settings.deadzone)) {
            reset();
            return 0.0;
        }

        if(settings.directionBrake&&hasPrevious_&&((error>0.0)!=(previousError_>0.0)))reset();
        const double derivativeRaw=hasPrevious_?(error-previousError_)/dt:0.0;
        const double derivativeTau=std::clamp(settings.derivativeFilterMs,1.0,100.0)/1000.0;
        const double derivativeAlpha=1.0-std::exp(-dt/derivativeTau);
        filteredDerivative_ += derivativeAlpha*(derivativeRaw-filteredDerivative_);

        const double candidateIntegral=std::clamp(integral_+error*dt,-500.0,500.0);
        double raw=kp*error+ki*candidateIntegral+kd*filteredDerivative_;
        if(!std::isfinite(raw)) {
            reset();
            return 0.0;
        }

        // Conditional integration: do not wind the integral further into saturation.
        if(settings.maxMove>0.0 &&
           ((raw>settings.maxMove && error>0.0) || (raw< -settings.maxMove && error<0.0))) {
            raw=kp*error+ki*integral_+kd*filteredDerivative_;
        } else {
            integral_=candidateIntegral;
        }

        double commanded=raw;
        if(settings.maxMove>0.0)
            commanded=std::clamp(commanded,-settings.maxMove,settings.maxMove);
        commanded=std::clamp(commanded,-32767.0,32767.0);

        // Preserve the old smooth=alpha behaviour at 60 Hz while making it
        // independent of inference FPS.
        const double userAlpha=std::clamp(settings.smooth,0.0,1.0);
        const double alpha=(userAlpha>=1.0)?1.0:
            (userAlpha<=0.0?0.0:1.0-std::pow(1.0-userAlpha,dt/(1.0/60.0)));
        const double output=alpha*commanded+(1.0-alpha)*previousOutput_;
        previousError_=error;
        previousOutput_=output;
        hasPrevious_=true;
        return output;
    }
};

// Bounded alpha-beta style target-motion extrapolator. Unlike accumulated
// per-frame offsets, this uses capture timestamps, so the prediction horizon
// remains stable when WGC/inference FPS changes.
class TargetMotionPredictor {
    bool valid_=false;
    int classId_=-1;
    double lastX_=0.0,lastY_=0.0;
    double velocityX_=0.0,velocityY_=0.0;
    double lastHorizonMs_=0.0;
    std::chrono::steady_clock::time_point lastFrameAt_{};
public:
    void reset() {
        valid_=false;classId_=-1;lastX_=lastY_=0.0;
        velocityX_=velocityY_=0.0;lastHorizonMs_=0.0;lastFrameAt_={};
    }

    std::pair<double,double> update(double x,double y,
        std::chrono::steady_clock::time_point frameAt,double frameAgeMs,
        int classId,const PidSettings& settings) {
        if(!std::isfinite(x)||!std::isfinite(y)||!std::isfinite(frameAgeMs)) {
            reset();return {x,y};
        }
        const double dx=x-lastX_,dy=y-lastY_;
        const double dt=valid_&&frameAt>lastFrameAt_
            ?std::chrono::duration<double>(frameAt-lastFrameAt_).count():0.0;
        const double jump=std::hypot(dx,dy);
        if(!valid_||classId!=classId_||dt<0.001||dt>0.20||jump>80.0) {
            valid_=true;classId_=classId;lastX_=x;lastY_=y;
            lastFrameAt_=frameAt;velocityX_=velocityY_=0.0;lastHorizonMs_=0.0;
            return {x,y};
        }

        double rawVx=dx/dt,rawVy=dy/dt;
        const double maxSpeed=std::clamp(settings.maxTargetSpeed,50.0,10000.0);
        const double rawSpeed=std::hypot(rawVx,rawVy);
        if(rawSpeed>maxSpeed) {
            const double scale=maxSpeed/rawSpeed;rawVx*=scale;rawVy*=scale;
        }
        // velocityAlpha is defined at a 10 ms reference interval (100 Hz).
        // Convert it to the actual capture-frame dt so the filter time constant
        // is stable when WGC/inference FPS changes. At 100 Hz this is identical
        // to the previous V1.39 response.
        const double referenceAlpha=std::clamp(settings.velocityAlpha,0.01,1.0);
        const double alpha=referenceAlpha>=1.0?1.0:
            1.0-std::pow(1.0-referenceAlpha,dt/0.010);
        velocityX_+=alpha*(rawVx-velocityX_);
        velocityY_+=alpha*(rawVy-velocityY_);

        lastX_=x;lastY_=y;lastFrameAt_=frameAt;
        if(!settings.predictionEnabled) {
            lastHorizonMs_=0.0;
            return {x,y};
        }
        const double horizonMs=std::clamp(frameAgeMs+
            std::clamp(settings.latencyCompMs,0.0,80.0),0.0,
            std::clamp(settings.maxPredictionMs,0.0,80.0));
        lastHorizonMs_=horizonMs;
        double leadX=velocityX_*horizonMs/1000.0;
        double leadY=velocityY_*horizonMs/1000.0;
        const double leadLimit=std::clamp(settings.maxLeadPx,0.0,64.0);
        const double leadLength=std::hypot(leadX,leadY);
        if(leadLength>leadLimit&&leadLength>0.0) {
            const double scale=leadLimit/leadLength;leadX*=scale;leadY*=scale;
        }
        return {x+leadX,y+leadY};
    }

    double velocityX() const { return velocityX_; }
    double velocityY() const { return velocityY_; }
    double lastHorizonMs() const { return lastHorizonMs_; }
};

enum class UdpSendResult {
    Sent,
    NoMovement,
    Failed
};

class UdpPidSender {
    WSADATA wsa_{};
    SOCKET socket_=INVALID_SOCKET;
    sockaddr_in peer_{};
    uint64_t sequence_=0;
    uint64_t packetsSent_=0;
    bool active_=false;
    std::unique_ptr<MakcuSerialSender> makcu_;
    BoundedPidAxis pidX_,pidY_;
    PidSettings settings_;
    // Use the capture timestamp, not inference-completion time, for the
    // discrete controller interval. WGC/inference cadence can be irregular.
    std::chrono::steady_clock::time_point lastSourceFrameAt_{};
    double lastSampleDtMs_=0.0;
    double fractionalX_=0.0,fractionalY_=0.0;
    int lastDx_=0,lastDy_=0;
    double lastErrorX_=0.0,lastErrorY_=0.0;
    double lastRawX_=0.0,lastRawY_=0.0;

    static int quantize(double value,double& fraction) {
        if(!std::isfinite(value)) {
            fraction=0.0;
            return 0;
        }
        const double total=value+fraction;
        const double bounded=std::clamp(total,-32767.0,32767.0);
        const long rounded=std::lround(bounded);
        fraction=(bounded==total)?(total-static_cast<double>(rounded)):0.0;
        return static_cast<int>(rounded);
    }

public:
    UdpPidSender(const std::string& ip,int port,PidSettings settings)
      : settings_(settings) {
        if(port<=0||port>65535)throw std::runtime_error("Invalid UDP port");
        if(WSAStartup(MAKEWORD(2,2),&wsa_)!=0)
            throw std::runtime_error("Winsock startup failed");
        socket_=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
        if(socket_==INVALID_SOCKET) {
            WSACleanup();
            throw std::runtime_error("UDP socket failed");
        }
        peer_.sin_family=AF_INET;
        peer_.sin_port=htons(static_cast<u_short>(port));
        if(inet_pton(AF_INET,ip.c_str(),&peer_.sin_addr)!=1) {
            closesocket(socket_);
            socket_=INVALID_SOCKET;
            WSACleanup();
            throw std::runtime_error("Invalid receiver IPv4 address");
        }
        active_=true;
    }

    // Direct USB2/COM output. PID calculation is shared with the UDP backend.
    UdpPidSender(const std::string& comPort,uint32_t baud,PidSettings settings)
      : settings_(settings), makcu_(std::make_unique<MakcuSerialSender>(comPort,baud)) {}

    ~UdpPidSender() {
        if(socket_!=INVALID_SOCKET)closesocket(socket_);
        if(active_)WSACleanup();
    }

    UdpPidSender(const UdpPidSender&)=delete;
    UdpPidSender& operator=(const UdpPidSender&)=delete;

    void reset() {
        pidX_.reset();
        pidY_.reset();
        lastSourceFrameAt_={};
        lastSampleDtMs_=0.0;
        if(makcu_)makcu_->cancelPending();
        fractionalX_=fractionalY_=0.0;
        lastDx_=lastDy_=0;
        lastRawX_=lastRawY_=0.0;
        lastErrorX_=lastErrorY_=0.0;
    }

    UdpSendResult send(double targetX,double targetY,int width,int height) {
        if(width<=0||height<=0) { reset(); return UdpSendResult::Failed; }
        return send(targetX,targetY,static_cast<double>(width)*0.5,
                    static_cast<double>(height)*0.5);
    }

    UdpSendResult send(double targetX,double targetY,double originX,double originY) {
        return send(targetX,targetY,originX,originY,std::chrono::steady_clock::now());
    }

    UdpSendResult send(double targetX,double targetY,double originX,double originY,
                       std::chrono::steady_clock::time_point sourceCapturedAt) {
        using clock=std::chrono::steady_clock;
        if(!std::isfinite(targetX)||!std::isfinite(targetY)||
           !std::isfinite(originX)||!std::isfinite(originY)) {
            reset();
            return UdpSendResult::Failed;
        }

        const auto now=clock::now();
        const auto sampleAt=sourceCapturedAt.time_since_epoch().count()?sourceCapturedAt:now;
        double dt=0.01;
        if(lastSourceFrameAt_.time_since_epoch().count()) {
            if(sampleAt<=lastSourceFrameAt_) {
                // Out-of-order inference results must never move the controller
                // state backwards in time or emit a stale correction.
                reset();
                return UdpSendResult::NoMovement;
            }
            dt=std::chrono::duration<double>(sampleAt-lastSourceFrameAt_).count();
        }
        lastSourceFrameAt_=sampleAt;
        dt=std::clamp(dt,0.001,0.10);
        lastSampleDtMs_=dt*1000.0;

        const double ex=targetX-originX;
        const double ey=targetY-originY;
        if(settings_.directionBrake) {
            if((ex>0.0)!=(lastErrorX_>0.0))fractionalX_=0.0;
            if((ey>0.0)!=(lastErrorY_>0.0))fractionalY_=0.0;
        }
        lastErrorX_=ex;
        lastErrorY_=ey;

        lastRawX_=pidX_.update(ex,dt,settings_.kpX,settings_.kiX,settings_.kdX,settings_);
        lastRawY_=pidY_.update(ey,dt,settings_.kpY,settings_.kiY,settings_.kdY,settings_);

        if(std::abs(ex)<=std::max(0.0,settings_.deadzone))fractionalX_=0.0;
        if(std::abs(ey)<=std::max(0.0,settings_.deadzone))fractionalY_=0.0;

        const int dx=quantize(lastRawX_,fractionalX_);
        const int dy=quantize(lastRawY_,fractionalY_);
        lastDx_=dx;
        lastDy_=dy;

        // No target/zero movement means no datagram. Fractional residuals are
        // retained so sub-pixel PID output can accumulate into a real step.
        if(dx==0&&dy==0) {
            if(makcu_)makcu_->cancelPending();
            return UdpSendResult::NoMovement;
        }

        if(makcu_) {
            if(makcu_->sendMove(dx,dy,sourceCapturedAt)) {
                ++packetsSent_;
                return UdpSendResult::Sent; // accepted into bounded serial worker queue
            }
            return UdpSendResult::Failed;
        }

        const auto unixMs=std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        char packet[256]{};
        const int n=std::snprintf(packet,sizeof(packet),"CSCTRL2|%llu|%d|%d|%lld",
            static_cast<unsigned long long>(++sequence_),
            dx,dy,static_cast<long long>(unixMs));
        if(n<=0||n>=static_cast<int>(sizeof(packet)))
            return UdpSendResult::Failed;

        const int sent=sendto(socket_,packet,n,0,
            reinterpret_cast<const sockaddr*>(&peer_),sizeof(peer_));
        if(sent==n) {
            ++packetsSent_;
            return UdpSendResult::Sent;
        }
        return UdpSendResult::Failed;
    }

    void updateSettings(const PidSettings& settings) {
        bool classChanged=false;
        for(size_t i=0;i<settings_.classes.size();++i) {
            const auto& a=settings_.classes[i];const auto& b=settings.classes[i];
            if(a.enabled!=b.enabled||a.priority!=b.priority||a.xRatio!=b.xRatio||
               a.yRatio!=b.yRatio||a.minConfidence!=b.minConfidence) {
                classChanged=true;break;
            }
        }
        const bool pidChanged=settings_.kpX!=settings.kpX||settings_.kiX!=settings.kiX||
            settings_.kdX!=settings.kdX||settings_.kpY!=settings.kpY||
            settings_.kiY!=settings.kiY||settings_.kdY!=settings.kdY||
            settings_.deadzone!=settings.deadzone||settings_.maxMove!=settings.maxMove||
            settings_.smooth!=settings.smooth||settings_.directionBrake!=settings.directionBrake||
            settings_.derivativeFilterMs!=settings.derivativeFilterMs;
        settings_=settings;
        if(pidChanged||classChanged)reset();
    }

    void setOutputArmed(bool enabled){if(makcu_)makcu_->setArmed(enabled);}
    uint64_t outputCancelled()const{return makcu_?makcu_->cancelled():0;}
    uint64_t outputCoalesced(){return makcu_?makcu_->coalescedReplacements():0;}
    double lastSampleDtMs()const{return lastSampleDtMs_;}
    bool isDirectMakcu()const{return static_cast<bool>(makcu_);}
    uint32_t makcuBaud()const{return makcu_?makcu_->baud():0;}
    bool outputFailed()const{return makcu_?makcu_->failed():false;}
    uint64_t outputAccepted()const{return makcu_?makcu_->accepted():packetsSent_;}
    uint64_t outputWritten()const{return makcu_?makcu_->written():packetsSent_;}
    uint64_t outputExpired()const{return makcu_?makcu_->expired():0;}
    uint64_t outputWriteErrors()const{return makcu_?makcu_->writeErrors():0;}
    MakcuTimingSnapshot outputTimingSnapshotAndClear() {
        return makcu_?makcu_->timingSnapshotAndClear():MakcuTimingSnapshot{};
    }
    uint64_t packetsSent()const{return packetsSent_;}
    int lastDx()const{return lastDx_;}
    int lastDy()const{return lastDy_;}
    double lastErrorX()const{return lastErrorX_;}
    double lastErrorY()const{return lastErrorY_;}
    double lastRawX()const{return lastRawX_;}
    double lastRawY()const{return lastRawY_;}
    const PidSettings& settings()const{return settings_;}
};