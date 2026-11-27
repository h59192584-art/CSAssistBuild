#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include "../src/readback_metrics.h"
static void check(bool ok,const char* message){if(!ok){std::cerr<<"FAILED: "<<message<<"\n";std::exit(11);}}
int main(){
    using clock=std::chrono::steady_clock;
    const auto t0=clock::time_point{}+std::chrono::seconds(10);
    ReadbackTimingWindow w;
    w.record({t0,1,2,5,0.5,0.25});
    w.record({t0+std::chrono::milliseconds(100),2,4,7,1.0,0.5});
    w.record({t0+std::chrono::milliseconds(200),3,6,9,1.5,0.75});
    const auto s=w.snapshot(t0+std::chrono::milliseconds(250));
    check(s.samples==3,"recent sample count");
    check(std::abs(s.gpuLockWait.p50-2.0)<1e-9,"gpu lock p50");
    check(std::abs(s.queryCall.p95-4.0)<1e-9,"query call p95");
    check(std::abs(s.queryReadyAge.maximum-9.0)<1e-9,"query-ready age max");
    check(std::abs(s.map.p50-1.0)<1e-9,"map p50");
    check(std::abs(s.copy.maximum-0.75)<1e-9,"copy max");
    check(w.snapshot(t0+std::chrono::seconds(4)).samples==0,"old samples expire from window");
    std::cout<<"Readback timing-window regression tests passed.\n";
    return 0;
}
