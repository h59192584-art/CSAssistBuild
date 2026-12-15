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
#include "v3_adapter.h"

struct ClassAimSettings {
    bool enabled=false;
    int priority=100;              // lower number = higher priority
    double xRatio=0.50;            // point inside the detection box, 0..1
    double yRatio=0.50;
    double minConfidence=0.35;
};

struct PidSettings {
    V3Settings v3{};
    double kpX=0.12,kiX=0.0,kdX=0.0;
    double kpY=0.12,kiY=0.0,kdY=0.0;
    double deadzone=1.5;
    double maxMove=0.0; // 0 = no user-configured step clamp; packet remains int16-safe.
    bool directionBrake=false; // optional legacy full-state reset on error sign change.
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
    double latencyCompMs=8.0; // unmeasured downstream delay reserve; capture age and measured dispatch are separate.
    double maxPredictionMs=35.0; // shared cap for capture-age plus output-delay horizon.
    double maxLeadPx=32.0; // default lead budget; runtime configuration can choose 0..64 px.
    double velocityAlpha=0.35; // EMA alpha at a 10 ms / 100 Hz reference interval.
    double maxTargetSpeed=2500.0;
};

struct MotionControlState {
    double velocityX=0.0,velocityY=0.0;             // screen pixels per second
    double accelerationX=0.0,accelerationY=0.0;     // screen pixels per second squared
    double confidence=0.0;                         // robust observer confidence, 0..1
    bool reversingX=false,reversingY=false;         // one-sample measured direction reversal
};

class BoundedPidAxis {
    double integral_=0.0;
    double previousError_=0.0;
    double previousOutput_=0.0;
    double filteredDerivative_=0.0;
    double lastAdaptiveAlpha_=0.0;
    double lastEffectiveDTerm_=0.0;
    bool lastStableTracking_=false;
    bool lastDTermLimited_=false;
    uint64_t reversalCount_=0;
    bool hasPrevious_=false;
public:
    void reset() {
        integral_=0.0;
        previousError_=0.0;
        previousOutput_=0.0;
        filteredDerivative_=0.0;
        lastAdaptiveAlpha_=0.0;
        lastEffectiveDTerm_=0.0;
        lastStableTracking_=false;
        lastDTermLimited_=false;
        reversalCount_=0;
        hasPrevious_=false;
    }

