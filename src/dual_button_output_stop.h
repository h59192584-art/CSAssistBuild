#pragma once
#include <atomic>

// One-way manual safety inhibit: releasing the buttons cannot re-arm output.
// A new explicitly authorized application session is required.
class DualButtonOutputStop {
    const bool enabled_;
    std::atomic<bool> stopped_{false};
public:
    explicit DualButtonOutputStop(bool enabled=true) noexcept : enabled_(enabled) {}
    bool observe(bool left,bool right) noexcept {
        if(!enabled_)return false;
        if(left&&right)stopped_.store(true,std::memory_order_release);
        return stopped_.load(std::memory_order_acquire);
    }
    bool stopped() const noexcept {return stopped_.load(std::memory_order_acquire);}
};
