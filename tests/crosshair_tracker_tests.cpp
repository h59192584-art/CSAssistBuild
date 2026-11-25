#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>
#include "../src/crosshair_detector.h"

static void check(bool ok,const char* message) {
    if(!ok) { std::cerr<<"FAILED: "<<message<<"\n"; std::exit(11); }
}

static void drawRedCross(std::vector<uint8_t>& bgr,int w,int h,int cx,int cy) {
    auto put=[&](int x,int y) {
        if(x<0||y<0||x>=w||y>=h)return;
        const size_t i=(static_cast<size_t>(y)*w+x)*3;
        bgr[i]=0;bgr[i+1]=0;bgr[i+2]=255;
    };
    for(int x=cx-10;x<=cx+10;++x)put(x,cy);
    for(int y=cy-10;y<=cy+10;++y)put(cx,y);
}

int main() {
    const auto path=std::filesystem::temp_directory_path()/L"csassist_v125_crosshair_test.dat";
    { std::ofstream f(path); f<<"0 255 255\n"; }
    CrosshairTracker tracker;
    check(tracker.initialize(path),"tracker initialization should succeed");
    tracker.setEnabled(true);
    constexpr int w=416,h=416;
    std::vector<uint8_t> frame(static_cast<size_t>(w)*h*3,0);
    drawRedCross(frame,w,h,230,195);
    double x=0,y=0;
    tracker.update(frame.data(),w,h,x,y);
    check(tracker.tracking(),"HSV connected-component tracker should find synthetic reticle");
    check(std::abs(x-230.0)<1.5&&std::abs(y-195.0)<1.5,
          "tracker should return the observed off-center reticle position");

    std::fill(frame.begin(),frame.end(),0);
    tracker.update(frame.data(),w,h,x,y);
    check(tracker.tracking()&&tracker.lostFrames()==1,
          "tracker should coast briefly for one missing frame");
    tracker.update(frame.data(),w,h,x,y);
    check(tracker.tracking()&&tracker.lostFrames()==2,
          "tracker should coast briefly for two missing frames");
    tracker.update(frame.data(),w,h,x,y);
    check(!tracker.tracking(),"tracker must fail closed after the short coast window");
    std::error_code ec;std::filesystem::remove(path,ec);
    std::cout<<"Crosshair tracker tests passed: off-center detection and bounded coast.\n";
    return 0;
}