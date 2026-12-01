#pragma once
#include <chrono>
#include <cstdint>
#include <limits>

// Diagnostic state only. All access is serialized by the caller.
// Capture timestamps establish ordering; publication time drives expiry.
class ObservationGap {
public:
    using Clock=std::chrono::steady_clock;
    enum class State : unsigned { NoHistory, Observed, Missing, Expired, Stalled };
    static constexpr auto historyLimit=std::chrono::milliseconds(50);
    static constexpr auto stallLimit=std::chrono::milliseconds(100);
    struct Snapshot {
        State state=State::NoHistory;
        std::uint32_t frames=0;
        std::uint64_t episodes=0,shortRecoveries=0,expired=0,stalls=0,rejected=0;
    };
    void clear() noexcept {
        state_=State::NoHistory;haveLast_=false;haveArrival_=false;frames_=0;
        // Retain the monotonic timestamp watermark and cumulative counters.
    }
    bool record(bool found,Clock::time_point captured,Clock::time_point now) noexcept {
        if(captured>now || (haveCapture_&&captured<=lastCapture_) ||
           (haveArrival_&&now<lastArrival_)) {++rejected_;return false;}
        advance(now);
        haveCapture_=true;lastCapture_=captured;haveArrival_=true;lastArrival_=now;
        if(found) {
            if(state_==State::Missing)++shortRecoveries_;
            state_=State::Observed;haveLast_=true;lastSeen_=now;frames_=0;
        } else {
            if(frames_!=std::numeric_limits<std::uint32_t>::max())++frames_;
            if(state_==State::Observed)++episodes_;
            if(haveLast_)state_=State::Missing;
            else if(state_==State::Stalled)state_=State::NoHistory;
            advance(now);
        }
        return true;
    }
    // Called from telemetry even when no new inference result is produced.
    // A stall never invents missed frames or enables device output.
    void advance(Clock::time_point now) noexcept {
        if(haveLast_&&state_==State::Missing&&now>=lastSeen_&&now-lastSeen_>historyLimit) {
            state_=State::Expired;haveLast_=false;++expired_;
        }
        if(haveArrival_&&state_!=State::Stalled&&now>=lastArrival_&&now-lastArrival_>stallLimit) {
            state_=State::Stalled;haveLast_=false;++stalls_;
        }
    }
    void noteRejected() noexcept {++rejected_;}
    Snapshot snapshot() const noexcept {return {state_,frames_,episodes_,shortRecoveries_,expired_,stalls_,rejected_};}
private:
    State state_=State::NoHistory;
    Clock::time_point lastCapture_{},lastArrival_{},lastSeen_{};
    bool haveCapture_=false,haveArrival_=false,haveLast_=false;
    std::uint32_t frames_=0;
    std::uint64_t episodes_=0,shortRecoveries_=0,expired_=0,stalls_=0,rejected_=0;
};
