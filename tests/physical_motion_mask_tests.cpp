#include "../src/physical_motion_mask.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <iostream>
int main(){
    using G=PhysicalMotionGate;using namespace std::chrono_literals;
    MaskHotkeyToggle toggle;
    assert(!toggle.sample(true,true)); // held at startup
    assert(!toggle.enabled());
    assert(!toggle.sample(false,true));
    assert(toggle.sample(true,true)&&toggle.enabled());
    assert(!toggle.sample(true,true)&&toggle.enabled());
    assert(!toggle.sample(true,false)&&toggle.enabled());
    assert(!toggle.sample(false,false));
    assert(!toggle.sample(true,false)&&toggle.enabled());
    assert(!toggle.sample(true,true)&&toggle.enabled());
    assert(!toggle.sample(false,true));
    assert(toggle.sample(true,true)&&!toggle.enabled());
    MaskHotkeyToggle initial(true);assert(initial.enabled());
    G g;const auto t=G::Clock::time_point(1s);
    assert(!g.desired(t,true,true,false,false));
    g.publish(true,t);
    assert(!g.desired(t,false,true,false,false));
    assert(!g.desired(t,true,false,false,false));
    assert(g.desired(t,true,true,false,false));
    assert(g.desired(t+100ms,true,true,false,false));
    assert(!g.desired(t+101ms,true,true,false,false));
    assert(!g.desired(t-1ms,true,true,false,false));
    assert(!g.desired(t,true,true,true,false));
    assert(!g.desired(t,true,true,false,false));
    assert(!g.desired(t,true,false,false,false));
    assert(g.desired(t,true,true,false,false));
    assert(!g.desired(t,true,true,false,true));
    assert(!g.desired(t,true,true,false,false));
    assert(!g.desired(t,true,false,false,false));
    g.publish(false,{});
    assert(!g.desired(t,true,true,false,false));
    assert(G::axesMasked((1u<<5)|(1u<<8)));
    assert(G::axesMasked((1u<<6)|(1u<<7)|(1u<<9)|(1u<<10)));
    assert(!G::axesMasked((1u<<5)|(1u<<9)));
    assert(G::axesClear(0x001fu));
    assert(!G::axesClear(1u<<10));
    assert(G::selectedAxes(false,false)==0);
    assert(G::selectedAxes(true,false)==G::X);
    assert(G::selectedAxes(false,true)==G::Y);
    assert(G::selectedAxes(true,true)==G::XY);
    const uint16_t x=(1u<<6)|(1u<<7),y=(1u<<9)|(1u<<10);
    for(unsigned wanted=0;wanted<=3;++wanted)for(unsigned actual=0;actual<=3;++actual){
        const uint16_t locks=static_cast<uint16_t>(((actual&G::X)?x:0)|((actual&G::Y)?y:0));
        assert(G::axesMatch(locks,wanted)==(actual==wanted));
    }
    assert(!G::axesMatch(1u<<6,G::X));
    assert(!G::axesMatch(x|(1u<<9),G::X));
    assert(!G::axesMatch(y|(1u<<5),G::Y));
    assert(G::axesMatch((1u<<5)|(1u<<8),G::XY));
    assert(!G::axesMatch(0,4));
    std::cout<<"physical motion gate tests passed\n";
}
