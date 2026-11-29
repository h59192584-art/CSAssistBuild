// Build this fixture twice against the two controller versions, then run with the same inputs.
#include "PredictiveController.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace {
constexpr double kSpeed = 500.0;
constexpr std::array<int, 8> kAgeUs{3000, 9500, 6000, 11000, 4000, 7000, 4500, 8000};

auto advance(PredictiveController& c, double error, uint64_t capt, uint64_t host, double dt) {
#ifdef V3_REPLAY_211
    (void)capt;
    return c.Update(error, 0, host, dt);
#else
    (void)dt;
    return c.UpdateFrame(error, 0, capt, host);
#endif
}

void observer() {
    constexpr int warm = 140;
    PredictiveController moving, stopping, reversing, stationary;
    double velocitySq = 0, noiseSq = 0;
    int turnMs = -1, stopMs = -1;
    for (int i = 0; i < 300; ++i) {
        const uint64_t capt = 1000000 + i * 10000;
        const uint64_t host = capt + kAgeUs[i % kAgeUs.size()];
        const double ramp = 60 + 5 * i;
        advance(moving, ramp, capt, host, .01);
        advance(stopping, 60 + 5 * std::min(i, warm), capt, capt + 7000, .01);
        advance(reversing, i <= warm ? ramp : 60 + 5 * (2 * warm - i), capt, capt + 7000, .01);
        const double noise = .30 * std::sin(i * 1.27) + .15 * std::cos(i * .42);
        advance(stationary, 60.0 + noise, capt, capt + 7000, .01);
        if (i >= 50) {
            velocitySq += std::pow(moving.DiagX().velocity - kSpeed, 2);
            noiseSq += std::pow(stationary.DiagX().predict_px, 2);
        }
        if (i > warm) {
            if (turnMs < 0 && reversing.DiagX().velocity < 0) turnMs = (i - warm) * 10;
            if (stopMs < 0 && std::abs(stopping.DiagX().velocity) <= kSpeed * .1) stopMs = (i - warm) * 10;
        }
    }
    std::cout << "velocity_rmse_px_s," << std::sqrt(velocitySq / 250) << '\n'
              << "reversal_sign_ms," << turnMs << '\n'
              << "stop_to_10pct_ms," << stopMs << '\n'
              << "stationary_lead_rms_px," << std::sqrt(noiseSq / 250) << '\n';
}

enum class Path { Ramp, Mixed, Random };

uint32_t draw(uint32_t& state) {
    state = state * 1664525u + 1013904223u;
    return state >> 8;
}

void closedLoop(int fps, bool variableTiming, Path path, int writeDelayUs = 43000,
                uint32_t seed = 20261129) {
    struct Issued { uint64_t visible; int counts; };
    std::deque<Issued> writes;
    PredictiveController c;
    std::vector<double> errors;
    double target = 0.0, cursor = 0.0, residual = 0.0;
    uint64_t prev = 1000000;
    uint32_t rng = seed;
    int changeAt = 0;
    double randomSpeed = 0.0;
    for (int i = 0; i < 8 * fps; ++i) {
        const auto capt = 1000000 + static_cast<uint64_t>(std::llround(i * 1e6 / fps));
        const double dt = i == 0 ? 1.0 / fps : (capt - prev) * 1e-6;
        prev = capt;
        // At high frame rates scale jitter to keep all deliveries in capture order.
        int age = variableTiming ? 7000 + (kAgeUs[i % kAgeUs.size()] - 7000) * 100 / fps : 7000;
        if (path == Path::Random) age = 4000 + static_cast<int>(draw(rng) % 6001);
        const uint64_t host = capt + age;
        const double speed[] = {500, 0, -500, 250, -250, 0, 500, -500};
        if (path == Path::Random && i == changeAt) {
            changeAt += 6 + static_cast<int>(draw(rng) % 18);
            randomSpeed = static_cast<int>(draw(rng) % 1201) - 600;
        }
        double targetSpeed = kSpeed;
        if (path == Path::Mixed) targetSpeed = speed[(i * 2 / fps) % 8];
        if (path == Path::Random) targetSpeed = randomSpeed;
        target += targetSpeed * dt;
        while (!writes.empty() && writes.front().visible <= capt) {
            cursor += writes.front().counts;
            writes.pop_front();
        }
        const double actualError = target - cursor;
        const double jitterPx = .30 * std::sin(i * 1.27) + .15 * std::cos(i * .42);
        const auto out = advance(c, actualError + jitterPx, capt, host, dt);
        int counts = 0;
#ifdef V3_REPLAY_211
        counts = static_cast<int>(std::lround(out.dx + residual));
#else
        if (out.dx != 0) counts = static_cast<int>(std::lround(out.dx + residual));
#endif
        residual += out.dx - counts;
        if (counts) {
            c.NotifyInjected(host, counts, 0);
            writes.push_back({host + writeDelayUs, counts});
        }
        if (i >= fps) errors.push_back(std::abs(actualError));
    }
    double sum = 0;
    for (const double e : errors) sum += e;
    std::sort(errors.begin(), errors.end());
    const auto p95 = static_cast<size_t>(std::ceil(.95 * errors.size())) - 1;
    if (path == Path::Random) std::cout << "random_" << writeDelayUs / 1000 << "ms";
    else std::cout << (path == Path::Mixed ? "mixed" : "ramp");
    std::cout << '_' << fps << "hz_"
              << (variableTiming ? "variable" : "fixed") << "_age_mean_p95_px,"
              << sum / errors.size() << ',' << errors[p95] << '\n';
}
}

int main(int argc, char** argv) {
    std::cout << std::fixed << std::setprecision(4);
    if (argc == 2 && std::string(argv[1]) == "--seed-sweep") {
        for (uint32_t seed = 1; seed <= 64; ++seed) {
            for (int delay : {30000, 43000, 60000}) {
                std::cout << seed << ',';
                closedLoop(120, true, Path::Random, delay, seed);
            }
        }
        return 0;
    }
    if (argc != 1) return 2;
    observer();
    for (int fps : {60, 100, 160})
        for (bool variableTiming : {false, true})
            for (auto path : {Path::Ramp, Path::Mixed})
                closedLoop(fps, variableTiming, path);
    for (int writeDelayUs : {30000, 43000, 60000})
        closedLoop(120, true, Path::Random, writeDelayUs);
}