    double update(double error,double dt,double kp,double ki,double kd,
                  const PidSettings& settings,double motionVelocity=0.0,
                  double motionAcceleration=0.0,double motionConfidence=0.0,
                  bool motionReversal=false) {
        if(!std::isfinite(error) || !std::isfinite(dt)) {
            reset();
            return 0.0;
        }
        if(!std::isfinite(motionVelocity))motionVelocity=0.0;
        if(!std::isfinite(motionAcceleration))motionAcceleration=0.0;
        if(!std::isfinite(motionConfidence))motionConfidence=0.0;
        dt=std::clamp(dt,0.001,0.05);
        if(std::abs(error)<=std::max(0.0,settings.deadzone)) {
            reset();
            return 0.0;
        }

        if(settings.directionBrake&&hasPrevious_&&((error>0.0)!=(previousError_>0.0)))reset();
        const double derivativeRaw=hasPrevious_?(error-previousError_)/dt:0.0;
        const double derivativeTau=std::clamp(settings.derivativeFilterMs,1.0,100.0)/1000.0;
        const double derivativeAlpha=1.0-std::exp(-dt/derivativeTau);
        filteredDerivative_ += derivativeAlpha*(derivativeRaw-filteredDerivative_);

        const double confidence=std::clamp(motionConfidence,0.0,1.0);
        const double errorScale=std::max(6.0,std::abs(error)*0.35);
        const double velocityActivity=std::clamp(std::abs(motionVelocity)*dt/errorScale,0.0,1.0);
        const double accelerationActivity=std::clamp(
            std::abs(motionAcceleration)*dt*dt/2.0,0.0,1.0);
        double motionActivity=std::max(velocityActivity,accelerationActivity);
        if(motionReversal)motionActivity=std::max(motionActivity,0.85);

        // V1.47.6: a confident, high-velocity, non-reversing track is a
        // sustained pursuit case. Do not wait for a reversal before lifting
        // the smoothing floor; this specifically removes steady-direction lag.
        lastStableTracking_=confidence>=0.70&&!motionReversal&&velocityActivity>=0.35;
        lastDTermLimited_=false;

        // During stable pursuit, derivative damping may oppose P+I, but it
        // must not cancel more than half of that tracking command or reverse it.
        const double derivativeTerm=kd*filteredDerivative_;
        auto boundedDerivative=[&](double base) {
            if(lastStableTracking_&&base*derivativeTerm<0.0) {
                const double limit=0.50*std::abs(base);
                if(std::abs(derivativeTerm)>limit) {
                    lastDTermLimited_=true;
                    return std::copysign(limit,derivativeTerm);
                }
            }
            return derivativeTerm;
        };

        // Do not retain integral accumulated against the current error direction.
        if(integral_*error<0.0)integral_=0.0;
        const double candidateIntegral=std::clamp(integral_+error*dt,-500.0,500.0);
        double base=kp*error+ki*candidateIntegral;
        double effectiveD=boundedDerivative(base);
        double raw=base+effectiveD;
        if(!std::isfinite(raw)) {
            reset();
            return 0.0;
        }

        // Conditional integration: do not wind the integral further into saturation.
        if(settings.maxMove>0.0 &&
           ((raw>settings.maxMove && error>0.0) || (raw< -settings.maxMove && error<0.0))) {
            base=kp*error+ki*integral_;
            effectiveD=boundedDerivative(base);
            raw=base+effectiveD;
        } else {
            integral_=candidateIntegral;
        }
        lastEffectiveDTerm_=effectiveD;

        double commanded=raw;
        if(settings.maxMove>0.0)
            commanded=std::clamp(commanded,-settings.maxMove,settings.maxMove);
        commanded=std::clamp(commanded,-32767.0,32767.0);

        // Preserve the V1.43 smooth=alpha behaviour at 60 Hz as the calm-motion
        // baseline. During confident target motion, blend more of the new PID
        // command so the controller does not add a second, independent lag filter.
        const double userAlpha=std::clamp(settings.smooth,0.0,1.0);
        double alpha=(userAlpha>=1.0)?1.0:
            (userAlpha<=0.0?0.0:1.0-std::pow(1.0-userAlpha,dt/(1.0/60.0)));
        if(userAlpha>0.0&&userAlpha<1.0&&confidence>0.0) {
            const double responseBoost=0.70*confidence*motionActivity;
            alpha+= (1.0-alpha)*responseBoost;
        }
        if(lastStableTracking_&&userAlpha>0.0)
            alpha=std::max(alpha,0.75);

        // Never blend an old-direction output into a new-direction command.
        // The output restarts from zero, while the normal alpha still limits
        // the first step in the new direction.
        if(hasPrevious_&&previousOutput_*commanded < -0.05) {
            previousOutput_=0.0;
            if(integral_*error<0.0)integral_=0.0;
            ++reversalCount_;
        }
        if(motionReversal&&confidence>=0.25&&userAlpha>0.0)
            alpha=std::max(alpha,0.80);

        lastAdaptiveAlpha_=std::clamp(alpha,0.0,1.0);
        const double output=lastAdaptiveAlpha_*commanded+
            (1.0-lastAdaptiveAlpha_)*previousOutput_;
        previousError_=error;
        previousOutput_=output;
        hasPrevious_=true;
        return output;
    }

    double lastAdaptiveAlpha() const { return lastAdaptiveAlpha_; }
    double lastEffectiveDTerm() const { return lastEffectiveDTerm_; }
    bool lastStableTracking() const { return lastStableTracking_; }
    bool lastDTermLimited() const { return lastDTermLimited_; }
    uint64_t reversalCount() const { return reversalCount_; }
};

