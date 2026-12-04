#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>

// Edge-triggered toggle: ignore a key already held at startup and repeat
// events until the main key is released. Only a new matching press toggles.
class MaskHotkeyToggle {
public:
    explicit MaskHotkeyToggle(bool enabled=false): enabled_(enabled) {}
    bool sample(bool mainDown,bool modifiersMatch) noexcept {
        const bool changed=seen_&&!lastDown_&&mainDown&&modifiersMatch;
        if(changed)enabled_=!enabled_;
        lastDown_=mainDown;seen_=true;return changed;
    }
    bool enabled() const noexcept {return enabled_;}
private:
    bool enabled_,seen_=false,lastDown_=false;
};

// No device I/O here. Inference publishes the capture timestamp of the latest
// accepted selected observation; the single serial worker owns the mask state.
class PhysicalMotionGate {
public:
    using Clock=std::chrono::steady_clock;
    static constexpr auto maxAge=std::chrono::milliseconds(100);
    void publish(bool found,Clock::time_point captured) noexcept {
        observation_.store(found?captured.time_since_epoch().count():0,std::memory_order_release);
    }
    bool desired(Clock::time_point now,bool armed,bool both,bool emergency,bool foregroundChanged) noexcept {
        if(!both) blocked_=false;
        else if(emergency||foregroundChanged) blocked_=true;
        if(!armed||!both||emergency||blocked_)return false;
        const auto ticks=observation_.load(std::memory_order_acquire);
        if(!ticks)return false;
        const auto captured=Clock::time_point(Clock::duration(ticks));
        return now>=captured&&now-captured<=maxAge;
    }
    static constexpr unsigned X=1u,Y=2u,XY=3u;
    static unsigned selectedAxes(bool x,bool y) noexcept {return (x?X:0u)|(y?Y:0u);}
    static bool axesMatch(uint16_t locks,unsigned axes) noexcept {
        if(axes>XY)return false;
        constexpr uint16_t x=1u<<5,xp=1u<<6,xn=1u<<7,y=1u<<8,yp=1u<<9,yn=1u<<10;
        const bool xFull=(locks&x)||((locks&xp)&&(locks&xn));
        const bool yFull=(locks&y)||((locks&yp)&&(locks&yn));
        return ((axes&X)?xFull:!(locks&(x|xp|xn)))&&((axes&Y)?yFull:!(locks&(y|yp|yn)));
    }
    static bool axesMasked(uint16_t locks) noexcept {
        constexpr uint16_t x=1u<<5, xp=1u<<6, xn=1u<<7, y=1u<<8, yp=1u<<9, yn=1u<<10;
        return ((locks&x)||((locks&xp)&&(locks&xn)))&&((locks&y)||((locks&yp)&&(locks&yn)));
    }
    static bool axesClear(uint16_t locks) noexcept {return (locks&0x07e0u)==0;}
private:
    std::atomic<Clock::duration::rep> observation_{0};
    bool blocked_=false; // single serial worker only
};
