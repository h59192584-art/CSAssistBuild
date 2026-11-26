#pragma once
#include <algorithm>
#include <cstddef>
#include <deque>
#include <mutex>
#include <utility>
#include <vector>

struct LatencyPercentiles {
    size_t count=0;
    double p50=0.0;
    double p95=0.0;
    double maximum=0.0;
};

struct MakcuTimingSnapshot {
    size_t samples=0;
    LatencyPercentiles queueWait;
    LatencyPercentiles writeCall;
    LatencyPercentiles captureToWriteOldest;
    LatencyPercentiles captureToWriteNewest;
};

// Small rolling window of host-side timings. It deliberately measures only
// software-observable boundaries; it does not claim to measure device execution.
class RollingLatencyStats {
    struct Sample {
        double queueWaitMs=0.0;
        double writeCallMs=0.0;
        double captureOldestMs=0.0;
        double captureNewestMs=0.0;
    };
    mutable std::mutex mutex_;
    std::deque<Sample> samples_;
    static LatencyPercentiles summarize(std::vector<double> values) {
        LatencyPercentiles out;
        if(values.empty())return out;
        std::sort(values.begin(),values.end());
        out.count=values.size();
        out.p50=values[static_cast<size_t>(0.50*static_cast<double>(values.size()-1))];
        out.p95=values[static_cast<size_t>(0.95*static_cast<double>(values.size()-1))];
        out.maximum=values.back();
        return out;
    }
public:
    void record(double queueWaitMs,double writeCallMs,
                double captureOldestMs,double captureNewestMs) {
        std::lock_guard<std::mutex> lock(mutex_);
        samples_.push_back({
            std::max(0.0,queueWaitMs),std::max(0.0,writeCallMs),
            std::max(0.0,captureOldestMs),std::max(0.0,captureNewestMs)});
        while(samples_.size()>512)samples_.pop_front();
    }
    MakcuTimingSnapshot snapshotAndClear() {
        std::lock_guard<std::mutex> lock(mutex_);
        MakcuTimingSnapshot out;
        std::vector<double> queue,write,oldest,newest;
        queue.reserve(samples_.size());write.reserve(samples_.size());
        oldest.reserve(samples_.size());newest.reserve(samples_.size());
        for(const auto& s:samples_) {
            queue.push_back(s.queueWaitMs);
            write.push_back(s.writeCallMs);
            oldest.push_back(s.captureOldestMs);
            newest.push_back(s.captureNewestMs);
        }
        out.samples=samples_.size();
        out.queueWait=summarize(std::move(queue));
        out.writeCall=summarize(std::move(write));
        out.captureToWriteOldest=summarize(std::move(oldest));
        out.captureToWriteNewest=summarize(std::move(newest));
        samples_.clear();
        return out;
    }
};
