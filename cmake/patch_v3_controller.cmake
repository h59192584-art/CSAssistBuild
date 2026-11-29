if(NOT DEFINED V3_UPSTREAM_DIR)
  set(V3_UPSTREAM_DIR "${CMAKE_CURRENT_BINARY_DIR}/v3_upstream")
endif()
set(V3_CONTROLLER_PATH "${V3_UPSTREAM_DIR}/PredictiveController.h")
if(NOT EXISTS "${V3_CONTROLLER_PATH}")
  message(FATAL_ERROR "V3 upstream PredictiveController.h not found: ${V3_CONTROLLER_PATH}")
endif()
file(READ "${V3_CONTROLLER_PATH}" V3_CONTROLLER)
macro(REPLACE_V3_ONCE OLD_TEXT NEW_TEXT LABEL)
  string(FIND "${V3_CONTROLLER}" "${OLD_TEXT}" _v3_pos)
  if(_v3_pos LESS 0)
    message(FATAL_ERROR "V3 controller patch anchor not found: ${LABEL}")
  endif()
  string(REPLACE "${OLD_TEXT}" "${NEW_TEXT}" V3_CONTROLLER "${V3_CONTROLLER}")
endmacro()

REPLACE_V3_ONCE([=[    void SetLatencyMs(double ms) { latency_sec_ = std::clamp(ms, 0.0, 200.0) / 1000.0; }]=] [=[    // Backward-compatible setter: apply one value to both time domains.
    void SetLatencyMs(double ms) { SetPredictionLatencyMs(ms); SetInFlightLatencyMs(ms); }
    void SetPredictionLatencyMs(double ms) { prediction_latency_sec_ = std::clamp(ms, 0.0, 200.0) / 1000.0; }
    void SetInFlightLatencyMs(double ms) { in_flight_latency_sec_ = std::clamp(ms, 0.0, 200.0) / 1000.0; }]=] "latency setters")
REPLACE_V3_ONCE([=[    double LatencySec() const { return latency_sec_; }]=] [=[    double LatencySec() const { return prediction_latency_sec_; }
    double InFlightLatencySec() const { return in_flight_latency_sec_; }]=] "latency getters")
REPLACE_V3_ONCE([=[    Move2D Update(double ex, double ey, uint64_t now_us, double dt_seconds = 0.0) {
        double dt = dt_seconds;
        if (dt <= 0.0) {
            if (last_update_us_ != 0 && now_us > last_update_us_) {
                dt = std::clamp(
                    static_cast<double>(now_us - last_update_us_) / 1000000.0,
                    0.001, 0.050);
            } else {
                dt = 0.016;
            }
        }
        last_update_us_ = now_us;

        Move2D out;
        out.dx = UpdateAxis(ex, kp_x_, state_x_, now_us, dt, enable_ff_x_);
        out.dy = UpdateAxis(ey, kp_y_, state_y_, now_us, dt, enable_ff_y_);
        return out;
    }]=] [=[    // Compatibility overload for callers that have only one timestamp.
    Move2D Update(double ex, double ey, uint64_t now_us, double dt_seconds = 0.0) {
        return Update(ex, ey, now_us, now_us, dt_seconds);
    }

    // sample_us is the source-frame timestamp used by the velocity observer;
    // now_us is wall-clock control time used by the in-flight command tracker.
    Move2D Update(double ex, double ey, uint64_t sample_us, uint64_t now_us,
                  double dt_seconds = 0.0) {
        double dt = dt_seconds;
        if (dt <= 0.0) {
            if (last_update_us_ != 0 && sample_us > last_update_us_) {
                dt = std::clamp(
                    static_cast<double>(sample_us - last_update_us_) / 1000000.0,
                    0.001, 0.050);
            } else {
                dt = 0.016;
            }
        }
        last_update_us_ = sample_us;

        Move2D out;
        out.dx = UpdateAxis(ex, kp_x_, state_x_, sample_us, now_us, dt, enable_ff_x_);
        out.dy = UpdateAxis(ey, kp_y_, state_y_, sample_us, now_us, dt, enable_ff_y_);
        return out;
    }]=] "separate sample and control clocks")
REPLACE_V3_ONCE([=[    double UpdateAxis(double visual_error, double kp, AxisState& state, uint64_t now_us,
                      double dt_seconds, bool enable_ff) {]=] [=[    double UpdateAxis(double visual_error, double kp, AxisState& state, uint64_t sample_us,
                      uint64_t now_us, double dt_seconds, bool enable_ff) {]=] "axis signature")
REPLACE_V3_ONCE([=[state.in_flight_tracker.GetInFlightDx(now_us, latency_sec_)]=] [=[state.in_flight_tracker.GetInFlightDx(now_us, in_flight_latency_sec_)]=] "in-flight delay")
REPLACE_V3_ONCE([=[state.velocity_estimator.Update(target_displacement, now_us)]=] [=[state.velocity_estimator.Update(target_displacement, sample_us)]=] "velocity timestamp")
REPLACE_V3_ONCE([=[target_velocity * (latency_sec_ + predict_sec_)]=] [=[target_velocity * (prediction_latency_sec_ + predict_sec_)]=] "prediction horizon")
REPLACE_V3_ONCE([=[15.0 + latency_sec_ * 400.0]=] [=[15.0 + prediction_latency_sec_ * 400.0]=] "brake threshold")
REPLACE_V3_ONCE([=[    double latency_sec_ = 0.05;]=] [=[    double prediction_latency_sec_ = 0.05;
    double in_flight_latency_sec_ = 0.05;]=] "latency storage")

file(WRITE "${V3_CONTROLLER_PATH}" "${V3_CONTROLLER}")
message(STATUS "V3 controller timing patch applied: split prediction/in-flight latency and source timestamp")
