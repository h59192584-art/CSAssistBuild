#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>

// No device I/O here. Inference publishes the capture timestamp of the latest
// accepted selected observation; the single serial worker owns the mask state.
class PhysicalMotionGate {
public:
    using Clock=std::chrono::steady_clock;
    // v8: hysteresis. Engage needs a fresh observation (45 ms); once engaged the
    // mask is held for up to 300 ms without a new one. Without this the mask
    // flapped on every detection gap: each flap writes three serial commands and
    // lets a burst of physical deltas through, which feels like the cursor
    // stalling and spoils the aim.
    static constexpr auto engageAge=std::chrono::milliseconds(45);
    static constexpr auto holdAge=std::chrono::milliseconds(300);
    void publish(bool found,Clock::time_point captured) noexcept {
        observation_.store(found?captured.time_since_epoch().count():0,std::memory_order_release);
    }
    bool desired(Clock::time_point now,bool armed,bool both,bool emergency,bool foregroundChanged) noexcept {
        if(!both){blocked_=false;engaged_=false;}
        else if(emergency||foregroundChanged){blocked_=true;engaged_=false;}
        if(!armed||!both||emergency||blocked_){engaged_=false;return false;}
        const auto ticks=observation_.load(std::memory_order_acquire);
        if(!ticks){engaged_=false;return false;}
        const auto captured=Clock::time_point(Clock::duration(ticks));
        if(now<captured){engaged_=false;return false;}
        const auto age=now-captured;
        if(age<=engageAge){engaged_=true;return true;}
        return engaged_&&age<=holdAge;
    }
    static bool axesMasked(uint16_t locks) noexcept {
        constexpr uint16_t x=1u<<5, xp=1u<<6, xn=1u<<7, y=1u<<8, yp=1u<<9, yn=1u<<10;
        return ((locks&x)||((locks&xp)&&(locks&xn)))&&((locks&y)||((locks&yp)&&(locks&yn)));
    }
    static bool axesClear(uint16_t locks) noexcept {return (locks&0x07e0u)==0;}
private:
    std::atomic<Clock::duration::rep> observation_{0};
    bool blocked_=false; // single serial worker only
    bool engaged_=false; // hysteresis state, single serial worker only
};

 // Host-side conservative lease tracking. Ordinary data writes must never
 // renew this clock; only explicit successful mask/lease/heartbeat commands do.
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
