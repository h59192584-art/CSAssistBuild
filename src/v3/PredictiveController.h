//qq 298291661 像素延迟补偿控制器

#pragma once

#include "VelocityEstimator.h"
#include "InFlightTracker.h"
#include <algorithm>
#include <cmath>
#include <cstdint>

class PredictiveController {
public:
    PredictiveController() = default;

    struct Move2D {
        double dx = 0.0;
        double dy = 0.0;
        bool new_baseline = false;
    };

    struct AxisDiag {
        double input_error = 0.0;
        double pending_px = 0.0;
        double predict_px = 0.0;
        double future_error = 0.0;
        double p_out = 0.0;
        double ff_out = 0.0;
        double velocity = 0.0;
        double final_output = 0.0;
        double true_remaining = 0.0;
        double max_allowed_step = 0.0;
        double gain = 0.0;
        bool brake_clamped = false;
        bool valid = false;
    };

    // ==========================================
    // 参数调节接口（X轴和Y轴全独立）
    // ==========================================
    void SetKpX(double kp) { kp_x_ = std::clamp(kp, 0.01, 1.5); }
    void SetKpY(double kp) { kp_y_ = std::clamp(kp, 0.01, 1.5); }

    void SetScaleX(double scale) { state_x_.pixels_per_mouse = std::clamp(scale, 0.01, 10.0); }
    void SetScaleY(double scale) { state_y_.pixels_per_mouse = std::clamp(scale, 0.01, 10.0); }

    void SetPredictMs(double ms) {
        if (std::isfinite(ms)) predict_sec_ = std::clamp(ms, 0.0, 60.0) / 1000.0;
    }
    void SetLatencyMs(double ms) {
        if (std::isfinite(ms)) latency_sec_ = std::clamp(ms, 0.0, 200.0) / 1000.0;
    }
    void SetMaxStepLimit(double limit) { max_step_limit_ = std::clamp(limit, 1.0, 1000.0); }

    // 增益爬升速率：越大爬得越快，按 60Hz 名义步长归一化 (0.01 最软，1.0 不启动软起动)
    void SetGainRate(double rate) { gain_rate_ = std::clamp(rate, 0.01, 1.0); }
    double GainRate() const { return gain_rate_; }
    void SetSoftStart(double rate) { SetGainRate(rate); }

    void SetFeedforwardX(bool enable) { enable_ff_x_ = enable; }
    void SetFeedforwardY(bool enable) { enable_ff_y_ = enable; }
    bool FeedforwardX() const { return enable_ff_x_; }
    bool FeedforwardY() const { return enable_ff_y_; }

    // ==========================================
    // 只读诊断接口
    // ==========================================
    const AxisDiag& DiagX() const { return state_x_.diag; }
    const AxisDiag& DiagY() const { return state_y_.diag; }
    double ScaleX() const { return state_x_.pixels_per_mouse; }
    double ScaleY() const { return state_y_.pixels_per_mouse; }
    double LatencySec() const { return latency_sec_; }
    double ForecastHorizonMs() const { return forecast_sec_ * 1000.0; }
    double WriteToCaptureMs() const { return write_to_capture_us_ * 0.001; }

    // ==========================================
    // 状态重置接口
    // ==========================================
    void Reset() {
        ResetAxis(state_x_);
        ResetAxis(state_y_);
        have_frame_ = false;
        have_age_ = false;
        forecast_sec_ = 0.0;
        write_to_capture_us_ = 0;
    }

    // 切换目标：清运动状态，但保留当前增益，避免每次切目标都慢半拍
    void ResetTarget() {
        ResetAxisTarget(state_x_);
        ResetAxisTarget(state_y_);
        have_frame_ = false;
        forecast_sec_ = 0.0;
        write_to_capture_us_ = 0;
    }

    void ResetTracking() {
        ResetTarget();
        state_x_.current_gain = state_y_.current_gain = (gain_rate_ >= 0.999) ? 1.0 : 0.0;
    }

    void NotifyInjected(uint64_t inject_us, double dx, double dy) {
        if (std::isfinite(dx) && std::abs(dx) > 0.001) {
            state_x_.in_flight_tracker.PushMove(inject_us, dx, 0.0);
            state_x_.total_injected += dx;
        }
        if (std::isfinite(dy) && std::abs(dy) > 0.001) {
            state_y_.in_flight_tracker.PushMove(inject_us, dy, 0.0);
            state_y_.total_injected += dy;
        }
    }

