#pragma once
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <limits>
#include <cstdint>
#include <string>
#include <vector>

struct GpuRemoteTensorInputDiagnostics {
    bool valid=false,matches=false;
    uint64_t comparedValues=0,finitePairs=0,remoteHash=0,sourceHash=0;
    uint64_t nonFinitePairs=0,remoteNonFinite=0,sourceNonFinite=0;
    double readbackMs=-1.0;
    double remoteMean=-1.0,remoteMin=-1.0,remoteMax=-1.0,remoteStdDev=-1.0;
    double maxAbsDiff=-1.0,meanAbsDiff=-1.0,rmsDiff=-1.0;
    std::string error;
};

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
    GpuRemoteTensorInputDiagnostics remoteTensor;
    std::string error;
};

struct GpuOutputDiagnostics {
    bool valid=false,matches=false,orderIndependentMatches=false;
    uint64_t comparedValues=0,remoteHash=0,hostHash=0,nonFinitePairs=0,positionalMismatchValues=0;
    double maxAbsDiff=-1.0,meanAbsDiff=-1.0,rmsDiff=-1.0;
    double orderIndependentMaxAbsDiff=-1.0,orderIndependentMeanAbsDiff=-1.0;
    float remoteTopScore=0.0f,hostTopScore=0.0f;
    int remoteDetections=-1,hostDetections=-1;
    bool activeDetectionSetMatches=false,activeDetectionSetInformative=false;
    double activeDetectionSetMaxAbsDiff=-1.0;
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

inline GpuRemoteTensorInputDiagnostics compareGpuRemoteTensorInput(
    const std::vector<float>& remote,const std::vector<float>& source,double readbackMs,
    double tolerance=1.0e-6) {
    GpuRemoteTensorInputDiagnostics result;
    result.readbackMs=readbackMs;
    result.remoteHash=gpuDiagnosticHashFloats(remote);
    result.sourceHash=gpuDiagnosticHashFloats(source);
    result.comparedValues=static_cast<uint64_t>((std::min)(remote.size(),source.size()));
    if(remote.empty()||remote.size()!=source.size()) {
        result.error=remote.empty()?"remote_tensor_empty":"remote_tensor_size_mismatch";
        return result;
    }
    double remoteSum=0.0,remoteSquares=0.0;
    double remoteMin=std::numeric_limits<double>::infinity();
    double remoteMax=-remoteMin;
    double diffSum=0.0,diffSquares=0.0,maxDiff=0.0;
    uint64_t remoteFinite=0;
    for(size_t i=0;i<remote.size();++i) {
        const float rv=remote[i],sv=source[i];
        if(std::isfinite(rv)) {
            remoteSum+=rv;remoteSquares+=static_cast<double>(rv)*rv;
            remoteMin=(std::min)(remoteMin,static_cast<double>(rv));
            remoteMax=(std::max)(remoteMax,static_cast<double>(rv));
            ++remoteFinite;
        } else ++result.remoteNonFinite;
        if(!std::isfinite(sv))++result.sourceNonFinite;
        if(std::isfinite(rv)&&std::isfinite(sv)) {
            const double diff=std::abs(static_cast<double>(rv)-static_cast<double>(sv));
            maxDiff=(std::max)(maxDiff,diff);
            diffSum+=diff;diffSquares+=diff*diff;++result.finitePairs;
        } else ++result.nonFinitePairs;
    }
    if(remoteFinite) {
        result.remoteMean=remoteSum/static_cast<double>(remoteFinite);
        result.remoteMin=remoteMin;result.remoteMax=remoteMax;
        result.remoteStdDev=std::sqrt((std::max)(0.0,
            remoteSquares/static_cast<double>(remoteFinite)-result.remoteMean*result.remoteMean));
    }
    if(result.finitePairs) {
        result.maxAbsDiff=maxDiff;
        result.meanAbsDiff=diffSum/static_cast<double>(result.finitePairs);
        result.rmsDiff=std::sqrt(diffSquares/static_cast<double>(result.finitePairs));
    }
    result.valid=result.finitePairs==remote.size()&&result.remoteNonFinite==0&&result.sourceNonFinite==0;
    result.matches=result.valid&&result.maxAbsDiff<=tolerance;
    if(!result.valid)result.error="remote_tensor_non_finite_values";
    else if(!result.matches)result.error="remote_tensor_data_mismatch";
    return result;
}

inline GpuOutputDiagnostics compareGpuRemoteAndHostOutputs(
    const std::vector<float>& remote,const std::vector<float>& host,
    double tolerance=1.0e-3) {
    GpuOutputDiagnostics result;
    result.remoteHash=gpuDiagnosticHashFloats(remote);
    result.hostHash=gpuDiagnosticHashFloats(host);
    result.comparedValues=static_cast<uint64_t>((std::min)(remote.size(),host.size()));
    if(remote.empty()||remote.size()!=host.size()) {
        result.error=remote.empty()?"remote_output_empty":"output_size_mismatch";
        return result;
    }
    double sum=0.0,sumSquares=0.0,maxDiff=0.0;
    uint64_t finitePairs=0;
    for(size_t i=0;i<remote.size();++i){
        if(!std::isfinite(remote[i])||!std::isfinite(host[i])){++result.nonFinitePairs;continue;}
        const double diff=std::abs(static_cast<double>(remote[i])-static_cast<double>(host[i]));
        maxDiff=(std::max)(maxDiff,diff);sum+=diff;sumSquares+=diff*diff;++finitePairs;
        if(diff>tolerance)++result.positionalMismatchValues;
    }
    result.valid=finitePairs==remote.size()&&result.nonFinitePairs==0;
    if(finitePairs){
        result.maxAbsDiff=maxDiff;
        result.meanAbsDiff=sum/static_cast<double>(finitePairs);
        result.rmsDiff=std::sqrt(sumSquares/static_cast<double>(finitePairs));
    }
    result.matches=result.valid&&result.maxAbsDiff<=tolerance;
    if(remote.size()%6!=0) {
        result.orderIndependentMatches=result.matches;
        result.orderIndependentMaxAbsDiff=result.maxAbsDiff;
        result.orderIndependentMeanAbsDiff=result.meanAbsDiff;
        if(!result.valid)result.error="output_non_finite_values";
        else if(!result.matches)result.error="output_data_mismatch";
        return result;
    }
    std::vector<size_t> remoteActive,hostActive;
    for(size_t row=0;row<remote.size()/6;++row) {
        const float rs=remote[row*6+4],hs=host[row*6+4];
        result.remoteTopScore=(std::max)(result.remoteTopScore,rs);
        result.hostTopScore=(std::max)(result.hostTopScore,hs);
        if(rs>=0.25f)remoteActive.push_back(row);
        if(hs>=0.25f)hostActive.push_back(row);
    }
    result.remoteDetections=static_cast<int>(remoteActive.size());
    result.hostDetections=static_cast<int>(hostActive.size());
    result.activeDetectionSetInformative=!remoteActive.empty()||!hostActive.empty();
    const auto activeLess=[](const std::vector<float>& values,size_t lhs,size_t rhs) {
        const size_t a=lhs*6,b=rhs*6;
        if(values[a+5]!=values[b+5])return values[a+5]<values[b+5];
        if(values[a+4]!=values[b+4])return values[a+4]>values[b+4];
        for(size_t k=0;k<4;++k)if(values[a+k]!=values[b+k])return values[a+k]<values[b+k];
        return lhs<rhs;
    };
    std::sort(remoteActive.begin(),remoteActive.end(),[&](size_t a,size_t b){return activeLess(remote,a,b);});
    std::sort(hostActive.begin(),hostActive.end(),[&](size_t a,size_t b){return activeLess(host,a,b);});
    double activeMax=0.0;
    if(remoteActive.size()==hostActive.size()) {
        for(size_t row=0;row<remoteActive.size();++row)for(size_t col=0;col<6;++col)
            activeMax=(std::max)(activeMax,std::abs(static_cast<double>(remote[remoteActive[row]*6+col])-
                                                    static_cast<double>(host[hostActive[row]*6+col])));
        result.activeDetectionSetMaxAbsDiff=activeMax;
        result.activeDetectionSetMatches=activeMax<=tolerance;
    }

    // Keep strict positional comparison, but also test a canonical detection-row
    // ordering. YOLO26 rows are detections rather than stable row identities.
    const size_t rows=remote.size()/6;
    std::vector<size_t> remoteOrder(rows),hostOrder(rows);
    for(size_t i=0;i<rows;++i)remoteOrder[i]=hostOrder[i]=i;
    const auto rowLess=[](const std::vector<float>& values,size_t lhs,size_t rhs) {
        const size_t a=lhs*6,b=rhs*6;
        if(values[a+5]!=values[b+5])return values[a+5]<values[b+5];
        if(values[a+4]!=values[b+4])return values[a+4]>values[b+4];
        for(size_t k=0;k<4;++k)if(values[a+k]!=values[b+k])return values[a+k]<values[b+k];
        return lhs<rhs;
    };
    std::sort(remoteOrder.begin(),remoteOrder.end(),[&](size_t a,size_t b){return rowLess(remote,a,b);});
    std::sort(hostOrder.begin(),hostOrder.end(),[&](size_t a,size_t b){return rowLess(host,a,b);});
    double unorderedSum=0.0,unorderedMax=0.0;
    uint64_t unorderedCount=0;
    for(size_t row=0;row<rows;++row)for(size_t col=0;col<6;++col) {
        const double diff=std::abs(static_cast<double>(remote[remoteOrder[row]*6+col])-
                                   static_cast<double>(host[hostOrder[row]*6+col]));
        unorderedMax=(std::max)(unorderedMax,diff);unorderedSum+=diff;++unorderedCount;
    }
    if(unorderedCount) {
        result.orderIndependentMaxAbsDiff=unorderedMax;
        result.orderIndependentMeanAbsDiff=unorderedSum/static_cast<double>(unorderedCount);
    }
    result.orderIndependentMatches=result.valid&&result.orderIndependentMaxAbsDiff<=tolerance;
    if(!result.valid)result.error="output_non_finite_values";
    else if(result.matches)result.error.clear();
    else if(result.orderIndependentMatches)result.error="output_row_order_mismatch_only";
    else result.error="output_data_mismatch";
    return result;
}
