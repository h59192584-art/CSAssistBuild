#pragma once
#include <chrono>
#include <cstdint>
#include <limits>

// Diagnostic observation history only: a missing measurement never authorizes output.
class ObservationGap {
public:
    using Clock = std::chrono::steady_clock;
    enum class State : unsigned { NoHistory, Observed, Missing, Expired };
    static constexpr auto historyLimit = std::chrono::milliseconds(50);
    void clear() noexcept { state_=State::NoHistory; haveLast_=false; frames_=0; }
    void observe(Clock::time_point at) noexcept {
        if(state_==State::Missing) {
            if(within(at)) ++shortRecoveries_; else ++expired_;
        }
        last_=at; haveLast_=true; state_=State::Observed; frames_=0;
    }
    void miss(Clock::time_point at) noexcept {
        if(frames_!=std::numeric_limits<std::uint32_t>::max()) ++frames_;
        if(state_==State::Observed) ++episodes_;
        if(haveLast_ && within(at)) { state_=State::Missing; return; }
        if(state_==State::Observed || state_==State::Missing) ++expired_;
        if(haveLast_) { state_=State::Expired; haveLast_=false; }
    }
    State state() const noexcept { return state_; }
    std::uint32_t frames() const noexcept { return frames_; }
    std::uint64_t episodes() const noexcept { return episodes_; }
    std::uint64_t shortRecoveries() const noexcept { return shortRecoveries_; }
    std::uint64_t expired() const noexcept { return expired_; }
private:
    bool within(Clock::time_point at) const noexcept {
        return at>=last_ && at-last_<=historyLimit;
    }
    State state_=State::NoHistory;
    Clock::time_point last_{};
    bool haveLast_=false;
    std::uint32_t frames_=0;
    std::uint64_t episodes_=0,shortRecoveries_=0,expired_=0;
};
