# V2.1.1: apply narrowly scoped repairs to a fresh extraction of upstream.zip.
# Stop if upstream text differs; never silently build an unpatched controller.
function(v3_fix name old new)
  set(path "${V3_DIR}/${name}")
  file(READ "${path}" contents)
  string(REPLACE "\r\n" "\n" contents "${contents}")
  string(FIND "${contents}" "${old}" found)
  if(found EQUAL -1)
    message(FATAL_ERROR "V3 patch mismatch: ${name}: ${old}")
  endif()
  string(REPLACE "${old}" "${new}" contents "${contents}")
  file(WRITE "${path}" "${contents}")
endfunction()

# Make the last clamp authoritative after the soft-start calculation.
v3_fix(PredictiveController.h [=[        double raw_output = p_output + ff_output;]=] [=[        AdjustGain(dt_seconds, state);
        const double effective_p = state.current_gain < 0.999 ? p_output * state.current_gain : p_output;
        double raw_output = effective_p + ff_output;]=])
v3_fix(PredictiveController.h [=[        AdjustGain(dt_seconds, state);
        double final_output = raw_output;
        if (state.current_gain < 0.999) {
            double p_scaled = p_output * state.current_gain;
            double combined = p_scaled + ff_output;
            final_output = std::clamp(combined, -max_step_limit_, max_step_limit_);
        }]=] [=[        const double final_output = raw_output; // all limits already applied]=])

# Retain command history through observation-only resets; initialize a new
# measurement baseline against the actual pending sum, not a zero assumption.
v3_fix(PredictiveController.h [=[        ResetAxisTarget(state_y_);
    }]=] [=[        ResetAxisTarget(state_y_);
        last_update_us_ = 0;
    }

    void ResetTracking() {
        ResetTarget();
        state_x_.current_gain = state_y_.current_gain = (gain_rate_ >= 0.999) ? 1.0 : 0.0;
    }]=])
v3_fix(PredictiveController.h [=[        if (!std::isfinite(visual_error)) {
            ResetAxis(state);
            return 0.0;
        }]=] [=[        if (!std::isfinite(visual_error)) {
            ResetAxisTarget(state);
            state.current_gain = (gain_rate_ >= 0.999) ? 1.0 : 0.0;
            return 0.0;
        }]=])
v3_fix(PredictiveController.h [=[            state.last_visual_error = visual_error;
            state.is_initialized = true;
            return 0.0;]=] [=[            const double pending = state.in_flight_tracker.GetInFlightDx(now_us, latency_sec_);
            state.prev_applied_px = (state.total_injected - pending) * state.pixels_per_mouse;
            state.last_visual_error = visual_error;
            state.diag.pending_px = pending * state.pixels_per_mouse;
            state.is_initialized = true;
            return 0.0;]=])
v3_fix(PredictiveController.h [=[    void ResetAxisTarget(AxisState& state) {
        state.velocity_estimator.Reset();
        state.in_flight_tracker.Reset();
        state.total_injected = 0.0;
        state.prev_applied_px = 0.0;
        state.last_velocity = 0.0;
        state.is_initialized = false;]=] [=[    void ResetAxisTarget(AxisState& state) {
        state.velocity_estimator.Reset();
        state.prev_applied_px = 0.0;
        state.last_visual_error = 0.0;
        state.last_final_output = 0.0;
        state.last_velocity = 0.0;
        state.diag = AxisDiag{};
        state.is_initialized = false;]=])
v3_fix(PredictiveController.h [=[        double dt = dt_seconds;
        if (dt <= 0.0) {]=] [=[        if (last_update_us_ != 0 && now_us <= last_update_us_) {
            state_x_.diag = AxisDiag{}; state_y_.diag = AxisDiag{};
            return {};
        }
        double dt = dt_seconds;
        if (!std::isfinite(dt) || dt <= 0.0) {]=])

# All records must be checked even when insertion timestamps are unordered.
# Preserve the original 1ms minimum window and future-record semantics.
v3_fix(InFlightTracker.h [=[        if (std::abs(dx) < 0.001 && std::abs(dy) < 0.001) return;]=] [=[        if (!std::isfinite(dx) || !std::isfinite(dy)) return;
        if (std::abs(dx) < 0.001 && std::abs(dy) < 0.001) return;]=])
v3_fix(InFlightTracker.h [=[        const uint64_t latency_us = static_cast<uint64_t>(
            (latency_sec > 1e-6 ? latency_sec : 0.001) * 1000000.0);]=] [=[        const uint64_t latency_us = WindowUs(latency_sec);]=])
v3_fix(InFlightTracker.h [=[            const int64_t age_us = static_cast<int64_t>(now_us) -
                                   static_cast<int64_t>(records_[idx].time_us);]=] [=[            const uint64_t stamp = records_[idx].time_us;]=])
v3_fix(InFlightTracker.h [=[            if (age_us >= static_cast<int64_t>(latency_us)) break;]=] [=[            if (stamp <= now_us && now_us - stamp >= latency_us) continue;]=])
v3_fix(InFlightTracker.h [=[        double dx = GetInFlightDx(now_us, latency_sec);
        double dy = GetInFlightDy(now_us, latency_sec);
        return std::sqrt(dx * dx + dy * dy);]=] [=[        std::lock_guard<std::mutex> lock(tracker_mutex_);
        const uint64_t latency_us = WindowUs(latency_sec);
        double dx = 0.0, dy = 0.0;
        for (size_t i = 0; i < count_; ++i) {
            const size_t idx = (head_ + kCapacity - 1 - i) % kCapacity;
            const auto& rec = records_[idx];
            if (rec.time_us <= now_us && now_us - rec.time_us >= latency_us) continue;
            dx += rec.dx; dy += rec.dy;
        }
        return std::hypot(dx, dy);]=])
v3_fix(InFlightTracker.h [=[private:
]=] [=[private:
    static uint64_t WindowUs(double sec) {
        if (!std::isfinite(sec) || sec <= 1e-6) sec = 0.001;
        // The public controller accepts at most 200 ms. Cap invalid external values
        // at a representable interval without a floating-to-integer overflow.
        return static_cast<uint64_t>((std::min)(sec, 3600.0) * 1000000.0);
    }
]=])

# Reject invalid and out-of-order observations without updating time or filter state.
v3_fix(VelocityEstimator.h [=[        if (!is_initialized_) {]=] [=[        if (!std::isfinite(target_displacement)) return kalman_x_;
        if (!is_initialized_) {]=])
v3_fix(VelocityEstimator.h [=[        int64_t delta_us = static_cast<int64_t>(current_timestamp_us) - static_cast<int64_t>(last_timestamp_us_);
        last_timestamp_us_ = current_timestamp_us;

        double dt = static_cast<double>(delta_us) / 1000000.0;
        if (dt > 0.100) {
            Reset();
            return 0.0;
        }
        if (dt <= 0.0001) {
            return velocity_;
        }]=] [=[        if (current_timestamp_us <= last_timestamp_us_) return kalman_x_;
        const uint64_t delta_us = current_timestamp_us - last_timestamp_us_;
        const double dt = static_cast<double>(delta_us) / 1000000.0;
        if (dt > 0.100) {
            Reset();
            last_timestamp_us_ = current_timestamp_us;
            is_initialized_ = true;
            return 0.0;
        }
        if (dt <= 0.0001 || !std::isfinite(target_displacement / dt)) return kalman_x_;
        last_timestamp_us_ = current_timestamp_us;]=])

# Q16 rounding without adding to INT64_MAX or negating INT64_MIN.
v3_fix(SubFrameAccumulator.h [=[        std::int64_t rounded;
        // 手动实现四舍五入，避免浮点运算，速度极快
        if (value >= 0) {
            rounded = (value + kHalf) >> kFractionBits;
        } else {
            rounded = -(((-value) + kHalf) >> kFractionBits);
        }]=] [=[        std::int64_t rounded = value / kOne;
        const std::int64_t remainder = value % kOne;
        if (remainder >= kHalf) ++rounded;
        else if (remainder <= -kHalf) --rounded;]=])
v3_fix(SubFrameAccumulator.h [=[return a >= 0 ? std::numeric_limits<std::int64_t>::max() 
                          : std::numeric_limits<std::int64_t>::min();]=] [=[return a >= 0 ? std::numeric_limits<std::int64_t>::max() : a - b;]=])

# V2.1.2: keep observation and dispatch clocks distinct. Legacy callers use
# a single clock; new callers supply the actual capture timestamp.
v3_fix(PredictiveController.h [=[        last_update_us_ = 0;]=] [=[        last_update_us_ = 0;
        last_observation_us_ = 0;]=])
v3_fix(PredictiveController.h [=[    Move2D Update(double ex, double ey, uint64_t now_us, double dt_seconds = 0.0) {
        if (last_update_us_ != 0 && now_us <= last_update_us_) {]=] [=[    Move2D Update(double ex, double ey, uint64_t now_us, double dt_seconds = 0.0) {
        return UpdateObserved(ex, ey, now_us, now_us, dt_seconds);
    }

    Move2D UpdateObserved(double ex, double ey, uint64_t captured_us, uint64_t now_us, double dt_seconds = 0.0) {
        if (captured_us > now_us ||
            (last_update_us_ != 0 && now_us <= last_update_us_) ||
            (last_observation_us_ != 0 && (captured_us <= last_observation_us_ ||
                captured_us - last_observation_us_ <= 100))) {]=])
v3_fix(PredictiveController.h [=[        last_update_us_ = now_us;

        Move2D out;
        out.dx = UpdateAxis(ex, kp_x_, state_x_, now_us, dt, enable_ff_x_);
        out.dy = UpdateAxis(ey, kp_y_, state_y_, now_us, dt, enable_ff_y_);]=] [=[        last_update_us_ = now_us;
        last_observation_us_ = captured_us;

        Move2D out;
        out.dx = UpdateAxis(ex, kp_x_, state_x_, captured_us, dt, enable_ff_x_);
        out.dy = UpdateAxis(ey, kp_y_, state_y_, captured_us, dt, enable_ff_y_);]=])
v3_fix(PredictiveController.h [=[double UpdateAxis(double visual_error, double kp, AxisState& state, uint64_t now_us,]=] [=[double UpdateAxis(double visual_error, double kp, AxisState& state, uint64_t captured_us,]=])
v3_fix(PredictiveController.h [=[GetInFlightDx(now_us, latency_sec_)]=] [=[GetInFlightDx(captured_us, latency_sec_)]=])
v3_fix(PredictiveController.h [=[state.velocity_estimator.Update(target_displacement, now_us)]=] [=[state.velocity_estimator.Update(target_displacement, captured_us)]=])
v3_fix(PredictiveController.h [=[    uint64_t last_update_us_ = 0;]=] [=[    uint64_t last_update_us_ = 0;
    uint64_t last_observation_us_ = 0;]=])
v3_fix(PredictiveController.h [=[            if (last_update_us_ != 0 && now_us > last_update_us_) {
                dt = std::clamp(
                    static_cast<double>(now_us - last_update_us_) / 1000000.0,]=] [=[            if (last_observation_us_ != 0 && captured_us > last_observation_us_) {
                dt = std::clamp(
                    static_cast<double>(captured_us - last_observation_us_) / 1000000.0,]=])
# Remaining distance along the original error direction. Opposite pending
# motion increases it; already crossed reference cannot grant more room.
v3_fix(PredictiveController.h [=[        const double true_remaining = (std::max)(0.0, std::abs(visual_error) - std::abs(pending_px));]=] [=[        const double error_direction = (visual_error > 0.0) ? 1.0 : (visual_error < 0.0 ? -1.0 : 0.0);
        const double true_remaining = (std::max)(0.0, error_direction * (visual_error - pending_px));]=])
