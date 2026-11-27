#include "../src/capture_timing.h"
#include <cmath>
#include <iostream>
int main(){CaptureTimingMetrics m;m.record(1,2,3);m.record(3,4,5);auto s=m.snapshot();if(s.samples!=2||std::abs(s.queryAvgMs-2)>1e-9||std::abs(s.queryMaxMs-3)>1e-9||std::abs(s.mapCopyAvgMs-3)>1e-9||std::abs(s.waitAvgMs-4)>1e-9)return 1;m.recordWait(7);s=m.snapshot();if(s.samples!=3||std::abs(s.waitAvgMs-5)>1e-9)return 2;for(int i=0;i<600;++i)m.record(1,1,1);if(m.snapshot().samples!=512)return 3;std::cout<<"capture timing metrics tests passed\n";return 0;}