// Bounded robust alpha-beta target observer. Capture age and downstream
// output delay are budgeted separately, then combined once under one horizon cap.
class TargetMotionPredictor {
    bool valid_=false;
    int classId_=-1;
    double lastX_=0.0,lastY_=0.0;
    double velocityX_=0.0,velocityY_=0.0;
    double accelerationX_=0.0,accelerationY_=0.0;
    double residualVariance_=4.0;
    double lastInnovationPx_=0.0;
    double lastRobustWeight_=1.0;
    double lastOutputLatencyMs_=0.0;
    double lastFrameAgeHorizonMs_=0.0;
    double lastOutputDelayHorizonMs_=0.0;
    double lastConfiguredLatencyMs_=0.0;
    double lastHorizonMs_=0.0;
    bool reversingX_=false,reversingY_=false;
    double motionConfidence_=0.0;
    std::chrono::steady_clock::time_point lastFrameAt_{};
public:
    void reset() {
        valid_=false;classId_=-1;lastX_=lastY_=0.0;
        velocityX_=velocityY_=0.0;
        accelerationX_=accelerationY_=0.0;
        residualVariance_=4.0;
        lastInnovationPx_=0.0;
        lastRobustWeight_=1.0;
        lastOutputLatencyMs_=0.0;
        lastFrameAgeHorizonMs_=0.0;
        lastOutputDelayHorizonMs_=0.0;
        lastConfiguredLatencyMs_=0.0;
        lastHorizonMs_=0.0;
        reversingX_=reversingY_=false;
        motionConfidence_=0.0;
        lastFrameAt_={};
    }

    // Retain a trusted track through a brief detector dropout. The caller
    // invokes this on no-target frames; after the bounded gap the state is cleared
    // so a later target cannot inherit stale velocity.
    bool expireIfStale(std::chrono::steady_clock::time_point frameAt,
                       double maxGapMs=50.0) {
        if(!valid_ || frameAt<=lastFrameAt_) return false;
        const double gapMs=std::chrono::duration<double,std::milli>(
            frameAt-lastFrameAt_).count();
        const double limit=std::clamp(
            std::isfinite(maxGapMs)?maxGapMs:50.0,1.0,200.0);
        if(gapMs<=limit) return false;
        reset();
        return true;
    }

