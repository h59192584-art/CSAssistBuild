#include "../src/resource_governor.h"
#include <iostream>
#include <cstdlib>
static void check(bool v,const char* msg){if(!v){std::cerr<<msg<<'\n';std::exit(1);}}
int main(){
 ResourceGovernor g;g.configure({true,30,85,65});
 check(g.effectiveCap(60,1000)==60,"fallback");
 g.sample(90,1000,1000,60);check(g.effectiveCap(60,1000)==60,"first high");
 g.sample(90,1000,1100,60);check(g.effectiveCap(60,1100)==60,"duplicate ignored");
 g.sample(90,3000,3000,60);check(g.effectiveCap(60,3000)==50,"downshift");
 for(uint64_t t=5000;t<=11000;t+=2000)g.sample(99,t,t,60);
 check(g.effectiveCap(60,11000)==30,"floor");check(g.effectiveCap(15,11000)==15,"idle stays capped");
 for(uint64_t t=13000;t<=17000;t+=2000)g.sample(40,t,t,60);
 check(g.effectiveCap(60,17000)==40,"upshift");check(g.effectiveCap(60,28000)==60,"stale fallback");
 g.sample(95,30000,30000,60);check(g.effectiveCap(60,30000)==60,"first sample after gap resets old ceiling");
 g.sample(95,32000,32000,60);check(g.effectiveCap(60,32000)==50,"second new high sample downshifts");
 g.sample(95,50000,50000,60);check(g.effectiveCap(60,50000)==60,"gap without effectiveCap call resets ceiling and counts");
 g.configure({false,30,85,65});g.sample(99,29000,29000,60);check(g.effectiveCap(60,29000)==60,"disabled");
 FrameRateGate gate;using namespace std::chrono;auto start=steady_clock::time_point(seconds(1));int admitted=0;
 for(int i=0;i<180;++i)if(gate.allow(start+microseconds(5556LL*i),60,false))++admitted;
 check(admitted==60,"60/180 phase");check(gate.allow(start+seconds(2),60,false),"late frame");check(!gate.allow(start+seconds(2)+microseconds(1),60,false),"no catch-up burst");
 std::cout<<"resource governor and frame pacing tests passed\n";
}
