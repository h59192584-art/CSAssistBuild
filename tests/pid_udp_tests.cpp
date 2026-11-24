#include <iostream>
#include <cstdlib>
#include "../src/pid_udp.h"

static void check(bool ok,const char* message) {
    if(!ok) {
        std::cerr<<"FAILED: "<<message<<"\n";
        std::exit(10);
    }
}

int main() {
    PidSettings settings;
    settings.kpX=0.5;
    settings.kpY=0.12;
    settings.kiX=settings.kiY=settings.kdX=settings.kdY=0.0;
    settings.deadzone=1.5;
    settings.maxMove=0.0; // no user-configured cap
    settings.smooth=1.0;

    {
        UdpPidSender sender("127.0.0.1",9,settings);

        // Centered target must not create a zero-delta datagram.
        check(sender.send(208.0,208.0,416,416)==UdpSendResult::NoMovement,
              "centered target should be suppressed");
        check(sender.lastDx()==0&&sender.lastDy()==0,"centered output should be zero");
        check(sender.packetsSent()==0,"zero movement must not call sendto");

        // Kp=0.5 and 92 px error produces 46 px with maxMove=0.
        check(sender.send(300.0,208.0,416,416)==UdpSendResult::Sent,
              "nonzero movement should be sent");
        check(sender.lastDx()==46&&sender.lastDy()==0,
              "zero max-step should mean unlimited user clamp");
        check(sender.packetsSent()==1,"exactly one nonzero datagram should be sent");
    }

    settings.maxMove=5.0;
    {
        UdpPidSender limited("127.0.0.1",9,settings);
        check(limited.send(300.0,208.0,416,416)==UdpSendResult::Sent,
              "configured max-step should still send");
        check(limited.lastDx()==5,"configured max-step should clamp to five");
        check(limited.packetsSent()==1,"one clamped nonzero datagram should be sent");
    }

    std::cout<<"PID/UDP regression tests passed: zero datagrams suppressed, nonzero datagram counted, optional max-step works.\n";
    return 0;
}
