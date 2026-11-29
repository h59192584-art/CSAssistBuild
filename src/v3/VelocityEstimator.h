//qq298291661 开源

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

/**
 * @brief 高性能目标真实运动速度观测器
 *
 * 核心原理：
 * 1. 方向证据门槛为 108 px/s，急停门槛为 72 px/s。
 * 2. 对相邻采集帧重建的速度进行自适应平滑与标量卡尔曼滤波。
 * 3. 动态时间常数 (0.012s 极速跟踪 / 0.070s 稳态平滑) 与指数急停刹车衰减。
 */
class VelocityEstimator {
public:
    VelocityEstimator() = default;
    static constexpr uint64_t kMinIntervalUs = 100;
    static constexpr uint64_t kMaxIntervalUs = 100000;

    void Reset() {
        velocity_ = 0.0;
        candidate_direction_ = 0;
        evidence_frames_ = 0;
        braking_frames_ = 0;
        last_timestamp_us_ = 0;
        is_initialized_ = false;
        brake_factor_ = 1.0;

        // 重置一维卡尔曼滤波器
        kalman_x_ = 0.0;
        kalman_p_ = 1.0;
    }

    /**
     * @brief 更新速度估计
     * @param target_displacement 重建的目标真实位移（像素）。已剔除鼠标自身的移动量。
     * @param current_timestamp_us 当前画面采集时的系统时间戳（微秒）
     * @return 经过卡尔曼滤波与自适应观测后的目标真实速度（像素/秒）
     */
    double Update(double target_displacement, uint64_t current_timestamp_us) {
        if (!std::isfinite(target_displacement)) return kalman_x_;
        if (!is_initialized_) {
            last_timestamp_us_ = current_timestamp_us;
            is_initialized_ = true;
            return 0.0;
        }

        if (current_timestamp_us <= last_timestamp_us_) return kalman_x_;
        const uint64_t delta_us = current_timestamp_us - last_timestamp_us_;
        const double dt = static_cast<double>(delta_us) / 1000000.0;
        if (delta_us > kMaxIntervalUs) {
            Reset();
            last_timestamp_us_ = current_timestamp_us;
            is_initialized_ = true;
            return 0.0;
        }
        if (delta_us <= kMinIntervalUs || !std::isfinite(target_displacement / dt)) return kalman_x_;
        last_timestamp_us_ = current_timestamp_us;

        // 1. 瞬时测量速度
        const double measurement = target_displacement / dt;

        // 2. 真实物理阈值 (108 px/s 灵敏启动，自适应速度占比 25%)
        const double innovation = measurement - velocity_;
        const double threshold = std::max(108.0, std::abs(velocity_) * 0.25);
        const int direction = std::abs(innovation) > threshold
            ? (innovation > 0.0 ? 1 : -1) : 0;

        // 3. 连续运动证据累加 (防止单帧误判)
        evidence_frames_ = (direction != 0 && direction == candidate_direction_)
            ? std::min(evidence_frames_ + 1, 3) : (direction == 0 ? 0 : 1);
        candidate_direction_ = direction;

        // 4. 急停与变向减速判定 (PID2 原版 72 px/s 门槛)
        const bool slowing = std::abs(velocity_) > 72.0 &&
            (measurement * velocity_ < 0.0 || std::abs(measurement) < std::abs(velocity_) * 0.35);
        brake_factor_ = slowing ? std::exp(-dt / 0.008) : 1.0;

        // 5. 自适应时间常数连续离散化 (确认 2 帧跑动后时间常数变为 12ms 快速响应)
        const double time_constant = evidence_frames_ >= 2 ? 0.012 : 0.070;
        const double alpha = -std::expm1(-dt / time_constant);

        if (slowing && evidence_frames_ < 2) {
            velocity_ *= brake_factor_;
        } else {
            velocity_ += alpha * innovation;
        }

        // 6. 轻量标量卡尔曼滤波
        // 动态过程噪声：确认为持续运动目标时大幅提升响应速度 (q=0.15)，消除滤波滞后；稳态时保持平滑 (q=0.02)
        const double q = (evidence_frames_ >= 2) ? 0.15 : 0.02;
        constexpr double r = 1.0;
        // Two successive samples must contradict the old filtered motion before its
        // second smoothing stage yields to the faster first stage on a stop or turn.
        const bool braking = std::abs(kalman_x_) > 72.0 &&
            std::copysign(1.0, kalman_x_) * measurement < 0.35 * std::abs(kalman_x_);
        braking_frames_ = braking ? std::min(braking_frames_ + 1, 2) : 0;
        const double predicted_x = kalman_x_;
        const double predicted_p = kalman_p_ + q;
        const double k = predicted_p / (predicted_p + r);
        kalman_x_ = predicted_x + k * (velocity_ - predicted_x);
        if (braking_frames_ == 2) {
            kalman_x_ = velocity_;
            braking_frames_ = 0;
        }
        kalman_p_ = (1.0 - k) * predicted_p;

        return kalman_x_;
    }

    double BrakeFactor() const { return brake_factor_; }
    double RawVelocity() const { return velocity_; }
    int EvidenceFrames() const { return evidence_frames_; }

private:
    double velocity_ = 0.0;
    double brake_factor_ = 1.0;
    int candidate_direction_ = 0;
    int evidence_frames_ = 0;
    int braking_frames_ = 0;
    uint64_t last_timestamp_us_ = 0;
    bool is_initialized_ = false;

    // 一维标量卡尔曼滤波器状态
    double kalman_x_ = 0.0;
    double kalman_p_ = 1.0;
};
