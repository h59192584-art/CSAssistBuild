#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>

// No device I/O here. Inference publishes the capture timestamp of the latest
// accepted selected observation; the single serial worker owns the mask state.
class PhysicalMotionGate {
public:
    using Clock=std::chrono::steady_clock;
    static constexpr auto maxAge=std::chrono::milliseconds(100);
    // A single missed detection must not release/reapply the physical mask.
    // Keep the last positive observation for a short dropout grace only; a
    // sustained no-target period still releases the physical axes promptly.
    static constexpr auto noTargetGrace=std::chrono::milliseconds(45);
    void publish(bool found,Clock::time_point captured) noexcept {
        const auto stamp=captured.time_since_epoch().count();
        if(found&&stamp>0) {
            observation_.store(stamp,std::memory_order_release);
            noTargetSince_.store(0,std::memory_order_release);
        } else if(!found) {
            if(stamp<=0) {
                observation_.store(0,std::memory_order_release);
                noTargetSince_.store(0,std::memory_order_release);
            } else {
                Clock::duration::rep expected=0;
                noTargetSince_.compare_exchange_strong(expected,stamp,std::memory_order_acq_rel,std::memory_order_acquire);
            }
        }
    }
    bool desired(Clock::time_point now,bool armed,bool both,bool emergency,bool foregroundChanged) noexcept {
        if(!both) blocked_=false;
        else if(emergency||foregroundChanged) blocked_=true;
        if(!armed||!both||emergency||blocked_)return false;
        const auto missing=noTargetSince_.load(std::memory_order_acquire);
        if(missing) {
            const auto missingAt=Clock::time_point(Clock::duration(missing));
            if(now<missingAt||now-missingAt>noTargetGrace)return false;
        }
        const auto ticks=observation_.load(std::memory_order_acquire);
        if(!ticks)return false;
        const auto captured=Clock::time_point(Clock::duration(ticks));
        return now>=captured&&now-captured<=maxAge;
    }
    // The physical mask is only required while the user holds the two-button chord.
    // Outside that chord, preserve the pre-existing software movement output path.
    static bool mayWriteMove(bool maskEnabled,bool bothButtons,bool maskActive,bool maskDesired) noexcept {
        return !maskEnabled||!bothButtons||(maskActive&&maskDesired);
    }
    static bool axesMasked(uint16_t locks) noexcept {
        constexpr uint16_t x=1u<<5, xp=1u<<6, xn=1u<<7, y=1u<<8, yp=1u<<9, yn=1u<<10;
        return ((locks&x)||((locks&xp)&&(locks&xn)))&&((locks&y)||((locks&yp)&&(locks&yn)));
    }
    static bool axesClear(uint16_t locks) noexcept {return (locks&0x07e0u)==0;}
private:
    std::atomic<Clock::duration::rep> observation_{0};
    std::atomic<Clock::duration::rep> noTargetSince_{0};
    bool blocked_=false; // single serial worker only
};

 // Host-side deadline guard used only after firmware API v2 autorelease has
 // been configured and read back. It does not itself release device state;
 // the firmware lease is the crash-recovery mechanism on API v2.
class PhysicalMaskLease {
public:
    using Clock=std::chrono::steady_clock;
    static constexpr auto duration=std::chrono::milliseconds(250);
    static constexpr auto heartbeatInterval=std::chrono::milliseconds(80);
    void renewed(Clock::time_point commandStarted) noexcept { lastRenew_=commandStarted; initialized_=true; }
    bool expired(Clock::time_point now) const noexcept { return !initialized_||now-lastRenew_>=duration; }
    bool heartbeatDue(Clock::time_point now) const noexcept { return !initialized_||now-lastRenew_>=heartbeatInterval; }
    bool mayWrite(Clock::time_point now,bool enabled,bool active,bool desired) const noexcept {
        return !enabled||(active&&desired&&!expired(now));
    }
private:
    Clock::time_point lastRenew_{};
    bool initialized_=false;
};
