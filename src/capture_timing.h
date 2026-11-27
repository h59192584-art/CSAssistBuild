#pragma once
#include <algorithm>
#include <cstddef>
#include <deque>
#include <mutex>
struct CaptureTimingSnapshot { size_t samples=0; double queryAvgMs=0,queryMaxMs=0,mapCopyAvgMs=0,mapCopyMaxMs=0,waitAvgMs=0,waitMaxMs=0; };
class CaptureTimingMetrics {
 struct Sample {double query=0,mapCopy=0,wait=0;};
 mutable std::mutex mutex_;std::deque<Sample> samples_;
public:
 void record(double q,double m,double w){std::lock_guard<std::mutex> l(mutex_);samples_.push_back({std::max(0.0,q),std::max(0.0,m),std::max(0.0,w)});while(samples_.size()>512)samples_.pop_front();}
 void recordWait(double w){record(0,0,w);}
 CaptureTimingSnapshot snapshot()const{std::lock_guard<std::mutex> l(mutex_);CaptureTimingSnapshot o;o.samples=samples_.size();for(const auto&s:samples_){o.queryAvgMs+=s.query;o.queryMaxMs=std::max(o.queryMaxMs,s.query);o.mapCopyAvgMs+=s.mapCopy;o.mapCopyMaxMs=std::max(o.mapCopyMaxMs,s.mapCopy);o.waitAvgMs+=s.wait;o.waitMaxMs=std::max(o.waitMaxMs,s.wait);}if(o.samples){double n=static_cast<double>(o.samples);o.queryAvgMs/=n;o.mapCopyAvgMs/=n;o.waitAvgMs/=n;}return o;}
};