    // Robust alpha-beta observer in screen coordinates. Huber weighting limits
    // isolated detector jumps. A measured axis reversal gets a faster observer
    // update, but a hard outlier cannot change the trusted velocity state.
    std::pair<double,double> update(double x,double y,
        std::chrono::steady_clock::time_point frameAt,double frameAgeMs,
        int classId,const PidSettings& settings,double downstreamLatencyMs=0.0) {
        if(!std::isfinite(x)||!std::isfinite(y)||!std::isfinite(frameAgeMs)) {
            reset();return {x,y};
        }

        const double dispatchMs=std::isfinite(downstreamLatencyMs)
            ?std::clamp(downstreamLatencyMs,0.0,40.0):0.0;
        lastOutputLatencyMs_=dispatchMs;
        const double maxSpeed=std::clamp(settings.maxTargetSpeed,50.0,10000.0);
        const double maxHorizonMs=std::clamp(settings.maxPredictionMs,0.0,80.0);

        // Capture-to-inference age and output-side delay are different sources.
        // The configured term is only an unmeasured downstream reserve; measured
        // MAKCU queue/write timing is added once and never folded into frame age.
        if(settings.predictionEnabled) {
            lastFrameAgeHorizonMs_=std::clamp(frameAgeMs,0.0,maxHorizonMs);
            lastConfiguredLatencyMs_=std::clamp(settings.latencyCompMs,0.0,80.0);
            const double remaining=std::max(0.0,maxHorizonMs-lastFrameAgeHorizonMs_);
            lastOutputDelayHorizonMs_=std::min(
                lastConfiguredLatencyMs_+dispatchMs,remaining);
            lastHorizonMs_=lastFrameAgeHorizonMs_+lastOutputDelayHorizonMs_;
        } else {
            lastFrameAgeHorizonMs_=0.0;
            lastConfiguredLatencyMs_=0.0;
            lastOutputDelayHorizonMs_=0.0;
            lastHorizonMs_=0.0;
        }

        const double dx=x-lastX_,dy=y-lastY_;
        const double dt=valid_&&frameAt>lastFrameAt_
            ?std::chrono::duration<double>(frameAt-lastFrameAt_).count():0.0;
        const double jump=std::hypot(dx,dy);
        if(!valid_||classId!=classId_||dt<0.001||dt>0.050||jump>80.0) {
            valid_=true;classId_=classId;lastX_=x;lastY_=y;
            lastFrameAt_=frameAt;velocityX_=velocityY_=0.0;
            accelerationX_=accelerationY_=0.0;
            residualVariance_=4.0;
            lastInnovationPx_=0.0;
            lastRobustWeight_=1.0;
            lastFrameAgeHorizonMs_=0.0;
            lastOutputDelayHorizonMs_=0.0;
            lastHorizonMs_=0.0;
            reversingX_=reversingY_=false;
            motionConfidence_=0.0;
            return {x,y};
        }

        const double predictedX=lastX_+velocityX_*dt;
        const double predictedY=lastY_+velocityY_*dt;
        const double innovationX=x-predictedX;
        const double innovationY=y-predictedY;
        const double innovation=std::hypot(innovationX,innovationY);
        const double gate=std::clamp(6.0+3.0*std::sqrt(residualVariance_),12.0,28.0);
        const double hardGate=std::max(2.0*gate,maxSpeed*dt*1.25);
        lastInnovationPx_=innovation;

        // Ignore one implausible observation without advancing the anchor.
        // The extrapolation uses only the last trusted velocity estimate.
        if(innovation>hardGate) {
            lastRobustWeight_=0.0;
            motionConfidence_=0.0;
            reversingX_=reversingY_=false;
            if(!settings.predictionEnabled)return {x,y};
            double leadX=velocityX_*lastHorizonMs_/1000.0;
            double leadY=velocityY_*lastHorizonMs_/1000.0;
            const double leadLimit=std::clamp(settings.maxLeadPx,0.0,64.0);
            const double leadLength=std::hypot(leadX,leadY);
            if(leadLength>leadLimit&&leadLength>0.0) {
                const double scale=leadLimit/leadLength;leadX*=scale;leadY*=scale;
            }
            return {predictedX+leadX,predictedY+leadY};
        }

        const double robustWeight=innovation>gate?gate/innovation:1.0;
        lastRobustWeight_=robustWeight;
        motionConfidence_=robustWeight;
        const double measuredVelocityX=dx/dt;
        const double measuredVelocityY=dy/dt;
        const double reversalThreshold=120.0;
        reversingX_=velocityX_*measuredVelocityX<0.0&&
            std::abs(velocityX_)>=reversalThreshold&&
            std::abs(measuredVelocityX)>=reversalThreshold&&robustWeight>=0.25;
        reversingY_=velocityY_*measuredVelocityY<0.0&&
            std::abs(velocityY_)>=reversalThreshold&&
            std::abs(measuredVelocityY)>=reversalThreshold&&robustWeight>=0.25;

        const double referenceAlpha=std::clamp(settings.velocityAlpha,0.01,1.0);
        const double alpha=referenceAlpha>=1.0?1.0:
            1.0-std::pow(1.0-referenceAlpha,dt/0.010);
        const double oldVelocityX=velocityX_,oldVelocityY=velocityY_;
        const double alphaX=reversingX_?1.0:alpha;
        const double alphaY=reversingY_?1.0:alpha;
        velocityX_+=alphaX*robustWeight*(innovationX/dt);
        velocityY_+=alphaY*robustWeight*(innovationY/dt);

        const double accelerationAlpha=1.0-std::exp(-dt/0.035);
        accelerationX_+=accelerationAlpha*((velocityX_-oldVelocityX)/dt-accelerationX_);
        accelerationY_+=accelerationAlpha*((velocityY_-oldVelocityY)/dt-accelerationY_);
        const double accelerationLimit=maxSpeed*50.0;
        accelerationX_=std::clamp(accelerationX_,-accelerationLimit,accelerationLimit);
        accelerationY_=std::clamp(accelerationY_,-accelerationLimit,accelerationLimit);

        const double speed=std::hypot(velocityX_,velocityY_);
        if(speed>maxSpeed) {
            const double scale=maxSpeed/speed;
            velocityX_*=scale;velocityY_*=scale;
        }

        const double boundedResidual=std::min(innovation*innovation,gate*gate);
        residualVariance_=std::clamp(0.90*residualVariance_+
            0.10*boundedResidual,4.0,400.0);
        lastX_=x;lastY_=y;lastFrameAt_=frameAt;

        if(!settings.predictionEnabled)return {x,y};
        double leadX=velocityX_*lastHorizonMs_/1000.0;
        double leadY=velocityY_*lastHorizonMs_/1000.0;
        // A confirmed one-sample reversal updates velocity immediately, but
        // halves only that axis' first extrapolation to reduce reversal overshoot.
        if(reversingX_) leadX*=0.5;
        if(reversingY_) leadY*=0.5;
        const double leadLimit=std::clamp(settings.maxLeadPx,0.0,64.0);
        const double leadLength=std::hypot(leadX,leadY);
        if(leadLength>leadLimit&&leadLength>0.0) {
            const double scale=leadLimit/leadLength;leadX*=scale;leadY*=scale;
        }
        return {x+leadX,y+leadY};
    }

