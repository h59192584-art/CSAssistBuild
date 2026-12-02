#pragma once
#include <algorithm>
#include <cstdint>
struct CaptureRegion { int x,y,width,height; };
inline CaptureRegion captureRegion(int width,int height,int size,int ox,int oy) noexcept {
    if(width<=0||height<=0||size<=0)return {0,0,0,0};
    const int w=std::min(width,size),h=std::min(height,size);
    const auto x=std::clamp<int64_t>(static_cast<int64_t>((width-w)/2)+ox,0,width-w);
    const auto y=std::clamp<int64_t>(static_cast<int64_t>((height-h)/2)+oy,0,height-h);
    return {static_cast<int>(x),static_cast<int>(y),w,h};
}
