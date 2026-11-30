#include "../src/observation_gap.h"
#include "../src/output_cancel_gate.h"
#include <cstdlib>
#include <iostream>
#include <future>
#include <thread>
using namespace std::chrono_literals;
static void check(bool ok,const char* what){if(!ok){std::cerr<<what<<'\n';std::exit(1);}}
int main(){
    using S=ObservationGap::State;
    ObservationGap gap;const auto t=ObservationGap::Clock::time_point{}+1s;
    auto put=[&](bool found,int ms){return gap.record(found,t+std::chrono::milliseconds(ms),t+std::chrono::milliseconds(ms));};
    check(put(false,0)&&gap.snapshot().state==S::NoHistory&&gap.snapshot().episodes==0,"cold miss");
    check(put(true,10)&&put(false,20)&&put(false,30),"ordered observations");
    auto s=gap.snapshot();check(s.state==S::Missing&&s.frames==2&&s.episodes==1,"consecutive misses");
    check(put(true,60)&&gap.snapshot().shortRecoveries==1,"inclusive 50ms recovery");
    check(put(false,70),"new missing episode");
    gap.advance(t+111ms);s=gap.snapshot();
    check(s.state==S::Expired&&s.expired==1&&s.frames==1,"timeout without new results");
    gap.advance(t+171ms);s=gap.snapshot();
    check(s.state==S::Stalled&&s.stalls==1&&s.frames==1,"stall without invented misses");
    gap.advance(t+180ms);check(gap.snapshot().stalls==1,"no double count");
    check(put(true,190)&&gap.snapshot().state==S::Observed,"recover from stall");
    check(!put(true,189)&&!put(true,190)&&!put(false,188),"backwards and duplicate results rejected");
    check(!gap.record(true,t+210ms,t+200ms),"future sample rejected");
    check(gap.snapshot().rejected==4&&gap.snapshot().state==S::Observed,"rejections do not alter state");
    check(put(false,250)&&gap.snapshot().state==S::Expired&&gap.snapshot().expired==2,"late first miss expires");
    gap.clear();check(gap.snapshot().frames==0&&gap.snapshot().episodes==3&&gap.snapshot().state==S::NoHistory,"clear retains counters");
    check(!put(true,249),"clear retains watermark");
    check(put(true,260)&&put(false,270)&&put(true,311)&&gap.snapshot().expired==3&&gap.snapshot().shortRecoveries==1,"late recovery expires once");
    gap.advance(t+412ms);check(gap.snapshot().state==S::Stalled&&gap.snapshot().stalls==2,"observed stall");
    OutputCancelGate gate;check(!gate.valid(gate.token()),"initial disarmed");
    gate.setArmed(true);auto token=gate.token();check(gate.valid(token),"armed");
    gate.setArmed(true);check(gate.valid(token),"idempotent arm");
    gate.setArmed(false);gate.setArmed(true);check(!gate.valid(token),"release rearm invalidates token");
    token=gate.token();
    auto guard=gate.acquireWrite();check(gate.valid(token),"worker holds write gate");
    std::promise<void> invalidated,finished;auto i=invalidated.get_future();auto f=finished.get_future();
    std::thread cancel([&]{gate.invalidate();invalidated.set_value();gate.waitForWrite();finished.set_value();});
    i.wait();check(!gate.valid(token),"cancellation invalidates old token");
    check(f.wait_for(0ms)==std::future_status::timeout,"cancellation waits for committed write");
    guard.unlock();f.wait();cancel.join();
    auto next=gate.acquireWrite();check(!gate.valid(token)&&gate.valid(gate.token()),"old token rejected after barrier");
    std::cout<<"Observation gap and cancellation gate tests passed\n";
}