    double velocityX() const { return velocityX_; }
    double velocityY() const { return velocityY_; }
    double accelerationX() const { return accelerationX_; }
    double accelerationY() const { return accelerationY_; }
    double lastHorizonMs() const { return lastHorizonMs_; }
    double lastFrameAgeHorizonMs() const { return lastFrameAgeHorizonMs_; }
    double lastOutputDelayHorizonMs() const { return lastOutputDelayHorizonMs_; }
    double lastConfiguredLatencyMs() const { return lastConfiguredLatencyMs_; }
    double innovationPx() const { return lastInnovationPx_; }
    double robustWeight() const { return lastRobustWeight_; }
    double residualVariance() const { return residualVariance_; }
    double outputLatencyMs() const { return lastOutputLatencyMs_; }
    MotionControlState controlState() const {
        return {velocityX_,velocityY_,accelerationX_,accelerationY_,
                motionConfidence_,reversingX_,reversingY_};
    }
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
#ifdef CSASSIST_V3_CONTROL
    V3Adapter v3_;
    std::chrono::steady_clock::time_point v3FrameAt_{};
    int modelInputSize_=416;
    // Frame-generation robust control inputs: the captured stream mixes real and
    // interpolated frames, so both the frame age and the sample spacing jitter from
    // frame to frame. Feeding the raw values makes V3's prediction horizon swing.
    double softLatencyEmaMs_=-1.0;
    double frameDtEma_=0.0;
    // AUTO-LEAD: closed-loop bias for the prediction horizon (ms).
    double leadBiasMs_=0.0;
    double lagAlongEmaMs_=0.0;
    double lastLeadTargetX_=0.0,lastLeadTargetY_=0.0;
    bool haveLeadSample_=false;
#endif
    PidSettings settings_;
    MotionControlState motionState_{};
    std::chrono::steady_clock::time_point lastUpdate_{};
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
    UdpPidSender(const std::string& comPort,uint32_t baud,PidSettings settings,unsigned pidRateHz=100,bool maskEnabled=false)
      : settings_(settings), makcu_(std::make_unique<MakcuSerialSender>(comPort,baud,pidRateHz,maskEnabled)) {}

    ~UdpPidSender() {
        if(socket_!=INVALID_SOCKET)closesocket(socket_);
        if(active_)WSACleanup();
    }

    UdpPidSender(const UdpPidSender&)=delete;
    UdpPidSender& operator=(const UdpPidSender&)=delete;

    void reset() {
        if(makcu_)makcu_->cancelPendingPid();
        pidX_.reset();
        pidY_.reset();
#ifdef CSASSIST_V3_CONTROL
        v3_.configure(settings_.v3);v3_.reset();v3FrameAt_={};
        softLatencyEmaMs_=-1.0;
        frameDtEma_=0.0;
        if(makcu_)makcu_->takeWrittenMoves();
#endif
        lastUpdate_={};
        fractionalX_=fractionalY_=0.0;
        lastDx_=lastDy_=0;
        lastRawX_=lastRawY_=0.0;
        lastErrorX_=lastErrorY_=0.0;
        motionState_={};
    }

