#pragma once
#include "winsock2.h"
#include <cstdlib>
inline int inet_pton(int,const char* s,in_addr* a){a->s_addr=0;return s&&*s?1:0;}