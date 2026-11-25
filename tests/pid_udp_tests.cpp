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

    // Crosshair-relative origin: error is target minus the supplied observed reticle,
    // not a hard-coded image center.
    settings.maxMove=0.0;
    settings.kpX=0.5; settings.kpY=0.12;
    settings.smooth=1.0; settings.deadzone=0.0;
    {
        UdpPidSender crosshair("127.0.0.1",9,settings);
        check(crosshair.send(300.0,200.0,220.0,190.0)==UdpSendResult::Sent,
              "crosshair-relative nonzero movement should send");
        check(crosshair.lastDx()==40&&crosshair.lastDy()==1,
              "crosshair origin should define both axis errors");
    }

    // Anti-windup keeps a bounded output even after sustained saturation.
    settings.kpX=0.0; settings.kiX=10.0; settings.kdX=0.0;
    settings.maxMove=2.0; settings.smooth=1.0;
    BoundedPidAxis axis;
    double out=0.0;
    for(int i=0;i<2000;++i)out=axis.update(10.0,0.01,settings.kpX,settings.kiX,settings.kdX,settings);
    check(out<=2.000001&&out>=-2.000001,"anti-windup output must remain within configured limit");

    std::cout<<"PID/UDP regression tests passed: zero suppression, optional cap, crosshair-relative origin, and bounded integral.\n";
    return 0;
}