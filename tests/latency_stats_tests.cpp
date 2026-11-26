#include <cmath>
#include <cstdlib>
#include <iostream>
#include "../src/latency_stats.h"

static void check(bool ok,const char* message) {
    if(!ok) {
        std::cerr<<"FAILED: "<<message<<"\n";
        std::exit(10);
    }
}

int main() {
    RollingLatencyStats stats;
    stats.record(1.0,0.2,5.0,4.0);
    stats.record(2.0,0.3,6.0,5.0);
    stats.record(3.0,0.4,7.0,6.0);
    stats.record(4.0,0.5,8.0,7.0);
    stats.record(5.0,0.6,9.0,8.0);
    const auto snapshot=stats.snapshotAndClear();
    check(snapshot.samples==5,"sample count");
    check(std::abs(snapshot.queueWait.p50-3.0)<1e-9,"queue p50");
    check(std::abs(snapshot.queueWait.p95-4.0)<1e-9,"queue p95");
    check(std::abs(snapshot.queueWait.maximum-5.0)<1e-9,"queue max");
    check(std::abs(snapshot.writeCall.p50-0.4)<1e-9,"write p50");
    check(std::abs(snapshot.captureToWriteOldest.p95-8.0)<1e-9,"oldest frame p95");
    check(std::abs(snapshot.captureToWriteNewest.maximum-8.0)<1e-9,"newest frame max");
    check(stats.snapshotAndClear().samples==0,"snapshot clears the reporting window");
    std::cout<<"Latency telemetry regression tests passed.\n";
    return 0;
}
