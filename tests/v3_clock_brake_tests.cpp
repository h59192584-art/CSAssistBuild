#include "PredictiveController.h"
#include <cmath>
#include <iostream>
#include <cstdlib>
#include <array>
static void check(bool ok,const char* name){if(!ok){std::cerr<<name<<'\n';std::exit(1);}}
static bool near(double a,double b){return std::abs(a-b)<1e-9;}
int main(){
    // Fixed observation sequence with two different processing-delay patterns.
    // No physical device output: compare estimates and diagnostics only.
    for(bool withRecords:{false,true}){
        PredictiveController a,b;a.SetGainRate(1);b.SetGainRate(1);
        double maxDiff=0,err2=0;
        int count=0;
        for(int i=0;i<300;++i){
            const uint64_t t=100000+10000*i;
            // A known command sequence, assumed visible at capture after 50 ms.
            if(withRecords&&i>0){a.NotifyInjected(t-5000,2,-1);b.NotifyInjected(t-5000,2,-1);}
            const int visible=withRecords?(std::max)(0,i-5):0;
            const double x=100+5.0*i-2.0*visible,y=100-3.0*i+visible;
            auto x1=a.UpdateObserved(x,y,t,t+4000,.01);
            auto x2=b.UpdateObserved(x,y,t,t+(i%2?10000:4000),.01);
            check(near(x1.dx,x2.dx)&&near(x1.dy,x2.dy),"processing jitter cannot change same observed sequence output");
            check(near(a.DiagX().pending_px,b.DiagX().pending_px),"processing jitter cannot alter capture-aligned pending estimate");
            maxDiff=(std::max)(maxDiff,std::abs(a.DiagX().velocity-b.DiagX().velocity));
            if(i>=100){err2+=std::pow(b.DiagX().velocity-500,2);++count;}
        }
        std::cout<<"clock invariance with records="<<withRecords<<": max difference="<<maxDiff<<", RMSE="<<std::sqrt(err2/count)<<"\n";
        check(maxDiff<1e-9&&std::sqrt(err2/count)<0.01,"capture clock recovers known uniform motion in fixed-delay model");
    }
    // Commands after the capture are not visible in that observation, even if
    // already recorded before processing completes.
    {
        PredictiveController c;c.SetGainRate(1);c.SetFeedforwardX(false);
        c.UpdateObserved(10,0,100000,105000,.01);
        c.NotifyInjected(111000,4,0);
        c.UpdateObserved(10,0,110000,115000,.01);
        check(near(c.DiagX().pending_px,4),"post-capture command remains pending");
        auto bad=c.UpdateObserved(999,999,110000,116000,.01);
        check(bad.dx==0&&bad.dy==0&&!c.DiagX().valid,"duplicate capture rejected");
        bad=c.UpdateObserved(999,999,109000,117000,.01);
        check(bad.dx==0&&!c.DiagX().valid,"reordered capture rejected");
        bad=c.UpdateObserved(999,999,120000,119000,.01);
        check(bad.dx==0&&!c.DiagX().valid,"future capture rejected");
        bad=c.UpdateObserved(999,999,110050,118000,.01);
        check(bad.dx==0&&!c.DiagX().valid,"too-short capture interval rejected");
        c.UpdateObserved(10,0,120000,125000,.01);
        check(near(c.DiagX().pending_px,4),"rejected observations leave pending state intact");
        c.ResetTracking();c.UpdateObserved(10,0,130000,135000,.01);
        check(near(c.DiagX().pending_px,4),"reset preserves pending ledger");
    }
    // Signed distance projected on original error direction, with crossing and zero boundaries.
    for(double sign:{-1.,1.})for(double pending:{-8.,0.,8.,10.,12.}){
        PredictiveController c;c.SetGainRate(1);c.SetKpX(1.5);c.SetFeedforwardX(false);
        c.UpdateObserved(sign*10,0,100000,104000,.01);
        c.NotifyInjected(105000,sign*pending,0);
        auto o=c.UpdateObserved(sign*10,0,110000,114000,.01);
        const double expected=(std::max)(0.,10-pending);
        check(near(c.DiagX().true_remaining,expected),"signed remaining distance");
        check(std::abs(o.dx)<=100,"absolute limit retained");
        if(pending<10)check(std::abs(o.dx)<=expected*.85+1e-9,"existing brake cap retained");
        if(pending==10)check(near(o.dx,0),"exactly covered error");
    }
    {
        PredictiveController c;c.SetFeedforwardX(false);c.Update(0,0,100000,.01);c.NotifyInjected(105000,8,0);c.Update(0,0,110000,.01);
        check(near(c.DiagX().true_remaining,0),"zero observation remaining defined");
    }
    std::cout<<"capture-clock and signed-distance regression passed\n";
}
