#include "../src/observation_gap.h"
#include <cstdlib>
#include <iostream>
using namespace std::chrono_literals;
static void check(bool ok,const char* what){if(!ok){std::cerr<<what<<'\n';std::exit(1);}}
int main(){
    using S=ObservationGap::State;
    ObservationGap gap; const auto t=ObservationGap::Clock::time_point{}+1s;
    gap.miss(t);check(gap.state()==S::NoHistory&&gap.episodes()==0,"cold loss");
    gap.observe(t+10ms);gap.miss(t+20ms);gap.miss(t+30ms);
    check(gap.state()==S::Missing&&gap.frames()==2&&gap.episodes()==1,"consecutive missing observations");
    gap.observe(t+50ms);check(gap.state()==S::Observed&&gap.frames()==0&&gap.shortRecoveries()==1,"short recovery");
    gap.miss(t+100ms);check(gap.state()==S::Missing,"inclusive boundary");
    gap.miss(t+101ms);check(gap.state()==S::Expired&&gap.expired()==1,"expiry");
    gap.miss(t+200ms);check(gap.expired()==1,"single expiry count");
    gap.observe(t+210ms);gap.miss(t+209ms);check(gap.state()==S::Expired,"backwards timestamps rejected");
    gap.clear();check(gap.state()==S::NoHistory&&gap.frames()==0&&gap.episodes()==3,"clear preserves cumulative counts");
    gap.observe(t+300ms);gap.miss(t+310ms);gap.observe(t+400ms);
    check(gap.shortRecoveries()==1&&gap.expired()==3,"late recovery counts expiry, not short recovery");
    std::cout<<"Observation gap tests passed\n";
}