    void setMotionContext(const MotionControlState& state) {
        auto finiteOrZero=[](double value) { return std::isfinite(value)?value:0.0; };
        motionState_.velocityX=std::clamp(finiteOrZero(state.velocityX),-100000.0,100000.0);
        motionState_.velocityY=std::clamp(finiteOrZero(state.velocityY),-100000.0,100000.0);
        motionState_.accelerationX=std::clamp(finiteOrZero(state.accelerationX),-10000000.0,10000000.0);
        motionState_.accelerationY=std::clamp(finiteOrZero(state.accelerationY),-10000000.0,10000000.0);
        motionState_.confidence=std::clamp(finiteOrZero(state.confidence),0.0,1.0);
        motionState_.reversingX=state.reversingX&&motionState_.confidence>=0.25;
        motionState_.reversingY=state.reversingY&&motionState_.confidence>=0.25;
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
        const double dt=lastUpdate_.time_since_epoch().count()
            ?std::chrono::duration<double>(now-lastUpdate_).count():0.01;
        lastUpdate_=now;

        const double ex=targetX-originX;
        const double ey=targetY-originY;
#ifdef CSASSIST_V3_CONTROL
        const double softwareFrameAgeMs=std::chrono::duration<double,std::milli>(now-sourceCapturedAt).count();
        V3Settings effectiveV3=settings_.v3;
        // Smooth the age over ~120 ms before deriving the prediction horizon.
        {
            const double raw=std::clamp(softwareFrameAgeMs,0.0,60.0);
            if(softLatencyEmaMs_<0.0)softLatencyEmaMs_=raw;
            else {
                // Asymmetric: rise fast when the real age grows (otherwise the
                // horizon under-predicts and the aim lags), fall slowly when a
                // jittery sample dips (that is what kept the aim from swaying).
                const double tau=(raw>softLatencyEmaMs_)?0.04:0.25;
                const double alpha=1.0-std::exp(-std::clamp(dt,0.001,0.05)/tau);
                softLatencyEmaMs_+=(raw-softLatencyEmaMs_)*alpha;
            }
        }
        // AUTO-LEAD: project the tracking error onto the target velocity. Its
        // time equivalent is how far the aim lags (+) or leads (-) the target.
        // A slow integral drives that to zero, so the tool stops trading sway
        // against lag by picking one smoothing constant.
        // The velocity must be the TARGET's velocity, not the error's rate of
        // change (the error also moves because of our own corrections).
        if(haveLeadSample_) {
            const double dtx=targetX-lastLeadTargetX_,dty=targetY-lastLeadTargetY_;
            if(dtx*dtx+dty*dty<150.0*150.0) {
                const double dts=std::clamp(dt,0.002,0.05);
                const double vtx=dtx/dts,vty=dty/dts;
                const double speed2=vtx*vtx+vty*vty;
                if(speed2>400.0) {
                    const double alongMs=((ex*vtx+ey*vty)/speed2)*1000.0;
                    lagAlongEmaMs_=0.85*lagAlongEmaMs_+
                        0.15*std::clamp(alongMs,-40.0,40.0);
                    leadBiasMs_=std::clamp(leadBiasMs_+
                        (dts/0.5)*lagAlongEmaMs_,-12.0,45.0);
                } else {
                    lagAlongEmaMs_*=0.9;
                }
            } else {
                lagAlongEmaMs_*=0.9;
            }
        }
        lastLeadTargetX_=targetX;lastLeadTargetY_=targetY;haveLeadSample_=true;
        effectiveV3.latencyMs=std::clamp(
            SoftwareLatencyWindow::resolveFrame(settings_.v3,softLatencyEmaMs_)+leadBiasMs_,
            0.0,200.0);
        effectiveV3.autoLatency=false; // resolved at entry for this frame
        effectiveV3.maxStep=V3Adapter::maxStepForModelInput(modelInputSize_);
        v3_.configure(effectiveV3);
        if(makcu_)for(const auto& record:makcu_->takeWrittenMoves())v3_.record(record.at,record.dx,record.dy);
        const double frameDtRaw=v3FrameAt_.time_since_epoch().count()&&sourceCapturedAt>v3FrameAt_?
            std::chrono::duration<double>(sourceCapturedAt-v3FrameAt_).count():dt;
        v3FrameAt_=sourceCapturedAt;
        // Smooth the spacing handed to the controller as well: interpolated samples
        // arrive at irregular phases, which made dt (and velocity) jump per frame.
        const double frameDtClamped=std::clamp(frameDtRaw,0.002,0.05);
        frameDtEma_=frameDtEma_==0.0?frameDtClamped:
            0.5*frameDtEma_+0.5*frameDtClamped;
        const auto out=v3_.update(ex,ey,now,frameDtEma_);
        lastRawX_=out.dx;lastRawY_=out.dy;lastErrorX_=ex;lastErrorY_=ey;
#else
        if(settings_.directionBrake) {
            if((ex>0.0)!=(lastErrorX_>0.0))fractionalX_=0.0;
            if((ey>0.0)!=(lastErrorY_>0.0))fractionalY_=0.0;
        }
        lastErrorX_=ex;
        lastErrorY_=ey;

        const double previousRawX=lastRawX_,previousRawY=lastRawY_;
        lastRawX_=pidX_.update(ex,dt,settings_.kpX,settings_.kiX,settings_.kdX,settings_,
            motionState_.velocityX,motionState_.accelerationX,motionState_.confidence,motionState_.reversingX);
        lastRawY_=pidY_.update(ey,dt,settings_.kpY,settings_.kiY,settings_.kdY,settings_,
            motionState_.velocityY,motionState_.accelerationY,motionState_.confidence,motionState_.reversingY);
        if(previousRawX*lastRawX_<-0.05)fractionalX_=0.0;
        if(previousRawY*lastRawY_<-0.05)fractionalY_=0.0;

        if(std::abs(ex)<=std::max(0.0,settings_.deadzone))fractionalX_=0.0;
        if(std::abs(ey)<=std::max(0.0,settings_.deadzone))fractionalY_=0.0;
#endif

        const int dx=quantize(lastRawX_,fractionalX_);
        const int dy=quantize(lastRawY_,fractionalY_);
        lastDx_=dx;
        lastDy_=dy;

        // No target/zero movement means no datagram. Fractional residuals are
        // retained so sub-pixel PID output can accumulate into a real step.
        if(dx==0&&dy==0)
            return UdpSendResult::NoMovement;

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
#ifdef CSASSIST_V3_CONTROL
            v3_.record(clock::now(),dx,dy);
#endif
            ++packetsSent_;
            return UdpSendResult::Sent;
        }
        return UdpSendResult::Failed;
    }

