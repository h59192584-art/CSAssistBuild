#include "capture_timing.h"
#include <cassert>
#include <cstdint>
int main() {
    assert(adaptiveWgcMinUpdateIntervalMs(0)==4);
    assert(adaptiveWgcMinUpdateIntervalMs(60)==7);
    assert(adaptiveWgcMinUpdateIntervalMs(120)==3);
    assert(adaptiveWgcMinUpdateIntervalMs(144)==2);
    assert(adaptiveWgcMinUpdateIntervalMs(165)==2);
    assert(adaptiveWgcMinUpdateIntervalMs(240)==1);
    assert(adaptiveWgcMinUpdateIntervalMs(360)==1);
    std::int64_t last=0;
    assert(!acceptDxgiPresentTimestamp(0,last));
    assert(acceptDxgiPresentTimestamp(100,last));
    assert(!acceptDxgiPresentTimestamp(100,last));
    assert(!acceptDxgiPresentTimestamp(99,last));
    assert(acceptDxgiPresentTimestamp(101,last));
    return 0;
}
