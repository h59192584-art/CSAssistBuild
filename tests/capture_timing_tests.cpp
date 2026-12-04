#include "../src/capture_timing.h"
#include <iostream>
#include <cstdint>
int main() {
    int failed=0;
    auto check=[&](bool ok){if(!ok)++failed;};
    check(adaptiveWgcMinUpdateIntervalMs(0)==4);
    check(adaptiveWgcMinUpdateIntervalMs(60)==7);
    check(adaptiveWgcMinUpdateIntervalMs(120)==3);
    check(adaptiveWgcMinUpdateIntervalMs(144)==2);
    check(adaptiveWgcMinUpdateIntervalMs(165)==2);
    check(adaptiveWgcMinUpdateIntervalMs(240)==1);
    check(adaptiveWgcMinUpdateIntervalMs(360)==1);
    std::int64_t last=0;
    check(!acceptDxgiPresentTimestamp(0,last));
    check(acceptDxgiPresentTimestamp(100,last));
    check(!acceptDxgiPresentTimestamp(100,last));
    check(!acceptDxgiPresentTimestamp(99,last));
    check(acceptDxgiPresentTimestamp(101,last));
    if(failed)std::cerr<<"Capture timing failures: "<<failed<<"\n";
    return failed?1:0;
}
