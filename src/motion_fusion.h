#pragma once
#include <cstdint>
#include <chrono>
#include <stdexcept>

// Deterministic equal-service fusion for the shared mouse output stream.
// When both sources are pending, dispatch them as separate moves in 1:1
// round-robin order. Never add opposite vectors into a zeroed command.
enum class MotionOutputSource : uint8_t { Pid, Trajectory };

class BalancedMotionScheduler {
    bool preferTrajectory_=true;
public:
    MotionOutputSource choose(bool pidPending,bool trajectoryPending) {
        if(pidPending&&trajectoryPending) {
            const auto selected=preferTrajectory_?MotionOutputSource::Trajectory:MotionOutputSource::Pid;
            preferTrajectory_=!preferTrajectory_;
            return selected;
        }
        if(pidPending)return MotionOutputSource::Pid;
        return MotionOutputSource::Trajectory;
    }
};

// Host-side maximum write-start rate, not device HID report rate.
class FixedOutputRate {
public:
    using Clock=std::chrono::steady_clock;
    static constexpr bool supported(unsigned hz) noexcept {return hz==100||hz==1000;}
    explicit FixedOutputRate(unsigned hz=100):interval_(intervalFor(hz)){}
    static std::chrono::milliseconds intervalFor(unsigned hz) {
        if(!supported(hz))throw std::invalid_argument("Output rate must be 100 or 1000 Hz");
        return std::chrono::milliseconds(1000/hz);
    }
    bool ready(Clock::time_point now) const {return !started_||now>=next_;}
    Clock::time_point nextAllowed()const{return next_;}
    void markWriteStart(Clock::time_point now){started_=true;next_=now+interval_;}
private:
    const std::chrono::milliseconds interval_;
    bool started_=false;
    Clock::time_point next_{};
};
// Backward-compatible name for existing 100 Hz tests.
using FixedOutputRate100Hz=FixedOutputRate;
