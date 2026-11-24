#pragma once
// V1.16: conservative, explicit-accessibility-only UDP PID sender.
// This header expects <winsock2.h> and <ws2tcpip.h> before <windows.h>.
// Network packet: CSCTRL1|token|sequence|dx|dy|sender_unix_ms
// No firing, keyboard injection, process memory inspection or anti-cheat interaction.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>

struct PidSettings {
    double kpX=0.12,kiX=0.0,kdX=0.0;
    double kpY=0.12,kiY=0.0,kdY=0.0;
    double deadzone=1.5;
    double maxMove=12.0;
    double smooth=0.65; // output low-pass: 1=unfiltered
    double headY=0.50;  // proportional distance from bbox top
    double bodyY=0.30;
    double minConfidence=0.35;
};
class BoundedPidAxis {
    double integral_=0,previousError_=0,previousOutput_=0;
    bool hasPrevious_=false;
public:
    void reset(){integral_=0;previousError_=0;previousOutput_=0;hasPrevious_=false;}
    double update(double error,double dt,double kp,double ki,double kd,
                  const PidSettings& s){
        if(!std::isfinite(error)) {reset();return 0;}
        dt=std::clamp(dt,0.001,0.05);
        if(std::abs(error)<=s.deadzone){reset();return 0;}
        const double derivative=hasPrevious_?(error-previousError_)/dt:0.0;
        integral_=std::clamp(integral_+error*dt,-500.0,500.0);
        const double raw=kp*error+ki*integral_+kd*derivative;
        const double bounded=std::clamp(raw,-s.maxMove,s.maxMove);
        const double smooth=std::clamp(s.smooth,0.0,1.0);
        const double out=smooth*bounded+(1.0-smooth)*previousOutput_;
        previousError_=error;
        previousOutput_=out;
        hasPrevious_=true;
        return out;
    }
};

class UdpPidSender {
    WSADATA wsa_{};
    SOCKET socket_=INVALID_SOCKET;
    sockaddr_in peer_{};
    uint64_t sequence_=0;
    bool active_=false;
    std::string token_;
    BoundedPidAxis pidX_,pidY_;
    PidSettings settings_;
    std::chrono::steady_clock::time_point lastUpdate_{};
    int lastDx_=0,lastDy_=0;
public:
    UdpPidSender(const std::string& ip,int port,const std::string& token,PidSettings settings)
      : token_(token),settings_(settings) {
        if(token_.size()<8||token_.size()>64||
            token_.find('|')!=std::string::npos||
            token_.find('\n')!=std::string::npos)
            throw std::runtime_error("UDP token must be 8..64 characters and cannot contain | or newline");
        if(port<=0||port>65535)throw std::runtime_error("Invalid UDP port");
        if(WSAStartup(MAKEWORD(2,2),&wsa_)!=0)
            throw std::runtime_error("Winsock startup failed");
        socket_=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
        if(socket_==INVALID_SOCKET){WSACleanup();throw std::runtime_error("UDP socket failed");}
        peer_.sin_family=AF_INET;
        peer_.sin_port=htons(static_cast<u_short>(port));
        if(inet_pton(AF_INET,ip.c_str(),&peer_.sin_addr)!=1){
            closesocket(socket_);socket_=INVALID_SOCKET;WSACleanup();
            throw std::runtime_error("Invalid receiver IPv4 address");
        }
        active_=true;
    }
    ~UdpPidSender(){
        if(socket_!=INVALID_SOCKET)closesocket(socket_);
        if(active_)WSACleanup();
    }
    UdpPidSender(const UdpPidSender&)=delete;
    UdpPidSender& operator=(const UdpPidSender&)=delete;
    void reset(){pidX_.reset();pidY_.reset();lastUpdate_={};lastDx_=0;lastDy_=0;}
    bool send(double targetX,double targetY,int width,int height){
        using clock=std::chrono::steady_clock;
        const auto now=clock::now();
        const double dt=lastUpdate_.time_since_epoch().count()?
            std::chrono::duration<double>(now-lastUpdate_).count():0.01;
        lastUpdate_=now;
        const double ex=targetX-static_cast<double>(width)*0.5;
        const double ey=targetY-static_cast<double>(height)*0.5;
        const int dx=static_cast<int>(std::lround(pidX_.update(
            ex,dt,settings_.kpX,settings_.kiX,settings_.kdX,settings_)));
        const int dy=static_cast<int>(std::lround(pidY_.update(
            ey,dt,settings_.kpY,settings_.kiY,settings_.kdY,settings_)));
        lastDx_=dx;
        lastDy_=dy;
        // Send zero-delta packets too. Receiver records [ZERO / DIAG] and skips km.move.
        const auto unixMs=std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        char packet[256]{};
        const int n=std::snprintf(packet,sizeof(packet),"CSCTRL1|%s|%llu|%d|%d|%lld",
            token_.c_str(),static_cast<unsigned long long>(++sequence_),
            dx,dy,static_cast<long long>(unixMs));
        if(n<=0||n>=static_cast<int>(sizeof(packet)))return false;
        return sendto(socket_,packet,n,0,
                      reinterpret_cast<const sockaddr*>(&peer_),sizeof(peer_))==n;
    }
    int lastDx()const{return lastDx_;}
    int lastDy()const{return lastDy_;}
    const PidSettings& settings()const{return settings_;}
};