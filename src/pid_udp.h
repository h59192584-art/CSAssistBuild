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
    double maxLeadPx=12.0;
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
    uint64_t reversalCount_=0;
    double lastPterm_=0.0,lastIterm_=0.0,lastDterm_=0.0;
    double lastIntegralState_=0.0,lastCommanded_=0.0,lastOutput_=0.0;
    bool lastDirectionBrakeTriggered_=false;
    bool lastOutputReversalBrakeTriggered_=false;
    bool lastDeadzoneTriggered_=false;
    bool hasPrevious_=false;
public:
    void reset() {
        integral_=0.0;
        previousError_=0.0;
        previousOutput_=0.0;
        filteredDerivative_=0.0;
        lastAdaptiveAlpha_=0.0;
        reversalCount_=0;
        lastPterm_=lastIterm_=lastDterm_=0.0;
        lastIntegralState_=lastCommanded_=lastOutput_=0.0;
        lastDirectionBrakeTriggered_=false;
        lastOutputReversalBrakeTriggered_=false;
        lastDeadzoneTriggered_=false;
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
        lastDirectionBrakeTriggered_=false;
        lastOutputReversalBrakeTriggered_=false;
        lastDeadzoneTriggered_=false;
        if(std::abs(error)<=std::max(0.0,settings.deadzone)) {
            reset();
            lastDeadzoneTriggered_=true;
            return 0.0;
        }

        if(settings.directionBrake&&hasPrevious_&&((error>0.0)!=(previousError_>0.0))) {
            reset();
            lastDirectionBrakeTriggered_=true;
        }
        const double derivativeRaw=hasPrevious_?(error-previousError_)/dt:0.0;
        const double derivativeTau=std::clamp(settings.derivativeFilterMs,1.0,100.0)/1000.0;
        const double derivativeAlpha=1.0-std::exp(-dt/derivativeTau);
        filteredDerivative_ += derivativeAlpha*(derivativeRaw-filteredDerivative_);

        // Do not retain integral accumulated against the current error direction.
        if(integral_*error<0.0)integral_=0.0;
        const double candidateIntegral=std::clamp(integral_+error*dt,-500.0,500.0);
        double raw=kp*error+ki*candidateIntegral+kd*filteredDerivative_;
        if(!std::isfinite(raw)) {
            reset();
            return 0.0;
        }

        // Conditional integration: do not wind the integral further into saturation.
        bool integralAccepted=true;
        if(settings.maxMove>0.0 &&
           ((raw>settings.maxMove && error>0.0) || (raw< -settings.maxMove && error<0.0))) {
            raw=kp*error+ki*integral_+kd*filteredDerivative_;
            integralAccepted=false;
        } else {
            integral_=candidateIntegral;
        }
        // Read-only decomposition of the exact terms used by the existing raw output.
        // These values are diagnostic only and never feed back into the controller.
        lastPterm_=kp*error;
        lastIterm_=ki*(integralAccepted?candidateIntegral:integral_);
        lastDterm_=kd*filteredDerivative_;
        lastIntegralState_=integral_;

        double commanded=raw;
        if(settings.maxMove>0.0)
            commanded=std::clamp(commanded,-settings.maxMove,settings.maxMove);
        commanded=std::clamp(commanded,-32767.0,32767.0);
        lastCommanded_=commanded;

        // Preserve the V1.43 smooth=alpha behaviour at 60 Hz as the calm-motion
        // baseline. During confident target motion, blend more of the new PID
        // command so the controller does not add a second, independent lag filter.
        const double userAlpha=std::clamp(settings.smooth,0.0,1.0);
        double alpha=(userAlpha>=1.0)?1.0:
            (userAlpha<=0.0?0.0:1.0-std::pow(1.0-userAlpha,dt/(1.0/60.0)));
        const double confidence=std::clamp(motionConfidence,0.0,1.0);
        if(userAlpha>0.0&&userAlpha<1.0&&confidence>0.0) {
            const double errorScale=std::max(6.0,std::abs(error)*0.35);
            const double velocityActivity=std::clamp(std::abs(motionVelocity)*dt/errorScale,0.0,1.0);
            const double accelerationActivity=std::clamp(
                std::abs(motionAcceleration)*dt*dt/2.0,0.0,1.0);
            double motionActivity=std::max(velocityActivity,accelerationActivity);
            if(motionReversal)motionActivity=std::max(motionActivity,0.85);
            const double responseBoost=0.70*confidence*motionActivity;
            alpha+= (1.0-alpha)*responseBoost;
        }

        // Never blend an old-direction output into a new-direction command.
        // The output restarts from zero, while the normal alpha still limits
        // the first step in the new direction.
        if(hasPrevious_&&previousOutput_*commanded < -0.05) {
            previousOutput_=0.0;
            lastOutputReversalBrakeTriggered_=true;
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
        lastOutput_=output;
        lastIntegralState_=integral_;
        hasPrevious_=true;
        return output;
    }

    double lastAdaptiveAlpha() const { return lastAdaptiveAlpha_; }
    uint64_t reversalCount() const { return reversalCount_; }
    double lastPterm() const { return lastPterm_; }
    double lastIterm() const { return lastIterm_; }
    double lastDterm() const { return lastDterm_; }
    double lastIntegralState() const { return lastIntegralState_; }
    double lastCommanded() const { return lastCommanded_; }
    double lastOutput() const { return lastOutput_; }
    bool directionBrakeTriggered() const { return lastDirectionBrakeTriggered_; }
    bool outputReversalBrakeTriggered() const { return lastOutputReversalBrakeTriggered_; }
    bool deadzoneTriggered() const { return lastDeadzoneTriggered_; }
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
    double lastVelocityDeltaX_=0.0,lastVelocityDeltaY_=0.0;
    double lastLeadX_=0.0,lastLeadY_=0.0;
    double lastLeadDeltaX_=0.0,lastLeadDeltaY_=0.0;
    bool lastHardOutlier_=false,lastReinitialized_=false;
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
        lastVelocityDeltaX_=lastVelocityDeltaY_=0.0;
        lastLeadX_=lastLeadY_=lastLeadDeltaX_=lastLeadDeltaY_=0.0;
        lastHardOutlier_=lastReinitialized_=false;
        reversingX_=reversingY_=false;
        motionConfidence_=0.0;
        lastFrameAt_={};
    }

    // Robust alpha-beta observer in screen coordinates. Huber weighting limits
    // isolated detector jumps. A measured axis reversal gets a faster observer
    // update, but a hard outlier cannot change the trusted velocity state.
    std::pair<double,double> update(double x,double y,
        std::chrono::steady_clock::time_point frameAt,double frameAgeMs,
        int classId,const PidSettings& settings,double downstreamLatencyMs=0.0) {
        lastVelocityDeltaX_=lastVelocityDeltaY_=0.0;
        lastLeadDeltaX_=lastLeadDeltaY_=0.0;
        lastHardOutlier_=false;
        lastReinitialized_=false;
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
        if(!valid_||classId!=classId_||dt<0.001||dt>0.20||jump>80.0) {
            const bool hadObserverState=valid_;
            const double priorVelocityX=velocityX_,priorVelocityY=velocityY_;
            const double priorLeadX=lastLeadX_,priorLeadY=lastLeadY_;
            lastReinitialized_=true;
            valid_=true;classId_=classId;lastX_=x;lastY_=y;
            lastVelocityDeltaX_=hadObserverState?-priorVelocityX:0.0;
            lastVelocityDeltaY_=hadObserverState?-priorVelocityY:0.0;
            lastLeadDeltaX_=-priorLeadX;lastLeadDeltaY_=-priorLeadY;
            lastLeadX_=lastLeadY_=0.0;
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
            lastHardOutlier_=true;
            lastRobustWeight_=0.0;
            motionConfidence_=0.0;
            reversingX_=reversingY_=false;
            if(!settings.predictionEnabled) {
                lastLeadDeltaX_=-lastLeadX_;lastLeadDeltaY_=-lastLeadY_;
                lastLeadX_=lastLeadY_=0.0;
                return {x,y};
            }
            double leadX=velocityX_*lastHorizonMs_/1000.0;
            double leadY=velocityY_*lastHorizonMs_/1000.0;
            const double leadLimit=std::clamp(settings.maxLeadPx,0.0,64.0);
            const double leadLength=std::hypot(leadX,leadY);
            if(leadLength>leadLimit&&leadLength>0.0) {
                const double scale=leadLimit/leadLength;leadX*=scale;leadY*=scale;
            }
            lastLeadDeltaX_=leadX-lastLeadX_;lastLeadDeltaY_=leadY-lastLeadY_;
            lastLeadX_=leadX;lastLeadY_=leadY;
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
        lastVelocityDeltaX_=velocityX_-oldVelocityX;
        lastVelocityDeltaY_=velocityY_-oldVelocityY;

        const double boundedResidual=std::min(innovation*innovation,gate*gate);
        residualVariance_=std::clamp(0.90*residualVariance_+
            0.10*boundedResidual,4.0,400.0);
        lastX_=x;lastY_=y;lastFrameAt_=frameAt;

        if(!settings.predictionEnabled) {
            lastLeadDeltaX_=-lastLeadX_;lastLeadDeltaY_=-lastLeadY_;
            lastLeadX_=lastLeadY_=0.0;
            return {x,y};
        }
        double leadX=velocityX_*lastHorizonMs_/1000.0;
        double leadY=velocityY_*lastHorizonMs_/1000.0;
        const double leadLimit=std::clamp(settings.maxLeadPx,0.0,64.0);
        const double leadLength=std::hypot(leadX,leadY);
        if(leadLength>leadLimit&&leadLength>0.0) {
            const double scale=leadLimit/leadLength;leadX*=scale;leadY*=scale;
        }
        lastLeadDeltaX_=leadX-lastLeadX_;lastLeadDeltaY_=leadY-lastLeadY_;
        lastLeadX_=leadX;lastLeadY_=leadY;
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
    double velocityDeltaX() const { return lastVelocityDeltaX_; }
    double velocityDeltaY() const { return lastVelocityDeltaY_; }
    double leadDeltaX() const { return lastLeadDeltaX_; }
    double leadDeltaY() const { return lastLeadDeltaY_; }
    bool hardOutlier() const { return lastHardOutlier_; }
    bool reinitialized() const { return lastReinitialized_; }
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
    double lastPtermX()const{return pidX_.lastPterm();}
    double lastPtermY()const{return pidY_.lastPterm();}
    double lastItermX()const{return pidX_.lastIterm();}
    double lastItermY()const{return pidY_.lastIterm();}
    double lastDtermX()const{return pidX_.lastDterm();}
    double lastDtermY()const{return pidY_.lastDterm();}
    double lastIntegralStateX()const{return pidX_.lastIntegralState();}
    double lastIntegralStateY()const{return pidY_.lastIntegralState();}
    double lastOutputBeforeSmoothX()const{return pidX_.lastCommanded();}
    double lastOutputBeforeSmoothY()const{return pidY_.lastCommanded();}
    bool directionBrakeTriggeredX()const{return pidX_.directionBrakeTriggered();}
    bool directionBrakeTriggeredY()const{return pidY_.directionBrakeTriggered();}
    bool outputReversalBrakeTriggeredX()const{return pidX_.outputReversalBrakeTriggered();}
    bool outputReversalBrakeTriggeredY()const{return pidY_.outputReversalBrakeTriggered();}
    bool deadzoneTriggeredX()const{return pidX_.deadzoneTriggered();}
    bool deadzoneTriggeredY()const{return pidY_.deadzoneTriggered();}
    double quantizationResidualX()const{return fractionalX_;}
    double quantizationResidualY()const{return fractionalY_;}
    double lastAdaptiveAlphaX()const{return pidX_.lastAdaptiveAlpha();}
    double lastAdaptiveAlphaY()const{return pidY_.lastAdaptiveAlpha();}
    uint64_t pidReversalCount()const{return pidX_.reversalCount()+pidY_.reversalCount();}
    const PidSettings& settings()const{return settings_;}
};