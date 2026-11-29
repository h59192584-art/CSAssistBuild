#pragma once
#include <chrono>
#include <cstdint>
#include <algorithm>
#include <cmath>
struct V3Settings {
    double kpX=0.5,kpY=0.5,scaleX=1.0,scaleY=1.0;
    double latencyMs=20.0,inFlightLatencyMs=50.0,predictMs=20.0,maxStep=100.0,gainRate=0.30;
    int latencyWindow=31;
    bool autoLatency=true,autoMaxStep=true;
    bool ffX=true,ffY=false;
    bool operator==(const V3Settings&) const = default;
};
#ifdef CSASSIST_V3_CONTROL
#include "PredictiveController.h"
class V3Adapter {
    PredictiveController core_;
public:
    static uint64_t timestamp(std::chrono::steady_clock::time_point t) {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(t.time_since_epoch()).count());
    }
    void configure(const V3Settings& s) {
        core_.SetKpX(s.kpX);core_.SetKpY(s.kpY);core_.SetScaleX(s.scaleX);core_.SetScaleY(s.scaleY);
        core_.SetPredictionLatencyMs(s.latencyMs);core_.SetInFlightLatencyMs(s.inFlightLatencyMs);core_.SetPredictMs(s.predictMs);
        core_.SetMaxStepLimit(s.maxStep);core_.SetGainRate(s.gainRate);
        core_.SetFeedforwardX(s.ffX);core_.SetFeedforwardY(s.ffY);
    }
    void reset(){core_.Reset();}
    void record(std::chrono::steady_clock::time_point t,double x,double y){core_.NotifyInjected(timestamp(t),x,y);}
    PredictiveController::Move2D update(double x,double y,
        std::chrono::steady_clock::time_point sampleAt,
        std::chrono::steady_clock::time_point now,double dt){
        return core_.Update(x,y,timestamp(sampleAt),timestamp(now),dt);
    }
    PredictiveController::Move2D update(double x,double y,
        std::chrono::steady_clock::time_point now,double dt){
        return core_.Update(x,y,timestamp(now),dt);
    }
    const PredictiveController::AxisDiag& diagX()const{return core_.DiagX();}
    const PredictiveController::AxisDiag& diagY()const{return core_.DiagY();}
};
#endif