    // ==========================================
    // 主控更新 (2D 接口)：支持内部差分 dt 或外部传入 dt
    // ==========================================
    Move2D Update(double ex, double ey, uint64_t now_us, double dt_seconds = 0.0) {
        return UpdateFrame(ex, ey, now_us, now_us, dt_seconds);
    }

    Move2D UpdateFrame(double ex, double ey, uint64_t captured_us, uint64_t processed_us,
                       double dt_seconds = 0.0) {
        if (captured_us > processed_us || processed_us - captured_us > VelocityEstimator::kMaxIntervalUs ||
            (have_frame_ &&
            (processed_us < last_processed_us_ || captured_us <= last_capture_us_ ||
             captured_us - last_capture_us_ <= VelocityEstimator::kMinIntervalUs))) {
            state_x_.diag = {};
            state_y_.diag = {};
            return {};
        }
        if (have_frame_ && captured_us - last_capture_us_ > VelocityEstimator::kMaxIntervalUs) {
            ResetTracking();
        }
        Move2D out;
        out.new_baseline = !have_frame_;
        const double observation_dt = have_frame_ ? (captured_us - last_capture_us_) * 1e-6 : kNominalDt;
        if (!std::isfinite(dt_seconds) || dt_seconds <= 0.0) {
            dt_seconds = observation_dt;
        }
        const double dt = std::clamp(dt_seconds, 0.001, 0.050);
        updateTiming(captured_us, processed_us);
        last_capture_us_ = captured_us;
        last_processed_us_ = processed_us;
        have_frame_ = true;
        out.dx = UpdateAxis(ex, kp_x_, state_x_, captured_us, observation_dt, dt, enable_ff_x_);
        out.dy = UpdateAxis(ey, kp_y_, state_y_, captured_us, observation_dt, dt, enable_ff_y_);
        return out;
    }

private:
    static constexpr double kMaxAppliedRatePxPerSec = 3000.0;
    static constexpr double kMaxFeedbackInnovationPxPerSec = 1500.0;
    static constexpr double kNominalDt = 0.016;  // 60Hz 名义参考步长

    struct AxisState {
        VelocityEstimator velocity_estimator;
        InFlightTracker in_flight_tracker;

        double pixels_per_mouse = 1.0;
        double last_visual_error = 0.0;
        double last_final_output = 0.0;
        double total_injected = 0.0;
        double prev_applied_px = 0.0;
        double last_velocity = 0.0;
        double current_gain = 0.0;   // 启动/急停后从 0 爬到 1.0
        bool is_initialized = false;
        AxisDiag diag;
    };

    // 增益爬升：时间戳差分 dt，按名义步长归一化，向 1.0 逼近
    // 当 gain_rate_ >= 0.999 时直接为 1.0，即不启动软起动
    void AdjustGain(double dt_seconds, AxisState& state) {
        if (gain_rate_ >= 0.999) {
            state.current_gain = 1.0;
            return;
        }
        if (dt_seconds <= 0.0) return;
        const double dt_scale = dt_seconds / kNominalDt;
        const double step = std::clamp(gain_rate_ * dt_scale, 0.0, 1.0);
        state.current_gain += (1.0 - state.current_gain) * step;
        state.current_gain = std::clamp(state.current_gain, 0.0, 1.0);
    }

    // The configured latency is a total measured at typical processing age. Estimate
    // its write-to-capture portion once per frame; the instantaneous age enters the
    // forecast once. Commands written after capture always remain unseen.
    void updateTiming(uint64_t captured_us, uint64_t processed_us) {
        const double age_us = static_cast<double>(processed_us - captured_us);
        if (!have_age_ || captured_us < last_capture_us_ || captured_us - last_capture_us_ > 1000000) {
            reference_age_us_ = age_us;
            have_age_ = true;
        } else {
            constexpr double kAgeTimeConstantUs = 250000.0;
            const double alpha = -std::expm1(-static_cast<double>(captured_us - last_capture_us_) / kAgeTimeConstantUs);
            reference_age_us_ += alpha * (age_us - reference_age_us_);
        }
        const double unseen_us = (std::max)(0.0, latency_sec_ * 1e6 - reference_age_us_);
        write_to_capture_us_ = static_cast<uint64_t>(std::llround(unseen_us));
        forecast_sec_ = (age_us + write_to_capture_us_) * 1e-6 + predict_sec_;
    }

