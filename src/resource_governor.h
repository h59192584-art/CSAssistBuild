#pragma once
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cmath>

// Bounded, conservative rate governor. The caller serializes access.
struct ResourceGovernorSettings {
    bool enabled=false;
    int minimumFps=30;
    int high=85;
    int low=65;
    bool operator==(const ResourceGovernorSettings&) const = default;
};
class ResourceGovernor {
    ResourceGovernorSettings cfg_{};
    int ceiling_=180,highCount_=0,lowCount_=0,load_=-1;
    uint64_t stamp_=0;
public:
    void configure(ResourceGovernorSettings s) noexcept {
        if(s==cfg_)return;
        cfg_=s;ceiling_=180;highCount_=lowCount_=0;load_=-1;stamp_=0;
    }
    ResourceGovernorSettings settings() const noexcept { return cfg_; }
    void sample(int load,uint64_t stamp,uint64_t now,int configuredCap) noexcept {
        if(!cfg_.enabled||load<0||load>100||stamp==0||stamp>now||now-stamp>10000||stamp<=stamp_)return;
        if(stamp_!=0&&stamp-stamp_>10000){ceiling_=180;highCount_=lowCount_=0;}
        stamp_=stamp;load_=load;
        const int top=std::clamp(configuredCap,1,180);
        const int floor=std::min(top,cfg_.minimumFps);
        ceiling_=std::clamp(ceiling_,floor,top);
        if(load>=cfg_.high) {
            lowCount_=0;
            if(++highCount_>=2) { ceiling_=std::max(floor,ceiling_-10);highCount_=0; }
        } else if(load<=cfg_.low) {
            highCount_=0;
            if(++lowCount_>=3) { ceiling_=std::min(top,ceiling_+10);lowCount_=0; }
        } else { highCount_=lowCount_=0; }
    }
    bool fresh(uint64_t now) const noexcept {return cfg_.enabled&&stamp_!=0&&now>=stamp_&&now-stamp_<=10000;}
    int effectiveCap(int requested,uint64_t now) noexcept {
        if(!fresh(now)) { ceiling_=180;highCount_=lowCount_=0;load_=-1;return requested; }
        return std::min(requested,ceiling_);
    }
    int load(uint64_t now) const noexcept {return fresh(now)?load_:-1;}
};

// Phase-preserving admission: never catch up missed periods by releasing a burst.
class FrameRateGate {
    using Clock=std::chrono::steady_clock;
    Clock::time_point next_{};
    int cap_=0;
    bool active_=false;
public:
    bool allow(Clock::time_point now,int cap,bool active) noexcept {
        cap=std::clamp(cap,1,180);
        const auto period=std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0/cap));
        if(cap!=cap_||active!=active_||next_==Clock::time_point{}) {
            cap_=cap;active_=active;next_=now+period;return true;
        }
        if(now<next_)return false;
        next_+=period;
        if(next_<=now)next_=now+period;
        return true;
    }
};
