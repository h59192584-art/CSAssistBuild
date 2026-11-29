#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <deque>
#include <vector>

// Estimates software-observable capture-to-control/dispatch age.
// It does not claim to measure device execution or display scanout.
class AutoLatencyEstimator {
public:
    struct Snapshot {
        std::size_t samples=0;
        double p50Ms=0.0;
        double p95Ms=0.0;
        double estimateMs=0.0;
        bool confident=false;
    };

    explicit AutoLatencyEstimator(std::size_t window=31,double fallbackMs=20.0) {
        configure(window,fallbackMs);
    }

    void configure(std::size_t window,double fallbackMs) {
        window_=std::clamp<std::size_t>(window,5,101);
        if(window_%2==0)++window_;
        fallbackMs_=std::clamp(finite(fallbackMs)?fallbackMs:20.0,0.0,200.0);
        if(!initialized_) {
            estimateMs_=fallbackMs_;
            initialized_=true;
        }
        while(samples_.size()>window_)samples_.pop_front();
    }

    void reset(double fallbackMs) {
        samples_.clear();
        fallbackMs_=std::clamp(finite(fallbackMs)?fallbackMs:20.0,0.0,200.0);
        estimateMs_=fallbackMs_;
        initialized_=true;
    }

    Snapshot observe(double captureToControlMs,double dispatchQueueAndWriteMs) {
        if(!finite(captureToControlMs)||!finite(dispatchQueueAndWriteMs)||
           captureToControlMs<0.0||dispatchQueueAndWriteMs<0.0||
           captureToControlMs>200.0||dispatchQueueAndWriteMs>100.0)
            return snapshot();

        const double sample=std::clamp(captureToControlMs+dispatchQueueAndWriteMs,0.0,200.0);
        samples_.push_back(sample);
        while(samples_.size()>window_)samples_.pop_front();

        if(samples_.size()>=kMinimumSamples) {
            std::vector<double> sorted(samples_.begin(),samples_.end());
            std::sort(sorted.begin(),sorted.end());
            const double median=quantile(sorted,0.50);
            // Robust median + bounded EMA prevents a single spike from changing
            // the configured prediction delay abruptly.
            const double delta=std::clamp(median-estimateMs_,-kMaxSlewMs,kMaxSlewMs);
            estimateMs_=std::clamp(estimateMs_+kAlpha*delta,0.0,200.0);
        }
        return snapshot();
    }

    Snapshot snapshot() const {
        Snapshot out;
        out.samples=samples_.size();
        out.estimateMs=estimateMs_;
        out.confident=samples_.size()>=kMinimumSamples;
        if(!samples_.empty()) {
            std::vector<double> sorted(samples_.begin(),samples_.end());
            std::sort(sorted.begin(),sorted.end());
            out.p50Ms=quantile(sorted,0.50);
            out.p95Ms=quantile(sorted,0.95);
        }
        return out;
    }

    double estimateMs() const { return estimateMs_; }
    std::size_t sampleCount() const { return samples_.size(); }

private:
    static constexpr std::size_t kMinimumSamples=10;
    static constexpr double kAlpha=0.25;
    static constexpr double kMaxSlewMs=2.0;
    std::size_t window_=31;
    double fallbackMs_=20.0;
    double estimateMs_=20.0;
    bool initialized_=false;
    std::deque<double> samples_;

    static bool finite(double value) { return std::isfinite(value); }
    static double quantile(const std::vector<double>& sorted,double q) {
        if(sorted.empty())return 0.0;
        const auto index=static_cast<std::size_t>(q*static_cast<double>(sorted.size()-1));
        return sorted[std::min(index,sorted.size()-1)];
    }
};
