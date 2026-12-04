#pragma once
#include <algorithm>
#include <cstdint>

inline int adaptiveWgcMinUpdateIntervalMs(int refreshHz) noexcept {
    if(refreshHz<=0)return 4;
    return std::clamp(500/refreshHz-1,1,16);
}

inline bool acceptDxgiPresentTimestamp(std::int64_t timestamp,std::int64_t& lastTimestamp) noexcept {
    if(timestamp<=0||timestamp<=lastTimestamp)return false;
    lastTimestamp=timestamp;
    return true;
}
