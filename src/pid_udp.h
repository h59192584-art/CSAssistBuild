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
#include "robust_cv.h"

struct ClassAimSettings {
    bool enabled=false;
    int priority=100;              // lower number = higher priority
    double xRatio=0.50;            // point inside the detection box, 0..1
    double yRatio=0.50;
    double minConfidence=0.35;
};

struct RoiLeadProfile {
    double maxLeadPx=-1.0,activeLeadMs=-1.0,activeLeadMaxPx=-1.0,maxTargetSpeed=-1.0;
};
inline int nativeRoiProfileIndex(int w,int h) {
    return w!=h?-1:w==256?0:w==320?1:w==416?2:-1;
}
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
    bool robustObserverEnabled=true;
    bool activeLeadEnabled=true;
    double activeLeadMs=8.0; // extra horizon, not a measured delay
    double activeLeadMaxPx=24.0; // independent cap in actual ROI pixels
    std::array<RoiLeadProfile,3> roiLeadProfiles{};
    double latencyCompMs=8.0; // unmeasured downstream delay reserve; capture age and measured dispatch are separate.
    double maxPredictionMs=35.0; // shared cap for capture-age plus output-delay horizon.
    double maxLeadPx=32.0; // default lead budget; runtime configuration can choose 0..64 px.
    double velocityAlpha=0.35; // EMA alpha at a 10 ms / 100 Hz reference interval.
    double maxTargetSpeed=2500.0;
};
inline PidSettings nativeRoiSettings(PidSettings settings,int w,int h) {
    const int index=nativeRoiProfileIndex(w,h);
    if(index>=0){
        const auto& p=settings.roiLeadProfiles[static_cast<size_t>(index)];
        if(p.maxLeadPx>=0.0)settings.maxLeadPx=p.maxLeadPx;
        if(p.activeLeadMs>=0.0)settings.activeLeadMs=p.activeLeadMs;
        if(p.activeLeadMaxPx>=0.0)settings.activeLeadMaxPx=p.activeLeadMaxPx;
        if(p.maxTargetSpeed>=0.0)settings.maxTargetSpeed=p.maxTargetSpeed;
    }
    return settings;
}

struct MotionControlState {
    double velocityX=0.0,velocityY=0.0;             // screen pixels per second
    double accelerationX=0.0,accelerationY=0.0;     // screen pixels per second squared
    double confidence=0.0;                         // robust observer confidence, 0..1
    bool reversingX=false,reversingY=false;         // one-sample measured direction reversal
};

