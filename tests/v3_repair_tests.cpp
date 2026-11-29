#include "PredictiveController.h"
#include "SubFrameAccumulator.h"
#include <cmath>
#include <limits>
#include <iostream>
#include <cstdlib>
static void check(bool ok,const char* name){if(!ok){std::cerr<<name<<'\n';std::exit(1);}}
int main(){
    // Reproduce the old soft-start bypass in both directions, and check final cap.
    for(double sign:{-1.0,1.0}){
        PredictiveController c;c.SetKpX(1.5);c.SetFeedforwardX(false);c.SetGainRate(.3);
        c.Update(sign*10,0,100000,.016);
        for(int i=1;i<=20;++i){auto o=c.Update(sign*10,0,100000+i*16000,.016);
            check(std::abs(o.dx)<=8.5+1e-10,"soft-start cannot bypass brake");
            check(std::abs(o.dx-c.DiagX().final_output)<1e-10,"diagnostic matches result");}
    }
    {
        InFlightTracker t;t.PushMove(110000,7,2);t.PushMove(10000,3,4);
        check(t.GetInFlightDx(130000,.05)==7,"unordered record retained");
        check(t.GetInFlightDy(130000,.05)==2,"unordered y retained");
        check(std::abs(t.GetInFlightMagnitude(130000,.05)-std::hypot(7.,2.))<1e-10,"magnitude consistent");
        check(t.GetInFlightDx(160000,.05)==0,"window boundary excluded");
        t.PushMove(170000,2,0);t.PushMove(170001,std::numeric_limits<double>::infinity(),0);
        check(t.GetInFlightDx(160000,.05)==2,"future record semantics and invalid input");
        t.Reset();check(t.GetInFlightDx(160000,.05)==0,"full reset clears history");
        for(int i=0;i<1200;++i)t.PushMove(200000+i,1,0);
        check(t.GetInFlightDx(201200,.05)==1024,"bounded ring wraps");
    }
    {
        PredictiveController c;c.SetGainRate(1);c.SetFeedforwardX(false);c.NotifyInjected(100000,8,0);
        c.Update(10,0,110000,.01);c.ResetTarget();
        check(!c.DiagX().valid,"target reset clears diagnostics");
        check(c.Update(10,0,120000,.01).dx==0,"target reset initializes only");
        check(c.DiagX().pending_px==8,"target reset retains pending history");
        c.ResetTracking();c.Update(10,0,130000,.01);
        check(c.DiagX().pending_px==8,"tracking reset retains history");
        c.Reset();c.Update(10,0,140000,.01);check(c.DiagX().pending_px==0,"session reset clears history");
        check(c.Update(10,0,140000,.01).dx==0&&!c.DiagX().valid,"duplicate controller time rejected");
        check(std::isfinite(c.Update(10,0,150000,std::numeric_limits<double>::quiet_NaN()).dx),"invalid dt fallback finite");
    }
    {
        VelocityEstimator a,b;for(int i=0;i<20;++i){a.Update(5,100000+i*10000);b.Update(5,100000+i*10000);}
        a.Update(999,280000);a.Update(999,290000);a.Update(999,290050);a.Update(std::numeric_limits<double>::quiet_NaN(),300000);
        check(std::abs(a.Update(5,300000)-b.Update(5,300000))<1e-10,"invalid and reordered observations leave filter unchanged");
        check(a.Update(5,500000)==0,"gap resets filter");
        check(std::isfinite(a.Update(5,510000)),"gap resets timestamp baseline");
    }
    {
        SubFrameAccumulator a;int sum=0;for(int i=0;i<10;++i)sum+=a.consume({.4,0}).dx;
        check(sum==4,"normal fractional rounding");
        a.reset();sum=0;for(int i=0;i<10;++i)sum+=a.consume({-.4,0}).dx;
        check(sum==-4,"negative fractional rounding");
        a.reset();auto huge=a.consume({1e30,-1e30});
        check(huge.dx==std::numeric_limits<int>::max()&&huge.dy==std::numeric_limits<int>::min(),"extreme Q16 safely saturates");
        a.reset();check(a.consume({.5,-.5}).dx==1,"half rounding");
        a.setMaxStep(10);a.reset();auto limited=a.consume({100,-100});check(limited.dx==10&&limited.dy==-10,"step limit preserved");
    }
    std::cout<<"V3 repair regression groups passed (5/5)\n";
}
