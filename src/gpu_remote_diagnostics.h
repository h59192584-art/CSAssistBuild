#pragma once
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct GpuInputDiagnostics {
    bool valid=false;
    int width=0,height=0;
    double readbackMs=-1.0;
    double sourceRgbMean=-1.0;
    double gpuMean=-1.0,cpuMean=-1.0;
    double gpuMin=-1.0,gpuMax=-1.0,cpuMin=-1.0,cpuMax=-1.0;
    double gpuStdDev=-1.0,cpuStdDev=-1.0;
    double maxAbsDiff=-1.0,meanAbsDiff=-1.0,rmsDiff=-1.0;
    uint64_t sourceHash=0,gpuTensorHash=0,cpuTensorHash=0;
    uint64_t comparedValues=0,gpuNonFinite=0,cpuNonFinite=0;
    std::string error;
};

struct GpuOutputDiagnostics {
    bool valid=false;
    uint64_t comparedValues=0,remoteHash=0,hostHash=0,nonFinitePairs=0;
    double maxAbsDiff=-1.0,meanAbsDiff=-1.0,rmsDiff=-1.0;
    float remoteTopScore=0.0f,hostTopScore=0.0f;
    int remoteDetections=-1,hostDetections=-1;
    double hostInferenceMs=-1.0;
    std::string error;
};

inline uint64_t gpuDiagnosticHashBytes(const uint8_t* data,size_t size) noexcept {
    uint64_t hash=1469598103934665603ULL;
    if(!data)return hash;
    for(size_t i=0;i<size;++i){hash^=data[i];hash*=1099511628211ULL;}
    return hash;
}

inline uint64_t gpuDiagnosticHashFloats(const std::vector<float>& values) noexcept {
    uint64_t hash=1469598103934665603ULL;
    for(float value:values){
        const uint32_t bits=std::bit_cast<uint32_t>(value);
        for(unsigned shift=0;shift<32;shift+=8){hash^=static_cast<uint8_t>((bits>>shift)&0xffu);hash*=1099511628211ULL;}
    }
    return hash;
}

inline GpuOutputDiagnostics compareGpuRemoteAndHostOutputs(
    const std::vector<float>& remote,const std::vector<float>& host) noexcept {
    GpuOutputDiagnostics result;
    result.remoteHash=gpuDiagnosticHashFloats(remote);
    result.hostHash=gpuDiagnosticHashFloats(host);
    result.comparedValues=static_cast<uint64_t>((std::min)(remote.size(),host.size()));
    if(remote.empty()||remote.size()!=host.size())return result;
    double sum=0.0,sumSquares=0.0,maxDiff=0.0;
    uint64_t finitePairs=0;
    for(size_t i=0;i<remote.size();++i){
        if(!std::isfinite(remote[i])||!std::isfinite(host[i])){++result.nonFinitePairs;continue;}
        const double diff=std::abs(static_cast<double>(remote[i])-static_cast<double>(host[i]));
        maxDiff=(std::max)(maxDiff,diff);sum+=diff;sumSquares+=diff*diff;++finitePairs;
    }
    result.valid=true;
    if(finitePairs){
        result.maxAbsDiff=maxDiff;
        result.meanAbsDiff=sum/static_cast<double>(finitePairs);
        result.rmsDiff=std::sqrt(sumSquares/static_cast<double>(finitePairs));
    }else{
        result.maxAbsDiff=0.0;result.meanAbsDiff=0.0;result.rmsDiff=0.0;
    }
    return result;
}