    double UpdateAxis(double visual_error, double kp, AxisState& state, uint64_t captured_us,
                      double observation_dt, double dt_seconds, bool enable_ff) {
        if (!std::isfinite(visual_error)) {
            ResetAxisTarget(state);
            state.current_gain = (gain_rate_ >= 0.999) ? 1.0 : 0.0;
            return 0.0;
        }
        state.diag.input_error = visual_error;

        constexpr double kDeadband = 0.5;
        if (std::abs(visual_error) < kDeadband) {
            visual_error = 0.0;
        }

        const double pending_motion = state.in_flight_tracker.GetUnseenDx(captured_us, write_to_capture_us_);
        const double pending_px = pending_motion * state.pixels_per_mouse;
        const double applied_total_px = (state.total_injected - pending_motion) * state.pixels_per_mouse;
        if (!state.is_initialized) {
            state.prev_applied_px = applied_total_px;
            state.last_visual_error = visual_error;
            state.velocity_estimator.Update(0.0, captured_us);
            state.diag.pending_px = pending_px;
            state.is_initialized = true;
            return 0.0;
        }

        // 1. 运动解耦 & 速度提取
        const double applied_this_frame = applied_total_px - state.prev_applied_px;
        state.prev_applied_px = applied_total_px;

        const double max_applied_px = (std::clamp)(
            kMaxAppliedRatePxPerSec * dt_seconds, 20.0, 80.0);
        const bool in_flight_step = std::abs(applied_this_frame) > max_applied_px;
        const double error_diff = visual_error - state.last_visual_error;
        double target_displacement = in_flight_step ? 0.0 : (error_diff + applied_this_frame);
        if (pending_px != 0.0 || applied_this_frame != 0.0) {
            // A write assigned to the wrong frame looks like a sudden velocity change.
            // Bound a single measurement's innovation; sustained fast motion can still accumulate.
            const double expected_px = state.last_velocity * observation_dt;
            const double limit_px = kMaxFeedbackInnovationPxPerSec * observation_dt;
            target_displacement = std::clamp(target_displacement, expected_px - limit_px, expected_px + limit_px);
        }
        const double target_velocity = state.velocity_estimator.Update(target_displacement, captured_us);

        // 急停/反向检测
        if (std::abs(state.last_velocity) > 350.0 &&
            state.velocity_estimator.EvidenceFrames() >= 2 &&
            (target_velocity * state.last_velocity < 0.0 ||
             std::abs(target_velocity) < std::abs(state.last_velocity) * 0.2)) {
            // 大机动变向时重整软启动增益，保留在途位移追踪，避免在途微步在下一帧被误判为目标真实加速度
            state.current_gain = (gain_rate_ >= 0.999) ? 1.0 : 0.0;
        }
        state.last_velocity = target_velocity;

        // 2.延迟补偿、预测外推与前馈合成
        double ff_output = 0.0;
        double predict_displacement = 0.0;
        if (enable_ff) {
            // 前馈输出通道：将卡尔曼滤波后的目标真实物理速度转换为前馈位移 (counts)
            ff_output = (target_velocity / state.pixels_per_mouse) * dt_seconds;
            // 超前预测通道：结合全链路延迟与用户设置提前量进行轨迹外推 (px)
            predict_displacement = target_velocity * forecast_sec_;
            const double maxPredict = (std::max)(40.0, std::abs(visual_error) * 2.0);
            predict_displacement = std::clamp(predict_displacement, -maxPredict, maxPredict);
        }

        // 投影未来误差：将视觉误差、超前量与在途未生效位移综合
        double future_error = visual_error + predict_displacement - pending_px;

        // 3. 核心 P 项动力与前馈合成
        // Apply feedback to the error that remains after the planned feedforward step.
        double p_output = (future_error / state.pixels_per_mouse - ff_output) * kp;
        AdjustGain(dt_seconds, state);
        const double effective_p = state.current_gain < 0.999 ? p_output * state.current_gain : p_output;
        double raw_output = effective_p + ff_output;

        // 4. 物理刹车截断 (恢复您原版的 85% / 92% 分级动态自适应刹车)
        // Only commands along the measured error close the gap. Opposing commands widen it.
        const double target_dir = (visual_error > 0.0) - (visual_error < 0.0);
        const double true_remaining = (std::max)(0.0, target_dir * (visual_error - pending_px));
        bool brake_clamped = false;
        double max_allowed_step = 0.0;

        // 动态刹车门槛：基础 15px，根据全链路延迟自适应放宽 (例如 50ms 时扩展至 35px)，提前建立减速保护
        const double dynamic_brake_threshold = std::clamp(15.0 + latency_sec_ * 400.0, 15.0, 60.0);
        const double abs_error = std::abs(visual_error);
        if (abs_error <= dynamic_brake_threshold && abs_error > 0.0) {
            const bool moving_towards_target = (raw_output * target_dir > 0.0);
            if (moving_towards_target) {
                // 原版精髓：静止与低速时 85% 强力截断防过冲，高速移动 (速度 > 100 px/s) 自适应放宽至 92%
                double brake_ratio = 0.85;
                if (std::abs(target_velocity) > 100.0) brake_ratio = 0.92;

                const double max_close = std::max(0.15, (true_remaining / state.pixels_per_mouse) * brake_ratio);
                // 彻底解除高延迟滞后限制：合法放行当前帧前馈 + 延迟超前预测提前量
                double lead_predict = 0.0;
                if (std::abs(target_velocity) > 60.0 && enable_ff) {
                    lead_predict = (std::abs(predict_displacement) / state.pixels_per_mouse) * 0.90;
                }
                const double target_lead = (std::abs(target_velocity) > 60.0)
                    ? (std::abs(ff_output) + lead_predict)
                    : 0.0;
                max_allowed_step = max_close + target_lead;
                if (std::abs(raw_output) > max_allowed_step) {
                    raw_output = target_dir * max_allowed_step;
                    brake_clamped = true;
                }
            }
        }

        // 5. 单帧极限限幅 (保留用户配置的绝对安全兜底)
        raw_output = std::clamp(raw_output, -max_step_limit_, max_step_limit_);

        // 软启动已在限幅前作用于比例项。
        const double final_output = raw_output; // all limits already applied

        // 7. 状态更新与记录
        state.last_visual_error = visual_error;
        state.last_final_output = final_output;

        state.diag.pending_px = pending_px;
        state.diag.predict_px = predict_displacement;
        state.diag.future_error = future_error;
        state.diag.p_out = p_output;
        state.diag.ff_out = ff_output;
        state.diag.velocity = target_velocity;
        state.diag.final_output = final_output;
        state.diag.true_remaining = true_remaining;
        state.diag.max_allowed_step = max_allowed_step;
        state.diag.gain = state.current_gain;
        state.diag.brake_clamped = brake_clamped;
        state.diag.valid = true;

        return final_output;
    }

