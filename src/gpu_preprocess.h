#pragma once
// D3D11 GPU-only BGRA crop -> RGB NCHW float. A per-request shared input
// buffer is never reused before OpenVINO completes its request.
#include <d3d11.h>
#include <d3d11_4.h>
#include <windows.h>
#include <d3dcompiler.h>
#include <winrt/base.h>
#include <chrono>
#include <thread>
#include <array>
#include <vector>
#include <cmath>
#include <mutex>
#include <stdexcept>
#include <cstring>
#include <string>
#include <cstdint>
#include <limits>
#include <utility>
#include "gpu_remote_diagnostics.h"

class GpuPreprocessor {
    using clock=std::chrono::steady_clock;
    ID3D11Device* dev_;
    ID3D11DeviceContext* ctx_;
    int size_;
    winrt::com_ptr<ID3D11ComputeShader> shader_;
    winrt::com_ptr<ID3D11Buffer> constants_;
    UINT cachedWidth_=0,cachedHeight_=0;
    bool cacheConstants_=true,profileGpu_=false;
    winrt::com_ptr<ID3D11DeviceContext4> fenceContext_;
    winrt::com_ptr<ID3D11Fence> fence_;
    UINT64 fenceValue_=0; // protected by immediateMutex
    struct EventHandle {
        HANDLE value=nullptr;
        ~EventHandle(){if(value)CloseHandle(value);}
        EventHandle()=default;
        EventHandle(const EventHandle&)=delete;
        EventHandle& operator=(const EventHandle&)=delete;
    };
    struct Slot {
        winrt::com_ptr<ID3D11Buffer> buffer;
        winrt::com_ptr<ID3D11Texture2D> packed;
        winrt::com_ptr<ID3D11UnorderedAccessView> uav;
        winrt::com_ptr<ID3D11Query> query;
        EventHandle ready;
        winrt::com_ptr<ID3D11Query> disjoint,tsBegin,tsEnd;
    };
    std::array<Slot,2> slots_;
    static constexpr char source_[]=R"HLSL(
Texture2D<float4> pixels : register(t0);
#ifdef DML_PACKED_TEXTURE
RWTexture2D<float> nchw : register(u0);
void writeValue(uint i,float v) { nchw[uint2(i%256,i/256)]=v; }
#else
RWBuffer<float> nchw : register(u0);
void writeValue(uint i,float v) { nchw[i]=v; }
#endif
cbuffer Dimensions : register(b0) { uint width; uint height; uint side; uint unused; };
[numthreads(8,8,1)] void main(uint3 p : SV_DispatchThreadID) {
  if (p.x>=side || p.y>=side) return;
  uint2 src=uint2(p.x*width/side,p.y*height/side);
  // B8G8R8A8_UNORM SRV presents logical RGBA, not raw byte order.
  float4 c=pixels.Load(int3(src,0));
  uint i=p.y*side+p.x, n=side*side;
  writeValue(i,c.r); writeValue(n+i,c.g); writeValue(2*n+i,c.b);
}
)HLSL";
public:
    GpuPreprocessor(ID3D11Device* d,ID3D11DeviceContext* c,int side,int requests,const std::string& syncMode="auto",bool cacheConstants=true,bool profileGpu=false,bool packedDml=false):dev_(d),ctx_(c),size_(side),cacheConstants_(cacheConstants),profileGpu_(profileGpu) {
        if(!d||!c||requests<1||requests>2)throw std::runtime_error("Invalid GPU preprocessor device or request count");
        winrt::com_ptr<ID3DBlob> code,errors;
        const D3D_SHADER_MACRO packedDefines[]={{"DML_PACKED_TEXTURE","1"},{nullptr,nullptr}};
        if(packedDml&&(side<=0||(static_cast<UINT64>(side)*side*3)%256!=0))throw std::runtime_error("Unsupported packed tensor layout");
        HRESULT hr=D3DCompile(source_,sizeof(source_)-1,nullptr,packedDml?packedDefines:nullptr,nullptr,"main","cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,code.put(),errors.put());
        if(FAILED(hr))throw std::runtime_error(errors?std::string(static_cast<const char*>(errors->GetBufferPointer()),errors->GetBufferSize()):"D3DCompile failed");
        winrt::check_hresult(dev_->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,shader_.put()));
        D3D11_BUFFER_DESC cd{};cd.ByteWidth=16;cd.Usage=D3D11_USAGE_DEFAULT;cd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        winrt::check_hresult(dev_->CreateBuffer(&cd,nullptr,constants_.put()));
        for(int i=0;i<requests;++i){
            auto& s=slots_[i];
            if(packedDml) {
                D3D11_TEXTURE2D_DESC td{};
                td.Width=256;td.Height=static_cast<UINT>(size_*size_*3/256);
                td.MipLevels=1;td.ArraySize=1;td.Format=DXGI_FORMAT_R32_FLOAT;
                td.SampleDesc.Count=1;td.Usage=D3D11_USAGE_DEFAULT;
                td.BindFlags=D3D11_BIND_UNORDERED_ACCESS|D3D11_BIND_SHADER_RESOURCE;
                td.MiscFlags=D3D11_RESOURCE_MISC_SHARED|D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
                winrt::check_hresult(dev_->CreateTexture2D(&td,nullptr,s.packed.put()));
                D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};ud.Format=td.Format;ud.ViewDimension=D3D11_UAV_DIMENSION_TEXTURE2D;
                winrt::check_hresult(dev_->CreateUnorderedAccessView(s.packed.get(),&ud,s.uav.put()));
            } else {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth=static_cast<UINT>(size_*size_*3*sizeof(float));bd.Usage=D3D11_USAGE_DEFAULT;
            bd.BindFlags=D3D11_BIND_UNORDERED_ACCESS;
            winrt::check_hresult(dev_->CreateBuffer(&bd,nullptr,s.buffer.put()));
            D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};ud.Format=DXGI_FORMAT_R32_FLOAT;ud.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;ud.Buffer.NumElements=static_cast<UINT>(size_*size_*3);
            winrt::check_hresult(dev_->CreateUnorderedAccessView(s.buffer.get(),&ud,s.uav.put()));
            }
            D3D11_QUERY_DESC q{};q.Query=D3D11_QUERY_EVENT;winrt::check_hresult(dev_->CreateQuery(&q,s.query.put()));
            if(profileGpu_){q.Query=D3D11_QUERY_TIMESTAMP_DISJOINT;winrt::check_hresult(dev_->CreateQuery(&q,s.disjoint.put()));q.Query=D3D11_QUERY_TIMESTAMP;winrt::check_hresult(dev_->CreateQuery(&q,s.tsBegin.put()));winrt::check_hresult(dev_->CreateQuery(&q,s.tsEnd.put()));}
        }
        if(syncMode!="auto"&&syncMode!="query"&&syncMode!="fence")throw std::invalid_argument("Unknown GPU sync mode");
        if(syncMode!="query") {
            winrt::com_ptr<ID3D11Device5> device5;
            bool ok=SUCCEEDED(dev_->QueryInterface(__uuidof(ID3D11Device5),device5.put_void()))&&
                SUCCEEDED(ctx_->QueryInterface(__uuidof(ID3D11DeviceContext4),fenceContext_.put_void()))&&
                SUCCEEDED(device5->CreateFence(0,D3D11_FENCE_FLAG_NONE,__uuidof(ID3D11Fence),fence_.put_void()));
            if(ok)for(int i=0;i<requests;++i){slots_[i].ready.value=CreateEventW(nullptr,FALSE,FALSE,nullptr);if(!slots_[i].ready.value)ok=false;}
            if(!ok){fence_=nullptr;fenceContext_=nullptr;if(syncMode=="fence")throw std::runtime_error("D3D11 fence unavailable; select query or auto");}
        }
    }
    const char* syncMode() const noexcept {return fence_?"FENCE_EVENT":"QUERY_POLL";}
    ID3D11Buffer* buffer(int i) const {return slots_.at(i).buffer.get();}
    ID3D11Texture2D* packedTexture(int i) const {return slots_.at(i).packed.get();}
    // Startup diagnostic only, never used for live inference.
    void verifyPacked(int id,const std::vector<uint8_t>& bgra,UINT w,UINT h,std::mutex& mu) {
        auto* tex=packedTexture(id);
        if(!tex||bgra.size()!=static_cast<size_t>(w)*h*4)throw std::runtime_error("Invalid packed startup pattern");
        D3D11_TEXTURE2D_DESC td{};tex->GetDesc(&td);
        td.Usage=D3D11_USAGE_STAGING;td.BindFlags=0;td.MiscFlags=0;td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        winrt::com_ptr<ID3D11Texture2D> staging;
        winrt::check_hresult(dev_->CreateTexture2D(&td,nullptr,staging.put()));
        std::vector<float> values(static_cast<size_t>(size_)*size_*3);
        {
            std::lock_guard<std::mutex> lock(mu);ctx_->CopyResource(staging.get(),tex);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            winrt::check_hresult(ctx_->Map(staging.get(),0,D3D11_MAP_READ,0,&mapped));
            for(UINT y=0;y<td.Height;++y)std::memcpy(values.data()+static_cast<size_t>(y)*td.Width,
                static_cast<const uint8_t*>(mapped.pData)+static_cast<size_t>(y)*mapped.RowPitch,td.Width*sizeof(float));
            ctx_->Unmap(staging.get(),0);
        }
        const size_t n=static_cast<size_t>(size_)*size_;
        for(int y=0;y<size_;++y)for(int x=0;x<size_;++x){
            const size_t p=(static_cast<size_t>(y)*h/size_*w+static_cast<size_t>(x)*w/size_)*4;
            const size_t i=static_cast<size_t>(y)*size_+x;
            for(int c=0;c<3;++c){
                const float v=values[static_cast<size_t>(c)*n+i],expected=bgra[p+2-c]/255.0f;
                if(!std::isfinite(v)||std::abs(v-expected)>0.00001f)
                    throw std::runtime_error("D3D11 packed tensor startup verification failed");
            }
        }
    }
    // GPU crop texture, owned by the caller until commands complete.
    winrt::com_ptr<ID3D11Texture2D> makeTexture(UINT w,UINT h,bool shared=false) {
        D3D11_TEXTURE2D_DESC td{};td.Width=w;td.Height=h;td.MipLevels=1;td.ArraySize=1;
        td.Format=DXGI_FORMAT_B8G8R8A8_UNORM;td.SampleDesc.Count=1;td.Usage=D3D11_USAGE_DEFAULT;td.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        if(shared)td.MiscFlags=D3D11_RESOURCE_MISC_SHARED|D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
        winrt::com_ptr<ID3D11Texture2D> t;winrt::check_hresult(dev_->CreateTexture2D(&td,nullptr,t.put()));return t;
    }
    winrt::com_ptr<ID3D11ShaderResourceView> makeView(ID3D11Texture2D* texture) {
        winrt::com_ptr<ID3D11ShaderResourceView> view;
        winrt::check_hresult(dev_->CreateShaderResourceView(texture,nullptr,view.put()));return view;
    }
    // Returns host-observed wait duration after submission, not GPU execution time.
    double run(ID3D11Texture2D* texture,UINT w,UINT h,int id,std::mutex& immediateMutex,ID3D11ShaderResourceView* cachedView=nullptr,double* mutexWaitMs=nullptr,double* submitMs=nullptr,double* shaderMs=nullptr) {
        auto& s=slots_.at(id);UINT64 signalValue=0;
        if(shaderMs)*shaderMs=-1;
        const auto lockStart=clock::now();
        clock::time_point submitStart{};
        {
            std::lock_guard<std::mutex> lk(immediateMutex);
            submitStart=clock::now();
            if(mutexWaitMs)*mutexWaitMs=std::chrono::duration<double,std::milli>(submitStart-lockStart).count();
            winrt::com_ptr<ID3D11ShaderResourceView> temporary;
            if(!cachedView){temporary=makeView(texture);cachedView=temporary.get();}
            const UINT dims[4]={w,h,static_cast<UINT>(size_),0};
            if(!cacheConstants_||cachedWidth_!=w||cachedHeight_!=h){ctx_->UpdateSubresource(constants_.get(),0,nullptr,dims,0,0);cachedWidth_=w;cachedHeight_=h;}
            ID3D11Buffer* cb=constants_.get();ID3D11ShaderResourceView* srv=cachedView;ID3D11UnorderedAccessView* uav=s.uav.get();
            ctx_->CSSetShader(shader_.get(),nullptr,0);ctx_->CSSetConstantBuffers(0,1,&cb);ctx_->CSSetShaderResources(0,1,&srv);ctx_->CSSetUnorderedAccessViews(0,1,&uav,nullptr);
            if(profileGpu_){ctx_->Begin(s.disjoint.get());ctx_->End(s.tsBegin.get());}
            ctx_->Dispatch((size_+7)/8,(size_+7)/8,1);
            if(profileGpu_){ctx_->End(s.tsEnd.get());ctx_->End(s.disjoint.get());}
            srv=nullptr;uav=nullptr;cb=nullptr;ctx_->CSSetShaderResources(0,1,&srv);ctx_->CSSetUnorderedAccessViews(0,1,&uav,nullptr);ctx_->CSSetConstantBuffers(0,1,&cb);ctx_->CSSetShader(nullptr,nullptr,0);
            if(fence_){signalValue=++fenceValue_;winrt::check_hresult(fenceContext_->Signal(fence_.get(),signalValue));}
            else ctx_->End(s.query.get());
            // Keep explicit submission: remote OpenCL import must see completed writes.
            ctx_->Flush();
            if(submitMs)*submitMs=std::chrono::duration<double,std::milli>(clock::now()-submitStart).count();
        }
        // Explicit GPU completion before handing the shared buffer to OpenCL.
        // No CPU pixel map or upload on the inference path.
        const auto waitStart=clock::now();
        const auto elapsed=[&]{
            const double wait=std::chrono::duration<double,std::milli>(clock::now()-waitStart).count();
            if(profileGpu_&&shaderMs){
                std::lock_guard<std::mutex> lk(immediateMutex);
                D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};UINT64 b=0,e=0;
                if(ctx_->GetData(s.disjoint.get(),&d,sizeof(d),D3D11_ASYNC_GETDATA_DONOTFLUSH)==S_OK&&!d.Disjoint&&d.Frequency&&
                   ctx_->GetData(s.tsBegin.get(),&b,sizeof(b),D3D11_ASYNC_GETDATA_DONOTFLUSH)==S_OK&&
                   ctx_->GetData(s.tsEnd.get(),&e,sizeof(e),D3D11_ASYNC_GETDATA_DONOTFLUSH)==S_OK&&e>=b)
                    *shaderMs=1000.0*static_cast<double>(e-b)/static_cast<double>(d.Frequency);
            }
            return wait;
        };
        if(fence_) {
            auto completed=fence_->GetCompletedValue();
            if(completed==UINT64_MAX)throw std::runtime_error("D3D11 fence device removed");
            if(completed<signalValue){
                winrt::check_hresult(fence_->SetEventOnCompletion(signalValue,s.ready.value));
                if(WaitForSingleObject(s.ready.value,2000)!=WAIT_OBJECT_0)throw std::runtime_error("GPU preprocess fence event timeout/failure");
                completed=fence_->GetCompletedValue();
                if(completed==UINT64_MAX||completed<signalValue)throw std::runtime_error("GPU fence completion invalid");
            }
            return elapsed();
        }
        const auto deadline=waitStart+std::chrono::seconds(2);
        for(;;){BOOL done=FALSE;HRESULT hr;{std::lock_guard<std::mutex> lk(immediateMutex);hr=ctx_->GetData(s.query.get(),&done,sizeof(done),D3D11_ASYNC_GETDATA_DONOTFLUSH);}
            winrt::check_hresult(hr);if(hr==S_OK&&done)return elapsed();
            if(clock::now()>=deadline)throw std::runtime_error("GPU preprocess fence timeout");
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
    }
    // Wait for prior D3D11 producer commands before a separate D3D12 queue
    // consumes the shared texture. This is synchronization only, not pixel readback.
    double waitForTexture(std::mutex& immediateMutex,int id) {
        auto& s=slots_.at(id);
        using clock=std::chrono::steady_clock;
        const auto started=clock::now();
        {
            std::lock_guard<std::mutex> lock(immediateMutex);
            ctx_->End(s.query.get());
            ctx_->Flush();
        }
        const auto deadline=started+std::chrono::seconds(2);
        for(;;) {
            BOOL done=FALSE;HRESULT hr;
            {
                std::lock_guard<std::mutex> lock(immediateMutex);
                hr=ctx_->GetData(s.query.get(),&done,sizeof(done),D3D11_ASYNC_GETDATA_DONOTFLUSH);
            }
            if(hr==S_OK&&done)
                return std::chrono::duration<double,std::milli>(clock::now()-started).count();
            if(hr!=S_FALSE)winrt::check_hresult(hr);
            if(clock::now()>=deadline)throw std::runtime_error("D3D11 shared-texture producer wait timed out");
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
    }

    // Diagnostic-only paired readback: snapshots the exact BGRA ROI and the
    // D3D11 NCHW buffer after the preprocessing fence. This path is sampled,
    // never used for normal inference, and intentionally pays a CPU readback cost.
    bool diagnose(ID3D11Texture2D* texture,UINT w,UINT h,int id,
        std::mutex& immediateMutex,std::vector<uint8_t>& bgraOut,
        GpuInputDiagnostics& diagnostics,std::vector<float>* gpuTensorOut=nullptr) {
        using clock=std::chrono::steady_clock;
        diagnostics=GpuInputDiagnostics{};
        if(!texture||!w||!h)throw std::runtime_error("GPU diagnostic received an empty ROI texture");
        D3D11_TEXTURE2D_DESC sourceDesc{};texture->GetDesc(&sourceDesc);
        if(sourceDesc.Format!=DXGI_FORMAT_B8G8R8A8_UNORM||sourceDesc.Width!=w||sourceDesc.Height!=h)
            throw std::runtime_error("GPU diagnostic expected the same BGRA8 ROI used by inference");
        const auto started=clock::now();
        D3D11_TEXTURE2D_DESC stagingTextureDesc=sourceDesc;
        stagingTextureDesc.Usage=D3D11_USAGE_STAGING;
        stagingTextureDesc.BindFlags=0;
        stagingTextureDesc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        stagingTextureDesc.MiscFlags=0;
        winrt::com_ptr<ID3D11Texture2D> stagingTexture;
        winrt::check_hresult(dev_->CreateTexture2D(&stagingTextureDesc,nullptr,stagingTexture.put()));

        D3D11_BUFFER_DESC stagingBufferDesc{};
        buffer(id)->GetDesc(&stagingBufferDesc);
        stagingBufferDesc.Usage=D3D11_USAGE_STAGING;
        stagingBufferDesc.BindFlags=0;
        stagingBufferDesc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        stagingBufferDesc.MiscFlags=0;
        stagingBufferDesc.StructureByteStride=0;
        winrt::com_ptr<ID3D11Buffer> stagingBuffer;
        winrt::check_hresult(dev_->CreateBuffer(&stagingBufferDesc,nullptr,stagingBuffer.put()));

        const size_t sourceBytes=static_cast<size_t>(w)*h*4;
        const size_t plane=static_cast<size_t>(size_)*size_;
        std::vector<float> gpuValues(plane*3);
        bgraOut.resize(sourceBytes);
        {
            std::lock_guard<std::mutex> lock(immediateMutex);
            ctx_->CopyResource(stagingTexture.get(),texture);
            ctx_->CopyResource(stagingBuffer.get(),buffer(id));
            ctx_->Flush();
            D3D11_MAPPED_SUBRESOURCE mapped{};
            winrt::check_hresult(ctx_->Map(stagingTexture.get(),0,D3D11_MAP_READ,0,&mapped));
            for(UINT y=0;y<h;++y)
                std::memcpy(bgraOut.data()+static_cast<size_t>(y)*w*4,
                    static_cast<const uint8_t*>(mapped.pData)+static_cast<size_t>(y)*mapped.RowPitch,
                    static_cast<size_t>(w)*4);
            ctx_->Unmap(stagingTexture.get(),0);
            winrt::check_hresult(ctx_->Map(stagingBuffer.get(),0,D3D11_MAP_READ,0,&mapped));
            std::memcpy(gpuValues.data(),mapped.pData,gpuValues.size()*sizeof(float));
            ctx_->Unmap(stagingBuffer.get(),0);
        }

        std::vector<float> cpuValues(plane*3);
        std::vector<int> xMap(static_cast<size_t>(size_)),yMap(static_cast<size_t>(size_));
        for(int x=0;x<size_;++x)xMap[static_cast<size_t>(x)]=std::min(static_cast<int>(w)-1,
            static_cast<int>(static_cast<int64_t>(x)*w/size_));
        for(int y=0;y<size_;++y)yMap[static_cast<size_t>(y)]=std::min(static_cast<int>(h)-1,
            static_cast<int>(static_cast<int64_t>(y)*h/size_));
        constexpr float scale=1.0f/255.0f;
        uint64_t sourceSum=0;
        for(size_t p=0;p<sourceBytes;p+=4)
            sourceSum+=static_cast<uint64_t>(bgraOut[p])+bgraOut[p+1]+bgraOut[p+2];
        for(int y=0;y<size_;++y){
            const size_t row=static_cast<size_t>(yMap[static_cast<size_t>(y)])*w*4;
            for(int x=0;x<size_;++x){
                const size_t dst=static_cast<size_t>(y)*size_+x;
                const size_t src=row+static_cast<size_t>(xMap[static_cast<size_t>(x)])*4;
                cpuValues[dst]=static_cast<float>(bgraOut[src+2])*scale;
                cpuValues[plane+dst]=static_cast<float>(bgraOut[src+1])*scale;
                cpuValues[2*plane+dst]=static_cast<float>(bgraOut[src])*scale;
            }
        }

        double gpuSum=0.0,cpuSum=0.0,gpuSquares=0.0,cpuSquares=0.0;
        double gpuMin=std::numeric_limits<double>::infinity(),gpuMax=-gpuMin;
        double cpuMin=std::numeric_limits<double>::infinity(),cpuMax=-cpuMin;
        double diffSum=0.0,diffSquares=0.0,maxDiff=0.0;
        uint64_t finitePairs=0;
        for(size_t i=0;i<gpuValues.size();++i){
            const float gv=gpuValues[i],cv=cpuValues[i];
            if(std::isfinite(gv)){
                gpuSum+=gv;gpuSquares+=static_cast<double>(gv)*gv;
                gpuMin=(std::min)(gpuMin,static_cast<double>(gv));
                gpuMax=(std::max)(gpuMax,static_cast<double>(gv));
            }else ++diagnostics.gpuNonFinite;
            if(std::isfinite(cv)){
                cpuSum+=cv;cpuSquares+=static_cast<double>(cv)*cv;
                cpuMin=(std::min)(cpuMin,static_cast<double>(cv));
                cpuMax=(std::max)(cpuMax,static_cast<double>(cv));
            }else ++diagnostics.cpuNonFinite;
            if(std::isfinite(gv)&&std::isfinite(cv)){
                const double diff=std::abs(static_cast<double>(gv)-cv);
                diffSum+=diff;diffSquares+=diff*diff;
                maxDiff=(std::max)(maxDiff,diff);++finitePairs;
            }
        }
        const double total=static_cast<double>(gpuValues.size());
        diagnostics.valid=true;diagnostics.width=static_cast<int>(w);diagnostics.height=static_cast<int>(h);
        diagnostics.sourceRgbMean=sourceBytes?static_cast<double>(sourceSum)/(static_cast<double>(w)*h*3.0):-1.0;
        diagnostics.gpuMean=gpuSum/total;diagnostics.cpuMean=cpuSum/total;
        diagnostics.gpuMin=std::isfinite(gpuMin)?gpuMin:-1.0;
        diagnostics.gpuMax=std::isfinite(gpuMax)?gpuMax:-1.0;
        diagnostics.cpuMin=std::isfinite(cpuMin)?cpuMin:-1.0;
        diagnostics.cpuMax=std::isfinite(cpuMax)?cpuMax:-1.0;
        diagnostics.gpuStdDev=std::sqrt((std::max)(0.0,gpuSquares/total-diagnostics.gpuMean*diagnostics.gpuMean));
        diagnostics.cpuStdDev=std::sqrt((std::max)(0.0,cpuSquares/total-diagnostics.cpuMean*diagnostics.cpuMean));
        diagnostics.comparedValues=finitePairs;
        if(finitePairs){
            diagnostics.maxAbsDiff=maxDiff;
            diagnostics.meanAbsDiff=diffSum/static_cast<double>(finitePairs);
            diagnostics.rmsDiff=std::sqrt(diffSquares/static_cast<double>(finitePairs));
        }else{
            diagnostics.maxAbsDiff=0.0;diagnostics.meanAbsDiff=0.0;diagnostics.rmsDiff=0.0;
        }
        diagnostics.sourceHash=gpuDiagnosticHashBytes(bgraOut.data(),bgraOut.size());
        diagnostics.gpuTensorHash=gpuDiagnosticHashFloats(gpuValues);
        diagnostics.cpuTensorHash=gpuDiagnosticHashFloats(cpuValues);
        diagnostics.readbackMs=std::chrono::duration<double,std::milli>(clock::now()-started).count();
        if(gpuTensorOut)*gpuTensorOut=std::move(gpuValues);
        return true;
    }

    // Independent second pattern. No D3D11 staging map before inference.
    std::vector<float> writeAlternateTestPattern(std::mutex& mu,int id,bool alternate=true) {
        constexpr UINT w=17,h=19;
        std::vector<uint8_t> src(w*h*4);
        for(UINT y=0;y<h;++y)for(UINT x=0;x<w;++x){
            const size_t p=(y*w+x)*4;
            src[p]=static_cast<uint8_t>(alternate?255-x*11:x*11);
            src[p+1]=static_cast<uint8_t>(alternate?255-y*13:y*13);
            src[p+2]=static_cast<uint8_t>(alternate?255-(x*3+y*7)%256:(x*3+y*7)%256);
            src[p+3]=255;
        }
        auto t=makeTexture(w,h);
        {std::lock_guard<std::mutex> lk(mu);ctx_->UpdateSubresource(t.get(),0,nullptr,src.data(),w*4,0);}
        auto view=makeView(t.get());run(t.get(),w,h,id,mu,view.get());
        std::vector<float> expected(static_cast<size_t>(size_)*size_*3);
        for(int y=0;y<size_;++y)for(int x=0;x<size_;++x){
            const size_t p=(static_cast<UINT>(y)*h/size_*w+static_cast<UINT>(x)*w/size_)*4;
            const size_t i=static_cast<size_t>(y)*size_+x;
            for(int c=0;c<3;++c)expected[static_cast<size_t>(c)*size_*size_+i]=src[p+2-c]/255.0f;
        }
        return expected;
    }

    // Startup-only readback tests channel order, nearest-neighbor coordinates,
    // normalization and buffer layout before enabling the GPU path.
    void selfTest(std::mutex& mu,int id,std::vector<float>* expectedTensorOut=nullptr) {
        constexpr UINT w=17,h=19;std::vector<uint8_t> src(w*h*4);
        for(UINT y=0;y<h;++y)for(UINT x=0;x<w;++x){auto p=(y*w+x)*4;src[p]=static_cast<uint8_t>(x*11);src[p+1]=static_cast<uint8_t>(y*13);src[p+2]=static_cast<uint8_t>((x*3+y*7)%256);src[p+3]=255;}
        auto t=makeTexture(w,h);{std::lock_guard<std::mutex> lk(mu);ctx_->UpdateSubresource(t.get(),0,nullptr,src.data(),w*4,0);}
        auto view=makeView(t.get());
        run(t.get(),w,h,id,mu,view.get());
        D3D11_BUFFER_DESC bd{};buffer(id)->GetDesc(&bd);bd.Usage=D3D11_USAGE_STAGING;bd.BindFlags=0;bd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        winrt::com_ptr<ID3D11Buffer> staging;winrt::check_hresult(dev_->CreateBuffer(&bd,nullptr,staging.put()));
        std::vector<float> result(size_*size_*3);
        {std::lock_guard<std::mutex> lk(mu);ctx_->CopyResource(staging.get(),buffer(id));D3D11_MAPPED_SUBRESOURCE m{};winrt::check_hresult(ctx_->Map(staging.get(),0,D3D11_MAP_READ,0,&m));std::memcpy(result.data(),m.pData,result.size()*sizeof(float));ctx_->Unmap(staging.get(),0);}
        for(int y=0;y<size_;++y)for(int x=0;x<size_;++x){size_t p=(static_cast<UINT>(y)*h/size_*w+static_cast<UINT>(x)*w/size_)*4,i=y*size_+x;for(int c=0;c<3;++c)if(std::abs(result[c*size_*size_+i]-src[p+2-c]/255.0f)>0.00001f)throw std::runtime_error("GPU preprocess self-test failed");}
        std::vector<uint8_t> diagnosticBgra;GpuInputDiagnostics diagnostic;
        if(!diagnose(t.get(),w,h,id,mu,diagnosticBgra,diagnostic)||
           !diagnostic.valid||diagnostic.maxAbsDiff>0.00001||diagnostic.sourceHash==0)
            throw std::runtime_error("GPU preprocess diagnostic readback/self-comparison failed");
        // Preserve the exact verified FP32 contents currently resident in the
        // D3D11 buffer so OpenVINO can validate the imported RemoteTensor
        // against this deterministic, non-zero startup pattern.
        if(expectedTensorOut)*expectedTensorOut=result;
    }
};
