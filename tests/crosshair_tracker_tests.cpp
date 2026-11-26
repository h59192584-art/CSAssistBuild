#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>
#include "../src/crosshair_detector.h"

static void check(bool ok,const char* message) {
    if(!ok) { std::cerr<<"FAILED: "<<message<<"\n"; std::exit(11); }
}

template<size_t Channels>
static void putPixel(std::vector<uint8_t>& image,int w,int h,int x,int y,
                     uint8_t b,uint8_t g,uint8_t r) {
    if(x<0||y<0||x>=w||y>=h)return;
    const size_t i=(static_cast<size_t>(y)*w+x)*Channels;
    image[i]=b;image[i+1]=g;image[i+2]=r;
    if constexpr(Channels==4)image[i+3]=255;
}

template<size_t Channels>
static void drawCross(std::vector<uint8_t>& image,int w,int h,int cx,int cy,
                      uint8_t b,uint8_t g,uint8_t r) {
    for(int x=cx-10;x<=cx+10;++x)putPixel<Channels>(image,w,h,x,cy,b,g,r);
    for(int y=cy-10;y<=cy+10;++y)putPixel<Channels>(image,w,h,cx,y,b,g,r);
}

int main() {
    constexpr int w=128,h=128;
    CrosshairTracker tracker;
    const auto path=std::filesystem::temp_directory_path()/L"csassist_v129_crosshair_test.dat";
    check(tracker.initialize(path),"tracker initialization should succeed");

    // HSV red range wraps across hue 0/179, as in the supplied V2 detector.
    CrosshairSettings hsv;
    hsv.colorMode=1;hsv.searchRadius=40;hsv.minPixels=3;
    hsv.hMin=170;hsv.hMax=10;hsv.sMin=150;hsv.sMax=255;hsv.vMin=150;hsv.vMax=255;
    tracker.setSettings(hsv);tracker.setEnabled(true);
    std::vector<uint8_t> bgr(static_cast<size_t>(w)*h*3,0);
    drawCross<3>(bgr,w,h,72,70,0,0,255);
    // A disconnected same-colour distractor near the search edge must not pull the centroid.
    for(int y=62;y<=66;++y)for(int x=88;x<=92;++x)putPixel<3>(bgr,w,h,x,y,0,0,255);
    double x=0,y=0;
    tracker.update(bgr.data(),w,h,x,y);
    check(tracker.tracking(),"manual HSV should detect a red crosshair across hue wrap");
    check(std::abs(x-72.0)<1.5&&std::abs(y-70.0)<1.5,
          "component clustering should reject a disconnected edge distractor");

    // Direct BGRA path must produce the same result without an intermediate BGR image.
    tracker.reset();
    tracker.setSettings(hsv);tracker.setEnabled(true);
    std::vector<uint8_t> bgra(static_cast<size_t>(w)*h*4,0);
    drawCross<4>(bgra,w,h,67,61,0,0,255);
    tracker.updateBgra(bgra.data(),w,h,x,y);
    check(tracker.tracking()&&std::abs(x-67.0)<1.5&&std::abs(y-61.0)<1.5,
          "direct BGRA detection should return ROI-local reticle coordinates");

    // RGB distance mode.
    CrosshairSettings rgb;
    rgb.colorMode=2;rgb.searchRadius=40;rgb.minPixels=3;
    rgb.rgbR=0;rgb.rgbG=255;rgb.rgbB=0;rgb.rgbTolerance=12;
    tracker.setSettings(rgb);tracker.setEnabled(true);
    std::fill(bgr.begin(),bgr.end(),0);
    drawCross<3>(bgr,w,h,65,66,0,255,0);
    tracker.update(bgr.data(),w,h,x,y);
    check(tracker.tracking()&&std::abs(x-65.0)<1.5&&std::abs(y-66.0)<1.5,
          "manual RGB tolerance mode should detect green reticle");

    // Bounded coast and fail-closed after the configured short loss window.
    std::fill(bgr.begin(),bgr.end(),0);
    tracker.update(bgr.data(),w,h,x,y);
    check(tracker.tracking()&&tracker.lostFrames()==1,"tracker should coast for one missing frame");
    tracker.update(bgr.data(),w,h,x,y);
    check(tracker.tracking()&&tracker.lostFrames()==2,"tracker should coast for two missing frames");
    tracker.update(bgr.data(),w,h,x,y);
    check(!tracker.tracking(),"tracker must fail closed after two coast frames");

    // When the reticle is not visible, the tracker reports the ROI center.
    // V1.37 uses this as a valid fallback origin instead of suppressing target selection.
    tracker.reset();tracker.setSettings(rgb);tracker.setEnabled(true);
    std::fill(bgr.begin(),bgr.end(),0);
    tracker.update(bgr.data(),w,h,x,y);
    check(!tracker.tracking()&&std::abs(x-w*0.5)<1e-9&&std::abs(y-h*0.5)<1e-9,
          "missing reticle should provide ROI-center fallback coordinates");

    std::error_code ec;std::filesystem::remove(path,ec);
    std::cout<<"Crosshair V1.37 tests passed: HSV wrap, RGB mode, direct BGRA, component cluster, bounded coast, center fallback.\n";
    return 0;
}