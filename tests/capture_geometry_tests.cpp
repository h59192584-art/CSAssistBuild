#include "../src/capture_geometry.h"
#include <iostream>
#include <limits>
int main(){
    int fail=0;
    auto expect=[&](CaptureRegion r,int x,int y,int w,int h){
        if(r.x!=x||r.y!=y||r.width!=w||r.height!=h){std::cerr<<"ROI mismatch\n";++fail;}
    };
    expect(captureRegion(2560,1440,416,0,0),1072,512,416,416);
    expect(captureRegion(1920,1080,256,0,0),832,412,256,256);
    expect(captureRegion(1920,1080,640,10,-20),650,200,640,640);
    expect(captureRegion(300,200,416,0,0),0,0,300,200);
    expect(captureRegion(1920,1080,416,std::numeric_limits<int>::max(),std::numeric_limits<int>::min()),1504,0,416,416);
    expect(captureRegion(0,1080,416,0,0),0,0,0,0);
    expect(captureRegion(1920,1080,0,0,0),0,0,0,0);
    expect(captureRegion(1921,1081,416,0,0),752,332,416,416);
    if(fail)return 1;
    std::cout<<"Capture geometry: 8 cases passed\n";
}
