#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include "../src/pid_udp.h"

static bool hasPacket(SOCKET s,int timeoutMs) {
    fd_set readSet;
    FD_ZERO(&readSet);
    FD_SET(s,&readSet);
    timeval tv{};
    tv.tv_sec=timeoutMs/1000;
    tv.tv_usec=(timeoutMs%1000)*1000;
    return select(0,&readSet,nullptr,nullptr,&tv)>0;
}

int main() {
    WSADATA wsa{};
    if(WSAStartup(MAKEWORD(2,2),&wsa)!=0) {
        std::cerr<<"WSAStartup failed\n";
        return 2;
    }

    SOCKET receiver=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
    if(receiver==INVALID_SOCKET) {
        WSACleanup();
        return 3;
    }
    sockaddr_in local{};
    local.sin_family=AF_INET;
    local.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    local.sin_port=0;
    if(bind(receiver,reinterpret_cast<sockaddr*>(&local),sizeof(local))==SOCKET_ERROR) {
        closesocket(receiver);WSACleanup();return 4;
    }
    int localLen=sizeof(local);
    if(getsockname(receiver,reinterpret_cast<sockaddr*>(&local),&localLen)==SOCKET_ERROR) {
        closesocket(receiver);WSACleanup();return 5;
    }

    PidSettings settings;
    settings.kpX=0.5;
    settings.kpY=0.12;
    settings.kiX=settings.kiY=settings.kdX=settings.kdY=0.0;
    settings.deadzone=1.5;
    settings.maxMove=0.0; // unlimited user cap
    settings.smooth=1.0;
    settings.enableHead=true;
    settings.enableBody=true;

    {
        UdpPidSender sender("127.0.0.1",ntohs(local.sin_port),settings);

        // Centered target must be suppressed and must not emit a zero packet.
        const auto noMove=sender.send(208.0,208.0,416,416);
        assert(noMove==UdpSendResult::NoMovement);
        assert(sender.lastDx()==0 && sender.lastDy()==0);
        assert(!hasPacket(receiver,80));

        // With maxMove=0, a 92 px error and Kp=0.5 produces 46 px,
        // exceeding the previous arbitrary +/-30 receiver restriction.
        const auto moved=sender.send(300.0,208.0,416,416);
        assert(moved==UdpSendResult::Sent);
        assert(sender.lastDx()==46 && sender.lastDy()==0);
        assert(hasPacket(receiver,200));
        char buffer[256]{};
        const int n=recv(receiver,buffer,sizeof(buffer)-1,0);
        assert(n>0);
        buffer[n]='\0';
        assert(std::strstr(buffer,"CSCTRL2|1|46|0|")!=nullptr);

        // An explicit user max-step remains available when non-zero.
        settings.maxMove=5.0;
        UdpPidSender limited("127.0.0.1",ntohs(local.sin_port),settings);
        assert(limited.send(300.0,208.0,416,416)==UdpSendResult::Sent);
        assert(limited.lastDx()==5);
        assert(hasPacket(receiver,200));
        char limitedPacket[256]{};
        const int m=recv(receiver,limitedPacket,sizeof(limitedPacket)-1,0);
        assert(m>0);
    }

    closesocket(receiver);
    WSACleanup();
    std::cout<<"PID/UDP tests passed: zero packets suppressed, nonzero packet delivered, optional max-step works.\n";
    return 0;
}
