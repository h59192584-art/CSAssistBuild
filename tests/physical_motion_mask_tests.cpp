#include "../src/physical_motion_mask.h"
#include "../src/serial_write_all.h"
#include <string>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <iostream>
int main(){
    using G=PhysicalMotionGate;using namespace std::chrono_literals;
    G g;const auto t=G::Clock::time_point(1s);
    // Enabling the mask feature must not disable normal movement when the
    // two-button physical-mask chord is not held.
    assert(G::mayWriteMove(false,false,false,false));
    assert(G::mayWriteMove(true,false,false,false));
    assert(G::mayWriteMove(true,false,true,false));
    assert(G::mayWriteMove(true,true,true,true));
    assert(!G::mayWriteMove(true,true,false,false));
    assert(!G::mayWriteMove(true,true,true,false));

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

    // A single no-target frame should not toggle the serial mask. A sustained
    // dropout expires after a short grace, and a fresh positive frame recovers.
    G dropout;
    dropout.publish(true,t);
    assert(dropout.desired(t,true,true,false,false));
    dropout.publish(false,t+1ms);
    assert(dropout.desired(t+30ms,true,true,false,false));
    dropout.publish(false,t+20ms); // repeated misses do not extend the grace
    assert(!dropout.desired(t+47ms,true,true,false,false));
    dropout.publish(true,t+50ms);
    assert(dropout.desired(t+50ms,true,true,false,false));
    assert(G::axesMasked((1u<<5)|(1u<<8)));
    assert(G::axesMasked((1u<<6)|(1u<<7)|(1u<<9)|(1u<<10)));
    assert(!G::axesMasked((1u<<5)|(1u<<9)));
    assert(G::axesClear(0x001fu));
    assert(!G::axesClear(1u<<10));
    PhysicalMaskLease lease;
    assert(lease.expired(t));
    assert(lease.mayWrite(t,false,false,false));
    lease.renewed(t);
    assert(!lease.heartbeatDue(t+79ms));
    // Continuous move writes cannot move the explicit-renewal deadline.
    for(int i=1;i<80;++i)assert(lease.mayWrite(t+std::chrono::milliseconds(i),true,true,true));
    assert(lease.heartbeatDue(t+80ms));
    assert(!lease.mayWrite(t+80ms,true,false,true));
    assert(!lease.mayWrite(t+80ms,true,true,false));
    assert(!lease.expired(t+249ms));
    assert(lease.expired(t+250ms));
    assert(!lease.mayWrite(t+250ms,true,true,true));
    lease.renewed(t+80ms);
    assert(!lease.expired(t+250ms));
    assert(lease.expired(t+330ms));

    std::string written;
    const std::string command="abcdef";
    assert(completeSerialWrite(command.data(),command.size(),[&](const char* p,std::size_t n,std::size_t& sent){
        sent=n>2?2:n;written.append(p,sent);return true;
    }));
    assert(written==command);
    assert(!completeSerialWrite(command.data(),command.size(),[](const char*,std::size_t,std::size_t& sent){sent=0;return true;}));
    assert(!completeSerialWrite(command.data(),command.size(),[](const char*,std::size_t n,std::size_t& sent){sent=n+1;return true;}));
    assert(!completeSerialWrite(command.data(),command.size(),[](const char*,std::size_t,std::size_t&){return false;}));
    std::cout<<"physical motion gate and lease/partial write tests passed\n";
}
