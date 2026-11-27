#pragma once
#include <algorithm>
#include <cstddef>
#include <deque>
#include <mutex>
struct CaptureTimingSnapshot { size_t samples=0,querySamples=0,mapSamples=0,waitSamples=0; double queryAvgMs=0,queryMaxMs=0,mapCopyAvgMs=0,mapCopyMaxMs=0,waitAvgMs=0,waitMaxMs=0; };
class CaptureTimingMetrics {
 struct Sample {double query=0,mapCopy=0,wait=0;};
 mutable std::mutex mutex_;std::deque<Sample> samples_;
public:
 void record(double q,double m,double w){std::lock_guard<std::mutex> l(mutex_);samples_.push_back({std::max(0.0,q),std::max(0.0,m),std::max(0.0,w)});while(samples_.size()>512)samples_.pop_front();}
 void recordWait(double w){record(0,0,w);}
 CaptureTimingSnapshot snapshot()const{std::lock_guard<std::mutex> l(mutex_);CaptureTimingSnapshot o;o.samples=samples_.size();for(const auto&s:samples_){if(s.query>0){o.queryAvgMs+=s.query;o.queryMaxMs=std::max(o.queryMaxMs,s.query);++o.querySamples;}if(s.mapCopy>0){o.mapCopyAvgMs+=s.mapCopy;o.mapCopyMaxMs=std::max(o.mapCopyMaxMs,s.mapCopy);++o.mapSamples;}if(s.wait>0){o.waitAvgMs+=s.wait;o.waitMaxMs=std::max(o.waitMaxMs,s.wait);++o.waitSamples;}}if(o.querySamples)o.queryAvgMs/=static_cast<double>(o.querySamples);if(o.mapSamples)o.mapCopyAvgMs/=static_cast<double>(o.mapSamples);if(o.waitSamples)o.waitAvgMs/=static_cast<double>(o.waitSamples);return o;}
};