#ifdef CSASSIST_V3_CONTROL
    void setModelInputSize(int size) { modelInputSize_=(size==256||size==320||size==416||size==512||size==640)?size:416; }
    double v3EffectiveLatencyMs()const{return v3_.effectiveLatencyMs();}
    size_t v3LatencySampleCount()const{return v3_.latencySampleCount();}
    double v3MaxStepLimit()const{return v3_.effectiveMaxStep();}
#endif
    void updateSettings(const PidSettings& settings) {
        bool classChanged=false;
        for(size_t i=0;i<settings_.classes.size();++i) {
            const auto& a=settings_.classes[i];const auto& b=settings.classes[i];
            if(a.enabled!=b.enabled||a.priority!=b.priority||a.xRatio!=b.xRatio||
               a.yRatio!=b.yRatio||a.minConfidence!=b.minConfidence) {
                classChanged=true;break;
            }
        }
        const bool pidChanged=settings_.v3!=settings.v3||settings_.kpX!=settings.kpX||settings_.kiX!=settings.kiX||
            settings_.kdX!=settings.kdX||settings_.kpY!=settings.kpY||
            settings_.kiY!=settings.kiY||settings_.kdY!=settings.kdY||
            settings_.deadzone!=settings.deadzone||settings_.maxMove!=settings.maxMove||
            settings_.smooth!=settings.smooth||settings_.directionBrake!=settings.directionBrake||
            settings_.derivativeFilterMs!=settings.derivativeFilterMs;
        settings_=settings;
        if(pidChanged||classChanged)reset();
    }

    void configureTrigger(bool enabled,double zone,int delayMs,int holdMs,int cooldownMs) {
        if(makcu_)makcu_->configureTrigger(enabled,zone,delayMs,holdMs,cooldownMs);
    }
    void requestTrigger(std::chrono::steady_clock::time_point now) noexcept {
        if(makcu_)makcu_->requestTrigger(now);
    }
    void cancelTrigger() noexcept {if(makcu_)makcu_->cancelTrigger();}
    void setOutputArmed(bool enabled){if(makcu_)makcu_->setArmed(enabled);}
    void shutdownPhysicalMask() noexcept {if(makcu_)makcu_->shutdownPhysicalMask();}
    void publishPhysicalObservation(bool found,std::chrono::steady_clock::time_point captured) noexcept {if(makcu_)makcu_->publishPhysicalObservation(found,captured);}
    uint64_t outputCancelled()const{return makcu_?makcu_->cancelled():0;}
    void setPuzzleArmed(bool enabled){if(makcu_)makcu_->setPuzzleArmed(enabled);}
    bool sendPuzzleMove(int dx,int dy){return makcu_&&makcu_->sendPuzzleMove(dx,dy);}
    uint64_t puzzleAccepted()const{return makcu_?makcu_->puzzleAccepted():0;}
    uint64_t puzzleWritten()const{return makcu_?makcu_->puzzleWritten():0;}
    uint64_t puzzleCancelled()const{return makcu_?makcu_->puzzleCancelled():0;}
    uint64_t puzzleQueueDepth()const{return makcu_?makcu_->puzzleQueueDepth():0;}
    uint64_t puzzleMaxQueueDepth()const{return makcu_?makcu_->puzzleMaxQueueDepth():0;}
    uint64_t puzzleBackpressure()const{return makcu_?makcu_->puzzleBackpressure():0;}
    uint64_t puzzleLateWrites()const{return makcu_?makcu_->puzzleLateWrites():0;}
    double puzzleQueueWaitEmaMs()const{return makcu_?makcu_->puzzleQueueWaitEmaMs():0.0;}
    bool isDirectMakcu()const{return static_cast<bool>(makcu_);}
    uint32_t makcuBaud()const{return makcu_?makcu_->baud():0;}
    unsigned makcuPidRateHz()const{return makcu_?makcu_->pidRateHz():0;}
    bool outputFailed()const{return makcu_?makcu_->failed():false;}
    uint64_t outputAccepted()const{return makcu_?makcu_->accepted():packetsSent_;}
    uint64_t outputWritten()const{return makcu_?makcu_->written():packetsSent_;}
    uint64_t outputExpired()const{return makcu_?makcu_->expired():0;}
    uint64_t outputWriteErrors()const{return makcu_?makcu_->writeErrors():0;}
    MakcuTimingSnapshot outputTimingSnapshotAndClear() {
        return makcu_?makcu_->timingSnapshotAndClear():MakcuTimingSnapshot{};
    }
    // Host-side serial queue wait + WriteFile call; not a device ACK.
    double estimatedDispatchLatencyMs() const {
        return makcu_?makcu_->estimatedDispatchLatencyMs():0.0;
    }
    uint64_t packetsSent()const{return packetsSent_;}
    int lastDx()const{return lastDx_;}
    int lastDy()const{return lastDy_;}
    double lastErrorX()const{return lastErrorX_;}
    double lastErrorY()const{return lastErrorY_;}
    double lastRawX()const{return lastRawX_;}
    double lastRawY()const{return lastRawY_;}
    double lastAdaptiveAlphaX()const{return pidX_.lastAdaptiveAlpha();}
    double lastAdaptiveAlphaY()const{return pidY_.lastAdaptiveAlpha();}
    double lastEffectiveDTermX()const{return pidX_.lastEffectiveDTerm();}
    double lastEffectiveDTermY()const{return pidY_.lastEffectiveDTerm();}
    bool lastStableTrackingX()const{return pidX_.lastStableTracking();}
    bool lastStableTrackingY()const{return pidY_.lastStableTracking();}
    bool lastDTermLimitedX()const{return pidX_.lastDTermLimited();}
    bool lastDTermLimitedY()const{return pidY_.lastDTermLimited();}
    uint64_t pidReversalCount()const{return pidX_.reversalCount()+pidY_.reversalCount();}
    #ifdef CSASSIST_V3_CONTROL
    const PredictiveController::AxisDiag& v3DiagX()const{return v3_.diagX();}
    const PredictiveController::AxisDiag& v3DiagY()const{return v3_.diagY();}
#endif
    const PidSettings& settings()const{return settings_;}
};