    void ResetAxis(AxisState& state) {
        state.velocity_estimator.Reset();
        state.in_flight_tracker.Reset();
        state.last_visual_error = 0.0;
        state.last_final_output = 0.0;
        state.total_injected = 0.0;
        state.prev_applied_px = 0.0;
        state.last_velocity = 0.0;
        state.current_gain = (gain_rate_ >= 0.999) ? 1.0 : 0.0;      // 全重置：不启动软起动直接为 1.0
        state.is_initialized = false;
        state.diag = AxisDiag{};
        // 不重置 pixels_per_mouse，保留用户设置
    }

    void ResetAxisTarget(AxisState& state) {
        state.velocity_estimator.Reset();
        state.prev_applied_px = 0.0;
        state.last_visual_error = 0.0;
        state.last_final_output = 0.0;
        state.last_velocity = 0.0;
        state.diag = AxisDiag{};
        state.is_initialized = false;
        // 保留 current_gain：切目标不慢半拍
    }

private:
    double kp_x_ = 0.5;
    double kp_y_ = 0.5;
    double predict_sec_ = 0.02;
    double latency_sec_ = 0.05;
    double max_step_limit_ = 100.0;

    // 增益爬升速率，按 60Hz 名义步长归一化
    double gain_rate_ = 0.30;

    uint64_t last_capture_us_ = 0;
    uint64_t last_processed_us_ = 0;
    bool have_frame_ = false;
    bool have_age_ = false;
    double reference_age_us_ = 0.0;
    uint64_t write_to_capture_us_ = 0;
    double forecast_sec_ = 0.0;

    AxisState state_x_;
    AxisState state_y_;

    bool enable_ff_x_ = true;
    bool enable_ff_y_ = false;
};