class BoundedPidAxis {
    double integral_=0.0;
    double previousError_=0.0;
    double previousFeedbackError_=0.0;
    double previousActiveLead_=0.0;
    bool hasPreviousFeedback_=false;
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
        previousFeedbackError_=0.0;hasPreviousFeedback_=false;
        previousActiveLead_=0.0;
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
                  bool motionReversal=false,
                  double feedbackError=std::numeric_limits<double>::quiet_NaN(),
                  bool feedbackValid=true,double feedbackDt=0.0,double activeLead=0.0) {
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

        // Differentiate measured feedback rather than the moving forecast.
        const bool separateFeedback=std::isfinite(feedbackError);
        if(!separateFeedback)feedbackError=error;
        feedbackDt=std::isfinite(feedbackDt)&&feedbackDt>0.0?std::clamp(feedbackDt,0.001,0.05):dt;
        if(settings.directionBrake&&feedbackValid&&hasPreviousFeedback_&&
           ((feedbackError>0.0)!=(previousFeedbackError_>0.0)))reset();
        const double derivativeRaw=feedbackValid&&hasPreviousFeedback_?
            (feedbackError-previousFeedbackError_)/feedbackDt:0.0;
        if(feedbackValid){previousFeedbackError_=feedbackError;hasPreviousFeedback_=true;}
        else hasPreviousFeedback_=false;
        const double derivativeTau=std::clamp(settings.derivativeFilterMs,1.0,100.0)/1000.0;
        const double derivativeAlpha=1.0-std::exp(-feedbackDt/derivativeTau);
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
            if(!separateFeedback&&lastStableTracking_&&base*derivativeTerm<0.0) {
                const double limit=0.50*std::abs(base);
                if(std::abs(derivativeTerm)>limit) {
                    lastDTermLimited_=true;
                    return std::copysign(limit,derivativeTerm);
                }
            }
            return derivativeTerm;
        };

        // Do not retain integral accumulated against the current error direction.
        // Intentional reference offset is part of the I setpoint, not D.
        // Drop accumulated bias when this mode enters/exits or changes sign.
        if(!separateFeedback||!feedbackValid||!std::isfinite(activeLead))activeLead=0.0;
        if((activeLead>0)!=(previousActiveLead_>0)||
           (activeLead<0)!=(previousActiveLead_<0))integral_=0.0;
        previousActiveLead_=activeLead;
        const double integralError=separateFeedback?feedbackError+activeLead:error;
        if(feedbackValid&&integral_*integralError<0.0)integral_=0.0;
        const double candidateIntegral=feedbackValid?std::clamp(integral_+integralError*feedbackDt,-500.0,500.0):integral_;
        double base=kp*error+ki*candidateIntegral;
        double effectiveD=boundedDerivative(base);
        double raw=base+effectiveD;
        if(!std::isfinite(raw)) {
            reset();
            return 0.0;
        }

        // Conditional integration: do not wind the integral further into saturation.
        if(settings.maxMove>0.0 &&
           ((raw>settings.maxMove && integralError>0.0) || (raw< -settings.maxMove && integralError<0.0))) {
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
            if(feedbackValid&&integral_*integralError<0.0)integral_=0.0;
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
    RobustCvAxis cvX_,cvY_;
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
    double activeLeadX_=0.0,activeLeadY_=0.0;
    double consistentMotionSec_=0.0,previousDirX_=0.0,previousDirY_=0.0;
    void clearActiveLead(){activeLeadX_=activeLeadY_=0.0;consistentMotionSec_=0.0;previousDirX_=previousDirY_=0.0;}
    bool reversingX_=false,reversingY_=false;
    double motionConfidence_=0.0;
    std::chrono::steady_clock::time_point lastFrameAt_{};
public:
    void reset() {
        valid_=false;classId_=-1;lastX_=lastY_=0.0;
        cvX_.reset(0.0);cvY_.reset(0.0);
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
        clearActiveLead();
        reversingX_=reversingY_=false;
        motionConfidence_=0.0;
        lastFrameAt_={};
    }

    // Retain a trusted track through a brief detector dropout. The caller
    // invokes this on no-target frames; after the bounded gap the state is cleared
    // so a later target cannot inherit stale velocity.
    bool expireIfStale(std::chrono::steady_clock::time_point frameAt,
                       double maxGapMs=50.0) {
        clearActiveLead(); // no observation: require fresh direction confirmation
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

        if(valid_&&classId==classId_&&frameAt<=lastFrameAt_) {
            clearActiveLead();
            lastRobustWeight_=0.0;motionConfidence_=0.0;
            reversingX_=reversingY_=false;
            return {lastX_,lastY_};
        }
        const double dx=x-lastX_,dy=y-lastY_;
        const double dt=valid_&&frameAt>lastFrameAt_
            ?std::chrono::duration<double>(frameAt-lastFrameAt_).count():0.0;
        const double jump=std::hypot(dx,dy);
        if(!valid_||classId!=classId_||dt<0.001||dt>0.050||jump>80.0) {
            clearActiveLead();
            valid_=true;classId_=classId;lastX_=x;lastY_=y;
            cvX_.reset(x);cvY_.reset(y);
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
            clearActiveLead();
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

        cvX_.update(x,dt,referenceAlpha,maxSpeed);
        cvY_.update(y,dt,referenceAlpha,maxSpeed);
        const bool robustActive=settings.predictionEnabled&&settings.robustObserverEnabled&&
            referenceAlpha<0.999&&cvX_.samples>=3;
        if(robustActive){
            velocityX_=cvX_.velocity;velocityY_=cvY_.velocity;
            if(reversingX_&&velocityX_*measuredVelocityX<0)velocityX_=0.0;
            if(reversingY_&&velocityY_*measuredVelocityY<0)velocityY_=0.0;
        }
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

        if(!settings.predictionEnabled){clearActiveLead();return {x,y};}
        double leadX=velocityX_*lastHorizonMs_/1000.0;
        double leadY=velocityY_*lastHorizonMs_/1000.0;
        // A confirmed one-sample reversal updates velocity immediately, but
        // halves only that axis' first extrapolation to reduce reversal overshoot.
        if(reversingX_) leadX*=0.5;
        if(reversingY_) leadY*=0.5;
        if(robustActive&&lastHorizonMs_>0.0){
            leadX+=cvX_.position-x;leadY+=cvY_.position-y;
        }
        const double leadLimit=std::clamp(settings.maxLeadPx,0.0,64.0);
        const double leadLength=std::hypot(leadX,leadY);
        if(leadLength>leadLimit&&leadLength>0.0) {
            const double scale=leadLimit/leadLength;leadX*=scale;leadY*=scale;
        }
        // Extra reference offset after baseline latency compensation.
        // Requires fresh, consistent observed motion; never reuse a bonus on stop,
        // reversal, rejected measurement, missing frame, or explicit zero cap.
        activeLeadX_=activeLeadY_=0.0;
        const double observedSpeed=std::hypot(measuredVelocityX,measuredVelocityY);
        const double estimatedSpeed=std::hypot(velocityX_,velocityY_);
        const bool enabled=settings.activeLeadEnabled&&settings.activeLeadMs>0.0&&
            settings.activeLeadMaxPx>0.0&&leadLimit>0.0;
        if(enabled&&dt<=0.030&&robustWeight>=0.85&&!reversingX_&&!reversingY_&&
           observedSpeed>=120.0&&observedSpeed<=maxSpeed*1.25&&estimatedSpeed>=120.0&&
           observedSpeed>=0.35*estimatedSpeed&&observedSpeed<=2.5*estimatedSpeed) {
            const double dirX=measuredVelocityX/observedSpeed,dirY=measuredVelocityY/observedSpeed;
            const double alignment=(dirX*velocityX_+dirY*velocityY_)/estimatedSpeed;
            if(alignment>=0.85) {
                if(consistentMotionSec_==0.0||dirX*previousDirX_+dirY*previousDirY_>=0.85)
                    consistentMotionSec_=std::min(0.12,consistentMotionSec_+dt);
                else consistentMotionSec_=dt;
                previousDirX_=dirX;previousDirY_=dirY;
                if(consistentMotionSec_>=0.025) {
                    const double magnitude=std::min(std::clamp(settings.activeLeadMaxPx,0.0,64.0),
                        std::min(estimatedSpeed,observedSpeed)*std::clamp(settings.activeLeadMs,0.0,20.0)/1000.0);
                    activeLeadX_=magnitude*velocityX_/estimatedSpeed;
                    activeLeadY_=magnitude*velocityY_/estimatedSpeed;
                }
            } else clearActiveLead();
        } else clearActiveLead();
        return {x+leadX+activeLeadX_,y+leadY+activeLeadY_};
    }

    double velocityX() const { return velocityX_; }
    double velocityY() const { return velocityY_; }
    double accelerationX() const { return accelerationX_; }
    double accelerationY() const { return accelerationY_; }
    double lastHorizonMs() const { return lastHorizonMs_; }
    double activeLeadX() const { return activeLeadX_; }
    double activeLeadY() const { return activeLeadY_; }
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
    PidSettings settings_;
    MotionControlState motionState_{};
    std::chrono::steady_clock::time_point lastUpdate_{},lastFeedbackFrame_{};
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
        lastUpdate_=lastFeedbackFrame_={};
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
                       std::chrono::steady_clock::time_point sourceCapturedAt,
                       double feedbackX=std::numeric_limits<double>::quiet_NaN(),
                       double feedbackY=std::numeric_limits<double>::quiet_NaN(),
                       bool feedbackValid=true,double activeLeadX=0.0,double activeLeadY=0.0) {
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
        const double feedbackDt=lastFeedbackFrame_.time_since_epoch().count()&&sourceCapturedAt>lastFeedbackFrame_?
            std::chrono::duration<double>(sourceCapturedAt-lastFeedbackFrame_).count():dt;
        lastFeedbackFrame_=sourceCapturedAt;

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
            motionState_.velocityX,motionState_.accelerationX,motionState_.confidence,motionState_.reversingX,feedbackX,feedbackValid,feedbackDt,activeLeadX);
        lastRawY_=pidY_.update(ey,dt,settings_.kpY,settings_.kiY,settings_.kdY,settings_,
            motionState_.velocityY,motionState_.accelerationY,motionState_.confidence,motionState_.reversingY,feedbackY,feedbackValid,feedbackDt,activeLeadY);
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
            settings_.derivativeFilterMs!=settings.derivativeFilterMs||
            settings_.predictionEnabled!=settings.predictionEnabled||
            settings_.robustObserverEnabled!=settings.robustObserverEnabled||
            settings_.activeLeadEnabled!=settings.activeLeadEnabled||settings_.activeLeadMs!=settings.activeLeadMs||
            settings_.activeLeadMaxPx!=settings.activeLeadMaxPx||
            settings_.latencyCompMs!=settings.latencyCompMs||settings_.maxPredictionMs!=settings.maxPredictionMs||
            settings_.maxLeadPx!=settings.maxLeadPx||settings_.velocityAlpha!=settings.velocityAlpha||
            settings_.maxTargetSpeed!=settings.maxTargetSpeed;
        settings_=settings;
        if(pidChanged||classChanged)reset();
    }

    void setOutputArmed(bool enabled){if(makcu_)makcu_->setArmed(enabled);}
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
    const PidSettings& settings()const{return settings_;}
};