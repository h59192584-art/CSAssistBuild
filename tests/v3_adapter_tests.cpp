#include <cmath>
#include <iostream>
#include <cstdlib>
#include "../src/pid_udp.h"
static void check(bool x,const char* msg){if(!x){std::cerr<<msg<<"\n";std::exit(1);}}
int main(){
    V3Adapter v;V3Settings s;s.ffX=s.ffY=false;s.gainRate=1;s.scaleX=2;s.scaleY=1;
    v.configure(s);v.reset();const auto t=std::chrono::steady_clock::time_point{}+std::chrono::seconds(1);
    auto first=v.update(10,0,t,.01);check(first.dx==0&&first.dy==0,"original first update initializes only");
    auto second=v.update(10,0,t+std::chrono::milliseconds(10),.01);check(std::abs(second.dx-2.5)<1e-9,"V3 proportional output with scale");
    v.record(t+std::chrono::milliseconds(10),2,0);
    v.update(10,0,t+std::chrono::milliseconds(20),.01);
    check(std::abs(v.diagX().pending_px-4)<1e-9,"written motion enters original in-flight tracker");
    v.reset();auto after=v.update(10,0,t+std::chrono::milliseconds(30),.01);check(after.dx==0,"reset initializes original controller");
    v.reset();
    v.updateObserved(10,0,t,t+std::chrono::milliseconds(4),.01);
    v.record(t+std::chrono::milliseconds(11),2,0);
    v.updateObserved(10,0,t+std::chrono::milliseconds(10),t+std::chrono::milliseconds(20),.01);
    check(std::abs(v.diagX().pending_px-4)<1e-9,"adapter uses original observation time");
    auto stale=v.updateObserved(100,0,t+std::chrono::milliseconds(10),t+std::chrono::milliseconds(21),.01);
    check(stale.dx==0&&!v.diagX().valid,"adapter rejects duplicate observation");
    std::cout<<"V3 controller adapter passed\n";
}
