#include "../src/gpu_remote_diagnostics.h"
#include <cmath>
#include <iostream>
#include <limits>
int main(){
    const std::vector<float> remote{0.0f,1.0f,2.0f,3.0f};
    const std::vector<float> same{0.0f,1.0f,2.0f,3.0f};
    auto equal=compareGpuRemoteAndHostOutputs(remote,same);
    if(!equal.valid||equal.comparedValues!=4||equal.maxAbsDiff!=0.0||
       equal.meanAbsDiff!=0.0||equal.remoteHash!=equal.hostHash){
        std::cerr<<"equal-output comparison failed\n";return 1;
    }
    const std::vector<float> different{0.0f,1.0f,2.25f,3.0f};
    auto delta=compareGpuRemoteAndHostOutputs(remote,different);
    if(!delta.valid||std::abs(delta.maxAbsDiff-0.25)>1e-9||
       std::abs(delta.meanAbsDiff-0.0625)>1e-9||delta.remoteHash==delta.hostHash){
        std::cerr<<"different-output comparison failed\n";return 2;
    }
    const std::vector<float> nonfinite{0.0f,std::numeric_limits<float>::quiet_NaN()};
    auto nan=compareGpuRemoteAndHostOutputs(nonfinite,nonfinite);
    if(!nan.valid||nan.nonFinitePairs!=1){std::cerr<<"non-finite accounting failed\n";return 3;}
    std::cout<<"GPU remote diagnostic comparison tests passed\n";return 0;
}
