#pragma once
#include <chrono>
#include <cstdint>
#include <algorithm>
#include <cmath>
#include <array>
#include <cstddef>
struct V3Settings {
    double kpX=0.5,kpY=0.5,scaleX=1.0,scaleY=1.0;
    double latencyMs=50.0,downstreamLatencyMs=8.0,predictMs=20.0,maxStep=100.0,gainRate=0.30;
    bool autoLatency=true;
    bool ffX=true,ffY=false;
    bool operator==(const V3Settings&) const = default;
};
// Caller serializes access. Every sample uses a monotonic observation timestamp.
class SoftwareLatencyWindow {
public:
    using Clock=std::chrono::steady_clock;
    static double automaticTotal(const V3Settings& s,double age) {
        return std::clamp(age+s.downstreamLatencyMs,0.0,200.0);
    }
    static double resolveFrame(const V3Settings& s,double age) {
        return s.autoLatency&&std::isfinite(age)&&age>=0&&age<=200?automaticTotal(s,age):s.latencyMs;
    }
    struct Snapshot {
        size_t count=0;
        double medianMs=0,latestMs=0;
        bool ready() const {return count>0;}
        bool medianReady() const {return count>=8;}
        double resolve(const V3Settings& s) const {return ready()?resolveFrame(s,latestMs):s.latencyMs;}
    };
private:
    std::array<double,31> samples_{};
    std::array<Clock::time_point,31> times_{};
    size_t head_=0,count_=0;
    void expire(Clock::time_point now){
        const size_t n=samples_.size();
        if(count_&&now<times_[(head_+n-1)%n]){head_=0;count_=0;}
        while(count_&&now-times_[(head_+n-count_)%n]>std::chrono::seconds(2))--count_;
    }
public:
    void observe(double ms,Clock::time_point now){
        expire(now);
        if(!std::isfinite(ms)||ms<0.0||ms>200.0)return;
        samples_[head_]=ms;times_[head_]=now;head_=(head_+1)%samples_.size();
        count_=std::min(count_+1,samples_.size());
    }
    Snapshot snapshot(Clock::time_point now){
        expire(now);
        Snapshot out;out.count=count_;
        if(out.ready())out.latestMs=samples_[(head_+samples_.size()-1)%samples_.size()];
        if(out.medianReady()){
            std::array<double,31> sorted{};
            for(size_t i=0;i<count_;++i)sorted[i]=samples_[(head_+samples_.size()-count_+i)%samples_.size()];
            std::sort(sorted.begin(),sorted.begin()+static_cast<std::ptrdiff_t>(count_));
            out.medianMs=sorted[count_/2];
        }
        return out;
    }
};
#ifdef CSASSIST_V3_CONTROL
#include "PredictiveController.h"
class V3Adapter {
    PredictiveController core_;
    using Clock=std::chrono::steady_clock;
    SoftwareLatencyWindow latency_;
    SoftwareLatencyWindow::Snapshot latencyState_;
    double effectiveLatencyMs_=50.0,effectiveMaxStep_=100.0;
public:
    static uint64_t timestamp(std::chrono::steady_clock::time_point t) {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(t.time_since_epoch()).count());
    }
    static double maxStepForModelInput(int size) {
        if(size!=256&&size!=320&&size!=416&&size!=512&&size!=640)size=416;
        return static_cast<double>(size)*2.0;
    }
    // Software frame age measured from capture timestamp to control calculation start.
    // This is not a physical device acknowledgement or display-feedback measurement.
    void observeSoftwareLatency(double sampleMs,Clock::time_point now=Clock::now()) {
        latency_.observe(sampleMs,now);
        latencyState_=latency_.snapshot(now);
    }
    void configure(const V3Settings& s,Clock::time_point now=Clock::now()) {
        latencyState_=latency_.snapshot(now);
        const double usedLatency=latencyState_.resolve(s);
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
    size_t latencySampleCount()const{return latencyState_.count;}
    bool autoLatencyReady()const{return latencyState_.ready();}
    double effectiveMaxStep()const{return effectiveMaxStep_;}
    const PredictiveController::AxisDiag& diagX()const{return core_.DiagX();}
    const PredictiveController::AxisDiag& diagY()const{return core_.DiagY();}
};
#endif
