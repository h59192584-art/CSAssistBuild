#pragma once
#include <chrono>
#include <cstdint>
#include <algorithm>
#include <cmath>
#include <array>
#include <cstddef>
struct V3Settings {
    double kpX=0.5,kpY=0.5,scaleX=1.0,scaleY=1.0;
    double latencyMs=50.0,predictMs=20.0,maxStep=100.0,gainRate=0.30;
    bool autoLatency=true;
    bool ffX=true,ffY=false;
    bool operator==(const V3Settings&) const = default;
};
#ifdef CSASSIST_V3_CONTROL
#include "PredictiveController.h"
class V3Adapter {
    PredictiveController core_;
    using Clock=std::chrono::steady_clock;
    std::array<double,31> latencySamples_{};
    std::array<Clock::time_point,31> latencyTimes_{};
    size_t latencyHead_=0,latencyCount_=0;
    double autoLatencyMs_=50.0,effectiveLatencyMs_=50.0,effectiveMaxStep_=100.0;
    bool autoLatencyReady_=false;
    // Timestamped rolling window: stale measurements must not survive a pause.
    void refreshLatency(Clock::time_point now){
        const size_t n=latencySamples_.size();
        if(latencyCount_&&now<latencyTimes_[(latencyHead_+n-1)%n]){latencyHead_=0;latencyCount_=0;}
        while(latencyCount_&&now-latencyTimes_[(latencyHead_+n-latencyCount_)%n]>std::chrono::seconds(2))--latencyCount_;
        autoLatencyReady_=latencyCount_>=8;
        if(!autoLatencyReady_)return;
        std::array<double,31> sorted{};
        for(size_t i=0;i<latencyCount_;++i)sorted[i]=latencySamples_[(latencyHead_+n-latencyCount_+i)%n];
        std::sort(sorted.begin(),sorted.begin()+static_cast<std::ptrdiff_t>(latencyCount_));
        autoLatencyMs_=std::clamp(sorted[latencyCount_/2],0.0,200.0);
    }
public:
    static uint64_t timestamp(std::chrono::steady_clock::time_point t) {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(t.time_since_epoch()).count());
    }
    static double maxStepForModelInput(int size) {
        if(size!=256&&size!=320&&size!=416)size=416;
        return static_cast<double>(size)*2.0;
    }
    // Software frame age measured from capture timestamp to control calculation start.
    // This is not a physical device acknowledgement or display-feedback measurement.
    void observeSoftwareLatency(double sampleMs,Clock::time_point now=Clock::now()) {
        refreshLatency(now);
        if(!std::isfinite(sampleMs)||sampleMs<0.0||sampleMs>200.0)return;
        latencySamples_[latencyHead_]=sampleMs;latencyTimes_[latencyHead_]=now;
        latencyHead_=(latencyHead_+1)%latencySamples_.size();
        latencyCount_=std::min(latencyCount_+1,latencySamples_.size());
        refreshLatency(now);
    }
    void configure(const V3Settings& s,Clock::time_point now=Clock::now()) {
        refreshLatency(now);
        const double usedLatency=(s.autoLatency&&autoLatencyReady_)?autoLatencyMs_:s.latencyMs;
        effectiveLatencyMs_=usedLatency;
        effectiveMaxStep_=s.maxStep;
        core_.SetKpX(s.kpX);core_.SetKpY(s.kpY);core_.SetScaleX(s.scaleX);core_.SetScaleY(s.scaleY);
        core_.SetLatencyMs(usedLatency);core_.SetPredictMs(s.predictMs);
        core_.SetMaxStepLimit(effectiveMaxStep_);core_.SetGainRate(s.gainRate);
        core_.SetFeedforwardX(s.ffX);core_.SetFeedforwardY(s.ffY);
    }
    void reset(){core_.Reset();}
    void record(std::chrono::steady_clock::time_point t,double x,double y){core_.NotifyInjected(timestamp(t),x,y);}
    PredictiveController::Move2D update(double x,double y,std::chrono::steady_clock::time_point t,double dt){
        return core_.Update(x,y,timestamp(t),dt);
    }
    double effectiveLatencyMs()const{return effectiveLatencyMs_;}
    size_t latencySampleCount()const{return latencyCount_;}
    bool autoLatencyReady()const{return autoLatencyReady_;}
    double effectiveMaxStep()const{return effectiveMaxStep_;}
    const PredictiveController::AxisDiag& diagX()const{return core_.DiagX();}
    const PredictiveController::AxisDiag& diagY()const{return core_.DiagY();}
};
#endif
