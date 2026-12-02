#include "../src/gpu_remote_diagnostics.h"
#include <cmath>
#include <iostream>
#include <limits>
int main(){
    const std::vector<float> remote{0.0f,1.0f,2.0f,3.0f};
    const std::vector<float> same{0.0f,1.0f,2.0f,3.0f};
    auto equal=compareGpuRemoteAndHostOutputs(remote,same);
    if(!equal.valid||!equal.matches||equal.comparedValues!=4||equal.maxAbsDiff!=0.0||
       equal.meanAbsDiff!=0.0||equal.remoteHash!=equal.hostHash){
        std::cerr<<"equal-output comparison failed\n";return 1;
    }
    const std::vector<float> different{0.0f,1.0f,2.25f,3.0f};
    auto delta=compareGpuRemoteAndHostOutputs(remote,different);
    if(!delta.valid||delta.matches||std::abs(delta.maxAbsDiff-0.25)>1e-9||
       std::abs(delta.meanAbsDiff-0.0625)>1e-9||delta.remoteHash==delta.hostHash||
       delta.error!="output_data_mismatch"){
        std::cerr<<"different-output mismatch was not detected\n";return 2;
    }
    const std::vector<float> nonfinite{0.0f,std::numeric_limits<float>::quiet_NaN()};
    auto nan=compareGpuRemoteAndHostOutputs(nonfinite,nonfinite);
    if(nan.valid||nan.matches||nan.nonFinitePairs!=1||nan.error!="output_non_finite_values"){
        std::cerr<<"non-finite output was not rejected\n";return 3;
    }

    auto remoteEqual=compareGpuRemoteTensorInput(remote,same,0.37);
    if(!remoteEqual.valid||!remoteEqual.matches||remoteEqual.comparedValues!=4||
       remoteEqual.finitePairs!=4||remoteEqual.readbackMs<0.0||
       remoteEqual.maxAbsDiff!=0.0||remoteEqual.remoteHash!=remoteEqual.sourceHash){
        std::cerr<<"equal RemoteTensor input comparison failed\n";return 4;
    }
    const std::vector<float> changedInput{0.0f,1.0f,2.125f,3.0f};
    auto remoteDelta=compareGpuRemoteTensorInput(remote,changedInput,0.5);
    if(!remoteDelta.valid||remoteDelta.matches||
       std::abs(remoteDelta.maxAbsDiff-0.125)>1e-9||
       std::abs(remoteDelta.meanAbsDiff-0.03125)>1e-9||
       remoteDelta.remoteHash==remoteDelta.sourceHash||
       remoteDelta.error!="remote_tensor_data_mismatch"){
        std::cerr<<"RemoteTensor data mismatch was not detected\n";return 5;
    }
    const std::vector<float> shortInput{0.0f,1.0f};
    auto mismatch=compareGpuRemoteTensorInput(remote,shortInput,0.2);
    if(mismatch.valid||mismatch.matches||mismatch.error!="remote_tensor_size_mismatch"){
        std::cerr<<"RemoteTensor size mismatch was not rejected\n";return 6;
    }
    const std::vector<float> remoteNan{0.0f,std::numeric_limits<float>::quiet_NaN()};
    const std::vector<float> sourceNan{0.0f,1.0f};
    auto inputNan=compareGpuRemoteTensorInput(remoteNan,sourceNan,0.1);
    if(inputNan.valid||inputNan.matches||inputNan.remoteNonFinite!=1||
       inputNan.nonFinitePairs!=1||inputNan.finitePairs!=1||
       inputNan.error!="remote_tensor_non_finite_values"){
        std::cerr<<"RemoteTensor non-finite input was not rejected\n";return 7;
    }
    const std::vector<float> zeros{0.0f,0.0f,0.0f,0.0f};
    auto zeroEqual=compareGpuRemoteTensorInput(zeros,zeros,0.01);
    if(!zeroEqual.valid||!zeroEqual.matches||zeroEqual.remoteMean!=0.0){
        std::cerr<<"legitimate all-zero tensor was incorrectly rejected\n";return 8;
    }
    const std::vector<float> near{0.0f,1.0f,2.0f,3.0f+1e-7f};
    auto withinTolerance=compareGpuRemoteTensorInput(near,same,0.01);
    if(!withinTolerance.valid||!withinTolerance.matches){
        std::cerr<<"within-tolerance RemoteTensor input was rejected\n";return 9;
    }
    std::cout<<"GPU remote diagnostic validation tests passed\n";return 0;
}
