#pragma once
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <deque>
#include <mutex>
#include <vector>

struct ReadbackMetricPercentiles {
    double p50=0.0;
    double p95=0.0;
    double maximum=0.0;
};
struct ReadbackStageSample {
    std::chrono::steady_clock::time_point when{};
    double gpuLockWaitMs=0.0;
    double queryCallMs=0.0;
    double queryReadyAgeMs=0.0;
    double mapMs=0.0;
    double copyMs=0.0;
};
struct ReadbackStageSnapshot {
    size_t samples=0;
    ReadbackMetricPercentiles gpuLockWait;
    ReadbackMetricPercentiles queryCall;
    ReadbackMetricPercentiles queryReadyAge;
    ReadbackMetricPercentiles map;
    ReadbackMetricPercentiles copy;
};

// A short rolling window of CPU-visible readback boundaries. queryReadyAge is
// captured-frame timestamp -> first successful D3D11 event-query observation;
// it includes GPU copy completion plus polling detection delay. It is not a
// GPU timestamp and must not be described as pure GPU execution time.
class ReadbackTimingWindow {
    mutable std::mutex mutex_;
    std::deque<ReadbackStageSample> samples_;
    static ReadbackMetricPercentiles summarize(std::vector<double> values) {
        ReadbackMetricPercentiles out;
        if(values.empty())return out;
        std::sort(values.begin(),values.end());
        auto at=[&](double q) {
            const size_t i=std::min(values.size()-1,
                static_cast<size_t>(q*static_cast<double>(values.size()-1)));
            return values[i];
        };
        out.p50=at(0.50);out.p95=at(0.95);out.maximum=values.back();
        return out;
    }
public:
    void record(ReadbackStageSample sample) {
        if(sample.when.time_since_epoch().count()==0)
            sample.when=std::chrono::steady_clock::now();
        sample.gpuLockWaitMs=std::max(0.0,sample.gpuLockWaitMs);
        sample.queryCallMs=std::max(0.0,sample.queryCallMs);
        sample.queryReadyAgeMs=std::max(0.0,sample.queryReadyAgeMs);
        sample.mapMs=std::max(0.0,sample.mapMs);
        sample.copyMs=std::max(0.0,sample.copyMs);
        std::lock_guard<std::mutex> lock(mutex_);
        samples_.push_back(sample);
        while(samples_.size()>512)samples_.pop_front();
    }
    ReadbackStageSnapshot snapshot(std::chrono::steady_clock::time_point now,
        std::chrono::milliseconds horizon=std::chrono::milliseconds(2000)) const {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<double> lockWait,query,readyAge,map,copy;
        for(const auto& s:samples_) {
            if(s.when>now||now-s.when>horizon)continue;
            lockWait.push_back(s.gpuLockWaitMs);
            query.push_back(s.queryCallMs);
            readyAge.push_back(s.queryReadyAgeMs);
            map.push_back(s.mapMs);
            copy.push_back(s.copyMs);
        }
        ReadbackStageSnapshot out;
        out.samples=lockWait.size();
        out.gpuLockWait=summarize(std::move(lockWait));
        out.queryCall=summarize(std::move(query));
        out.queryReadyAge=summarize(std::move(readyAge));
        out.map=summarize(std::move(map));
        out.copy=summarize(std::move(copy));
        return out;
    }
};
