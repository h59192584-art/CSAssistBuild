#include <cmath>
#include <iostream>
#include <cstdlib>
#include "../src/pid_udp.h"
static void check(bool x,const char* msg){if(!x){std::cerr<<msg<<"\n";std::exit(1);}}
int main(){
    V3Adapter v;V3Settings s;s.ffX=s.ffY=false;s.gainRate=1;s.scaleX=2;s.scaleY=1;
    s.latencyMs=15;s.inFlightLatencyMs=50;
    v.configure(s);v.reset();const auto t=std::chrono::steady_clock::time_point{}+std::chrono::seconds(1);
    auto first=v.update(10,0,t,t,.01);check(first.dx==0&&first.dy==0,"original first update initializes only");
    auto second=v.update(10,0,t+std::chrono::milliseconds(10),t+std::chrono::milliseconds(15),.01);check(std::abs(second.dx-2.5)<1e-9,"V3 proportional output with scale");
    v.record(t+std::chrono::milliseconds(10),2,0);
    v.update(10,0,t+std::chrono::milliseconds(20),t+std::chrono::milliseconds(25),.01);
    check(std::abs(v.diagX().pending_px-4)<1e-9,"written motion enters original in-flight tracker");
    v.reset();auto after=v.update(10,0,t+std::chrono::milliseconds(30),t+std::chrono::milliseconds(35),.01);check(after.dx==0,"reset initializes original controller");
    std::cout<<"V3 original controller adapter passed\n";
}
