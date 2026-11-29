#include "../src/pid_udp.h"
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>

namespace {
void check(bool ok, const char* message) {
    if (!ok) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

bool nearlyEqual(double lhs, double rhs) { return std::abs(lhs - rhs) < 1e-8; }

void captureIntervals() {
    PredictiveController reference, jitter;
    constexpr std::array<uint64_t, 5> ages{4000, 11000, 6000, 13000, 5000};
    for (int i = 0; i < 120; ++i) {
        const uint64_t capture = 100000 + i * 10000;
        const double x = 40.0 + 5.0 * i;
        auto a = reference.UpdateFrame(x, -x, capture, capture + 7000);
        auto b = jitter.UpdateFrame(x, -x, capture, capture + ages[i % ages.size()]);
        check(nearlyEqual(reference.DiagX().velocity, jitter.DiagX().velocity) &&
              nearlyEqual(a.dy, b.dy), "inference jitter distorted frame velocity or the feedback-only axis");
        if (i == 1) check(jitter.DiagX().velocity > 0.0, "second observation must contribute velocity");
        if (i == 40) {
            check(jitter.UpdateFrame(999, 999, capture, capture + 8000).dx == 0, "duplicate capture");
            check(jitter.UpdateFrame(999, 999, capture - 1000, capture + 9000).dx == 0, "late capture");
            check(jitter.UpdateFrame(999, 999, capture + 100, capture + 9000).dx == 0, "short interval");
            check(jitter.UpdateFrame(999, 999, capture + 9000, capture + 1000).dx == 0, "future capture");
        }
    }
    check(std::abs(jitter.DiagX().velocity - 500.0) < .01, "incorrect 500 px/s estimate");
    check(nearlyEqual(reference.ForecastHorizonMs(), 70.0) && nearlyEqual(reference.WriteToCaptureMs(), 43.0),
          "nominal capture age was counted twice");
    check(nearlyEqual(jitter.ForecastHorizonMs(), ages[119 % ages.size()] * .001 + jitter.WriteToCaptureMs() + 20.0),
          "forecast did not use current frame age");
}

void pendingAtCapture() {
    PredictiveController c;
    c.SetLatencyMs(10);
    c.NotifyInjected(150000, 4, -3);
    c.NotifyInjected(90000, 5, 2);
    c.UpdateFrame(5, 8, 140000, 170000);
    check(nearlyEqual(c.DiagX().pending_px, 4) && nearlyEqual(c.DiagY().pending_px, -3), "post-capture write treated as visible");
    c.UpdateFrame(1, 11, 160000, 180000);
    check(nearlyEqual(c.DiagX().pending_px, 0) && nearlyEqual(c.DiagY().pending_px, 0), "visible write still counted");
    check(nearlyEqual(c.DiagX().velocity, 0) && nearlyEqual(c.DiagY().velocity, 0), "self motion interpreted as object velocity");

    c.NotifyInjected(290000, 7, 0);
    const auto first = c.UpdateFrame(90, -10, 280001, 295000);
    check(first.new_baseline && first.dx == 0 && first.dy == 0, "gap emitted old output");
    check(!c.DiagX().valid && nearlyEqual(c.DiagX().pending_px, 7), "fresh baseline discarded pending write");
}

void directionalBrake() {
    for (double sign : {-1.0, 1.0}) {
        PredictiveController c;
        c.SetGainRate(1);
        c.SetFeedforwardX(false);
        c.SetFeedforwardY(false);
        c.SetKpY(1.5);
        c.Update(4 * sign, 4 * sign, 100000);
        c.NotifyInjected(101000, -6 * sign, 2 * sign);
        auto out = c.Update(4 * sign, 4 * sign, 110000);
        check(nearlyEqual(c.DiagX().true_remaining, 10) && nearlyEqual(out.dx, 5 * sign), "braking against an opposing write");
        check(nearlyEqual(c.DiagY().true_remaining, 2) && nearlyEqual(out.dy, 1.7 * sign), "same-direction brake changed");
    }
}

void confirmedChangeOfMotion() {
    for (double sign : {-1.0, 1.0}) {
        VelocityEstimator stop, turn;
        for (int i = 0; i <= 100; ++i) {
            stop.Update(5 * sign, 10000 * i);
            turn.Update(5 * sign, 10000 * i);
        }
        check(turn.Update(-5 * sign, 1010000) * sign > 0, "single opposite sample flipped direction");
        check(turn.Update(-5 * sign, 1020000) * sign < 0, "confirmed reversal kept the old direction");
        stop.Update(0, 1010000);
        check(std::abs(stop.Update(0, 1020000)) < 90, "confirmed stop retained stale lead");
    }
}

void senderHalfCounts() {
    using namespace std::chrono;
    for (double sign : {-1.0, 1.0}) {
        PidSettings settings;
        settings.v3.ffX = settings.v3.ffY = false;
        settings.v3.gainRate = 1;
        settings.v3.latencyMs = 200;
        UdpPidSender sender("127.0.0.1", 46792, settings);
        const auto t = steady_clock::now() - milliseconds(80);
        auto send = [&](double error, int ms) {
            return sender.send(sign * error, 0.0, 0.0, 0.0, t + milliseconds(ms));
        };
        check(send(1, 0) == UdpSendResult::NoMovement, "baseline sent a packet");
        check(send(1, 10) == UdpSendResult::Sent && sender.lastDx() == int(sign), "half-count setup failed");
        check(send(999, 10) == UdpSendResult::NoMovement, "duplicate leaked rounding residue");
        check(send(999, 5) == UdpSendResult::NoMovement, "late frame leaked rounding residue");
        check(send(1, 20) == UdpSendResult::NoMovement, "zero command produced a reverse count");
        check(send(2, 30) == UdpSendResult::NoMovement, "fraction was discarded on a skipped frame");
        check(send(2, 40) == UdpSendResult::Sent && sender.lastDx() == int(sign), "fractional motion was lost");
    }
}
}

int main() {
    captureIntervals();
    pendingAtCapture();
    directionalBrake();
    confirmedChangeOfMotion();
    senderHalfCounts();
    std::cout << "V3 capture, feedback, braking, transitions and sender regression tests passed\n";
}
