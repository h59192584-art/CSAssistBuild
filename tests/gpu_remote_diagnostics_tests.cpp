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
    if(!nan.valid||nan.nonFinitePairs!=1){std::cerr<<"non-finite output accounting failed\n";return 3;}

    auto remoteEqual=compareGpuRemoteTensorInput(remote,same,0.37);
    if(!remoteEqual.valid||!remoteEqual.matchesSource||remoteEqual.comparedValues!=4||remoteEqual.finitePairs!=4||
       remoteEqual.readbackMs<0.0||remoteEqual.maxAbsDiff!=0.0||
       remoteEqual.remoteHash!=remoteEqual.sourceHash){
        std::cerr<<"equal RemoteTensor input comparison failed\n";return 4;
    }
    const std::vector<float> changedInput{0.0f,1.0f,2.125f,3.0f};
    auto remoteDelta=compareGpuRemoteTensorInput(remote,changedInput,0.5);
    if(!remoteDelta.valid||remoteDelta.matchesSource||std::abs(remoteDelta.maxAbsDiff-0.125)>1e-9||
       std::abs(remoteDelta.meanAbsDiff-0.03125)>1e-9||
       remoteDelta.remoteHash==remoteDelta.sourceHash){
        std::cerr<<"different RemoteTensor input comparison failed\n";return 5;
    }
    const std::vector<float> shortInput{0.0f,1.0f};
    auto mismatch=compareGpuRemoteTensorInput(remote,shortInput,0.2);
    if(mismatch.valid||mismatch.error!="remote_tensor_size_mismatch"){
        std::cerr<<"RemoteTensor size mismatch was not rejected\n";return 6;
    }
    const std::vector<float> remoteNan{0.0f,std::numeric_limits<float>::quiet_NaN()};
    const std::vector<float> sourceNan{0.0f,1.0f};
    auto inputNan=compareGpuRemoteTensorInput(remoteNan,sourceNan,0.1);
    if(!inputNan.valid||inputNan.remoteNonFinite!=1||inputNan.nonFinitePairs!=1||
       inputNan.finitePairs!=1){
        std::cerr<<"RemoteTensor non-finite accounting failed\n";return 7;
    }
    const std::vector<float> zeroInput{0.0f,0.0f,0.0f,0.0f};
    auto staleRemote=compareGpuRemoteTensorInput(zeroInput,changedInput,0.2);
    if(!staleRemote.valid||staleRemote.matchesSource||staleRemote.remoteHash==staleRemote.sourceHash||
       staleRemote.maxAbsDiff<1.0){
        std::cerr<<"stale/zero remote input was not identified\\n";return 8;
    }
    std::cout<<"GPU remote diagnostic comparison tests passed\n";return 0;
}
