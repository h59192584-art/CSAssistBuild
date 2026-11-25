#pragma once
#include <cstdint>
#include <cstring>
using SOCKET=int;
using u_short=unsigned short;
using u_long=unsigned long;
struct WSADATA { int unused; };
struct in_addr { unsigned long s_addr; };
struct sockaddr { unsigned short sa_family; char sa_data[14]; };
struct sockaddr_in { short sin_family; u_short sin_port; in_addr sin_addr; char sin_zero[8]; };
#define INVALID_SOCKET (-1)
#define SOCKET_ERROR (-1)
#define AF_INET 2
#define SOCK_DGRAM 2
#define IPPROTO_UDP 17
#define MAKEWORD(a,b) ((unsigned short)(((a)&0xff)|(((b)&0xff)<<8)))
inline int WSAStartup(unsigned short,WSADATA*){return 0;}
inline int WSACleanup(){return 0;}
inline SOCKET socket(int,int,int){return 1;}
inline int closesocket(SOCKET){return 0;}
inline u_short htons(u_short x){return (u_short)((x<<8)|(x>>8));}
inline int sendto(SOCKET,const char*,int n,int,const sockaddr*,int){return n;}