#pragma once
#include <cstdint>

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
