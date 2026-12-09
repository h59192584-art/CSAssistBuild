#pragma once
#define NOMINMAX
#include <onnxruntime_cxx_api.h>
#include <onnxruntime_c_api.h>
#include <d3d12.h>
#include <dxgi1_2.h>
#include <DirectML.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#include "preprocess.h"
#include "gpu_remote_diagnostics.h"

extern "C" {
ORT_API_STATUS(OrtSessionOptionsAppendExecutionProvider_DML, _In_ OrtSessionOptions* options, int device_id);
}

// The first two entries of the DML provider API table in ONNX Runtime 1.22.
// Access the table through GetExecutionProviderApi rather than importing
// private provider symbols directly.
struct OrtDmlApiV1 {
    OrtStatus* (ORT_API_CALL* SessionOptionsAppendExecutionProvider_DML)(
        OrtSessionOptions* options, int device_id);
    OrtStatus* (ORT_API_CALL* SessionOptionsAppendExecutionProvider_DML1)(
        OrtSessionOptions* options, IDMLDevice* dml_device,
        ID3D12CommandQueue* command_queue);
    // Declared in dml_provider_factory.h right after the two append calls. Needed
    // to wrap our own ID3D12Resource as a DirectML tensor for graph capture.
    OrtStatus* (ORT_API_CALL* CreateGPUAllocationFromD3DResource)(
        ID3D12Resource* d3d_resource, void** dml_resource);
    OrtStatus* (ORT_API_CALL* FreeGPUAllocation)(void* dml_resource);
    OrtStatus* (ORT_API_CALL* GetD3D12ResourceFromAllocation)(
        OrtAllocator* provider, void* dml_resource, ID3D12Resource** d3d_resource);
};

struct YoloDetection {
    float x1=0, y1=0, x2=0, y2=0;
    float confidence=0;
    int classId=-1;
};
struct YoloRunStats {
    double preprocessMs=0;
    double inferenceMs=0;
    double postprocessMs=0;
    double ovProfileSumMs=-1,ovProfileNodes=-1,ovProfileReadMs=-1;
    float frameAgeMs=0;
    float topScore=0;
    float inputMean=0;
    float inputMax=0;
    float outputAbsMax=0;
    std::array<float,6> rawRow0{};
    int detectionCount=0;
    int finiteScoreRows=0;
    int aboveThresholdRows=0;
    int validClassRows=0;
    int validBoxRows=0;
    int bestCandidateIndex=-1;
    std::array<float,6> bestCandidate{};
    int modelInputSize=416;
    uint64_t outputHash=0;
    int outputNonFiniteValues=0,scoreNonZeroRows=0;
    float scoreMin=0.0f,scoreMax=0.0f;
    GpuInputDiagnostics gpuInput;
    GpuOutputDiagnostics gpuOutput;
};

class YoloDetector {
    std::unique_ptr<Ort::Env> env_;
    std::unique_ptr<Ort::Session> session_;
    std::unique_ptr<Ort::MemoryInfo> memory_;
    Microsoft::WRL::ComPtr<ID3D12Device> d3d12Device_;
    Microsoft::WRL::ComPtr<IDMLDevice> dmlDevice_;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> dmlQueue_;
    std::string inputName_, outputName_;
    std::string provider_="not initialized";
    std::vector<int64_t> inputShape_{1,3,416,416};
    int inputSize_=416;
    int outputRows_=300;
    float confidenceThreshold_=0.25f; // V1.27.1 baseline; default target confidence is 0.35
    std::vector<float> inputBuffer_;
    std::vector<int> xMap_,yMap_;
    int mapWidth_=0,mapHeight_=0;
    std::string preprocessPath_="not initialized";
    // GRAPH(1): DirectML graph capture with device-side tensors.
    // ORT 1.22 capture is only correct when the bound input and output live in
    // DirectML device memory: a host binding replays the frame-1 snapshot and a
    // non-binding Run returns a null output handle after the first run. So each
    // frame is uploaded into a D3D12 buffer, wrapped as a DML tensor, captured
    // once through gpu_graph_id and replayed; the result is copied back through a
    // readback heap. Because a capture-enabled session cannot fall back in place,
    // any failure tears capture down and rebuilds a plain session.
    bool captureRequested_=false;
    bool captureReady_=false;
    bool captureActive_=false;
    int captureGraphId_=1;
    std::string captureRejectReason_;
    std::filesystem::path modelPath_;
    int dmlDeviceId_=0;
    bool highPriorityDmlQueue_=false;
    const OrtDmlApiV1* dmlApi_=nullptr;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> captureUploadAlloc_,captureReadbackAlloc_;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> captureList_;
    Microsoft::WRL::ComPtr<ID3D12Fence> captureFence_;
    HANDLE captureFenceEvent_=nullptr;
    UINT64 captureFenceValue_=0;
    Microsoft::WRL::ComPtr<ID3D12Resource> captureUpload_,captureInput_,captureOutput_,captureReadback_;
    void* captureUploadPtr_=nullptr;
    void* captureInputAlloc_=nullptr;
    void* captureOutputAlloc_=nullptr;
    std::unique_ptr<Ort::MemoryInfo> captureMemInfo_;
    std::unique_ptr<Ort::IoBinding> captureBinding_;
    std::unique_ptr<Ort::Value> captureInputValue_,captureOutputValue_;
    std::array<int64_t,3> captureOutputShape_{1,0,6};
    std::vector<float> captureOutputHost_;
    float captureLastInputMean_=-1.0f;
    double captureLastSignature_=-1.0;
    int captureStaleRepeats_=0;

    static bool envFlag(const char* name) {
        char value[8]{};
        const DWORD length=GetEnvironmentVariableA(name,value,8);
        return length==1&&value[0]=='1';
    }

    void failCapture(const std::string& reason) {
        captureRejectReason_=reason;
        captureReady_=false;
        captureActive_=false;
        teardownCapture();
        std::cerr<<"[DML] graph capture rejected: "<<reason<<std::endl;
    }

    void teardownCapture() {
        if(captureUploadPtr_&&captureUpload_) {
            D3D12_RANGE written{0,0};
            captureUpload_->Unmap(0,&written);
            captureUploadPtr_=nullptr;
        }
        captureBinding_.reset();
        captureInputValue_.reset();
        captureOutputValue_.reset();
        if(dmlApi_&&dmlApi_->FreeGPUAllocation) {
            if(captureInputAlloc_) {
                dmlApi_->FreeGPUAllocation(captureInputAlloc_);
                captureInputAlloc_=nullptr;
            }
            if(captureOutputAlloc_) {
                dmlApi_->FreeGPUAllocation(captureOutputAlloc_);
                captureOutputAlloc_=nullptr;
            }
        }
        captureUpload_.Reset();
        captureInput_.Reset();
        captureOutput_.Reset();
        captureReadback_.Reset();
        captureList_.Reset();
        captureUploadAlloc_.Reset();
        captureReadbackAlloc_.Reset();
        captureFence_.Reset();
        if(captureFenceEvent_) {
            CloseHandle(captureFenceEvent_);
            captureFenceEvent_=nullptr;
        }
        captureFenceValue_=0;
        captureOutputHost_.clear();
    }

    void createCaptureBuffer(size_t bytes,D3D12_HEAP_TYPE heap,D3D12_RESOURCE_STATES state,
        D3D12_RESOURCE_FLAGS flags,Microsoft::WRL::ComPtr<ID3D12Resource>& target) {
        D3D12_HEAP_PROPERTIES props{};
        props.Type=heap;
        props.CPUPageProperty=D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
        props.MemoryPoolPreference=D3D12_MEMORY_POOL_UNKNOWN;
        props.CreationNodeMask=1;
        props.VisibleNodeMask=1;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width=bytes;
        desc.Height=1;
        desc.DepthOrArraySize=1;
        desc.MipLevels=1;
        desc.Format=DXGI_FORMAT_UNKNOWN;
        desc.SampleDesc.Count=1;
        desc.SampleDesc.Quality=0;
        desc.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        desc.Flags=flags;
        const HRESULT hr=d3d12Device_->CreateCommittedResource(&props,D3D12_HEAP_FLAG_NONE,
            &desc,state,nullptr,IID_PPV_ARGS(target.ReleaseAndGetAddressOf()));
        if(FAILED(hr))
            throw std::runtime_error("CreateCommittedResource failed (hr="+
                std::to_string(static_cast<long long>(hr))+")");
    }

    static D3D12_RESOURCE_BARRIER captureTransition(ID3D12Resource* resource,
        D3D12_RESOURCE_STATES before,D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Flags=D3D12_RESOURCE_BARRIER_FLAG_NONE;
        barrier.Transition.pResource=resource;
        barrier.Transition.Subresource=D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore=before;
        barrier.Transition.StateAfter=after;
        return barrier;
    }

    void captureUploadFrame() {
        const size_t inBytes=inputBuffer_.size()*sizeof(float);
        std::memcpy(captureUploadPtr_,inputBuffer_.data(),inBytes);
        captureUploadAlloc_->Reset();
        captureList_->Reset(captureUploadAlloc_.Get(),nullptr);
        const D3D12_RESOURCE_BARRIER toCopy[]={captureTransition(captureInput_.Get(),
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_DEST)};
        captureList_->ResourceBarrier(1,toCopy);
        captureList_->CopyBufferRegion(captureInput_.Get(),0,captureUpload_.Get(),0,
            static_cast<UINT64>(inBytes));
        const D3D12_RESOURCE_BARRIER toUav[]={captureTransition(captureInput_.Get(),
            D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_UNORDERED_ACCESS)};
        captureList_->ResourceBarrier(1,toUav);
        captureList_->Close();
        ID3D12CommandList* lists[]={captureList_.Get()};
        dmlQueue_->ExecuteCommandLists(1,lists);
    }

    void captureReadbackOutput() {
        const size_t outBytes=captureOutputHost_.size()*sizeof(float);
        captureReadbackAlloc_->Reset();
        captureList_->Reset(captureReadbackAlloc_.Get(),nullptr);
        const D3D12_RESOURCE_BARRIER toSource[]={captureTransition(captureOutput_.Get(),
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_SOURCE)};
        captureList_->ResourceBarrier(1,toSource);
        captureList_->CopyBufferRegion(captureReadback_.Get(),0,captureOutput_.Get(),0,
            static_cast<UINT64>(outBytes));
        const D3D12_RESOURCE_BARRIER backToUav[]={captureTransition(captureOutput_.Get(),
            D3D12_RESOURCE_STATE_COPY_SOURCE,D3D12_RESOURCE_STATE_UNORDERED_ACCESS)};
        captureList_->ResourceBarrier(1,backToUav);
        captureList_->Close();
        ID3D12CommandList* lists[]={captureList_.Get()};
        dmlQueue_->ExecuteCommandLists(1,lists);
        ++captureFenceValue_;
        if(FAILED(dmlQueue_->Signal(captureFence_.Get(),captureFenceValue_)))
            throw std::runtime_error("fence signal failed");
        if(captureFence_->GetCompletedValue()<captureFenceValue_) {
            if(FAILED(captureFence_->SetEventOnCompletion(captureFenceValue_,captureFenceEvent_)))
                throw std::runtime_error("fence wait registration failed");
            if(WaitForSingleObject(captureFenceEvent_,5000)!=WAIT_OBJECT_0)
                throw std::runtime_error("readback wait timed out");
        }
        void* mapped=nullptr;
        const D3D12_RANGE readRange{0,outBytes};
        if(FAILED(captureReadback_->Map(0,&readRange,&mapped))||!mapped)
            throw std::runtime_error("readback map failed");
        std::memcpy(captureOutputHost_.data(),mapped,outBytes);
        const D3D12_RANGE written{0,0};
        captureReadback_->Unmap(0,&written);
    }

    void captureRunOnce() {
        captureUploadFrame();
        std::cerr<<"[DML] capture run: input uploaded"<<std::endl;
        Ort::RunOptions runOptions{nullptr};
        const std::string id=std::to_string(captureGraphId_);
        runOptions.AddConfigEntry("gpu_graph_id",id.c_str());
        // Capture happens on the first call; later calls replay the same graph on
        // the same device buffers, so only the upload copy feeds new frames.
        session_->Run(runOptions,*captureBinding_);
        captureReadbackOutput();
    }

    std::vector<Ort::Value> captureInferOutputs() {
        captureRunOnce();
        std::vector<Ort::Value> outputs;
        outputs.push_back(Ort::Value::CreateTensor<float>(*memory_,
            captureOutputHost_.data(),captureOutputHost_.size(),
            captureOutputShape_.data(),captureOutputShape_.size()));
        return outputs;
    }

    bool initDeviceCapture(int dmlDeviceId) {
        captureRejectReason_.clear();
        if(!d3d12Device_||!dmlDevice_||!dmlQueue_) {
            captureRejectReason_="DML1 device or command queue unavailable";
            return false;
        }
        try {
            std::cerr<<"[DML] capture step 1: provider api"<<std::endl;
            Ort::ThrowOnError(Ort::GetApi().GetExecutionProviderApi(
                "DML",ORT_API_VERSION,reinterpret_cast<const void**>(&dmlApi_)));
            if(!dmlApi_||!dmlApi_->CreateGPUAllocationFromD3DResource||!dmlApi_->FreeGPUAllocation)
                throw std::runtime_error("ORT DML allocation API is unavailable");

            std::cerr<<"[DML] capture step 2: sizes"<<std::endl;
            const size_t inBytes=inputBuffer_.size()*sizeof(float);
            captureOutputHost_.assign(static_cast<size_t>(outputRows_)*6,0.0f);
            const size_t outBytes=captureOutputHost_.size()*sizeof(float);
            createCaptureBuffer(inBytes,D3D12_HEAP_TYPE_UPLOAD,D3D12_RESOURCE_STATE_GENERIC_READ,
                D3D12_RESOURCE_FLAG_NONE,captureUpload_);
            // The DML EP binds its buffers while they are in UAV state and never
            // transitions externally supplied resources, so these must start (and
            // return to) D3D12_RESOURCE_STATE_UNORDERED_ACCESS around every copy.
            createCaptureBuffer(inBytes,D3D12_HEAP_TYPE_DEFAULT,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,captureInput_);
            createCaptureBuffer(outBytes,D3D12_HEAP_TYPE_DEFAULT,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,captureOutput_);
            createCaptureBuffer(outBytes,D3D12_HEAP_TYPE_READBACK,D3D12_RESOURCE_STATE_COPY_DEST,
                D3D12_RESOURCE_FLAG_NONE,captureReadback_);
            std::cerr<<"[DML] capture step 3: buffers created"<<std::endl;
            if(FAILED(captureUpload_->Map(0,nullptr,&captureUploadPtr_))||!captureUploadPtr_)
                throw std::runtime_error("upload heap map failed");

            std::cerr<<"[DML] capture step 4: upload mapped"<<std::endl;
            if(FAILED(d3d12Device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE,
                    IID_PPV_ARGS(captureUploadAlloc_.GetAddressOf())))||
               FAILED(d3d12Device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE,
                    IID_PPV_ARGS(captureReadbackAlloc_.GetAddressOf()))))
                throw std::runtime_error("command allocator creation failed");
            if(FAILED(d3d12Device_->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_COMPUTE,
                    captureUploadAlloc_.Get(),nullptr,
                    IID_PPV_ARGS(captureList_.GetAddressOf()))))
                throw std::runtime_error("command list creation failed");
            if(FAILED(captureList_->Close()))
                throw std::runtime_error("command list close failed");
            if(FAILED(d3d12Device_->CreateFence(0,D3D12_FENCE_FLAG_NONE,
                    IID_PPV_ARGS(captureFence_.GetAddressOf()))))
                throw std::runtime_error("fence creation failed");
            captureFenceEvent_=CreateEventW(nullptr,FALSE,FALSE,nullptr);
            if(!captureFenceEvent_)throw std::runtime_error("fence event creation failed");

            std::cerr<<"[DML] capture step 5: fence ready"<<std::endl;
            Ort::ThrowOnError(dmlApi_->CreateGPUAllocationFromD3DResource(
                captureInput_.Get(),&captureInputAlloc_));
            std::cerr<<"[DML] capture step 6: input allocation "<<captureInputAlloc_<<std::endl;
            Ort::ThrowOnError(dmlApi_->CreateGPUAllocationFromD3DResource(
                captureOutput_.Get(),&captureOutputAlloc_));
            // ORT 1.22 rejects any other spelling with "Specified device is not
            // supported.": the registered device name for DirectML is uppercase.
            std::cerr<<"[DML] capture step 7: output allocation "<<captureOutputAlloc_<<std::endl;
            captureMemInfo_=std::make_unique<Ort::MemoryInfo>(
                "DML",OrtAllocatorType::OrtDeviceAllocator,0,OrtMemTypeDefault);
            std::cerr<<"[DML] capture step 8: meminfo ok"<<std::endl;
            captureInputValue_=std::make_unique<Ort::Value>(Ort::Value::CreateTensor<float>(
                *captureMemInfo_,static_cast<float*>(captureInputAlloc_),inputBuffer_.size(),
                inputShape_.data(),inputShape_.size()));
            captureOutputShape_={1,static_cast<int64_t>(outputRows_),6};
            captureOutputValue_=std::make_unique<Ort::Value>(Ort::Value::CreateTensor<float>(
                *captureMemInfo_,static_cast<float*>(captureOutputAlloc_),captureOutputHost_.size(),
                captureOutputShape_.data(),captureOutputShape_.size()));
            std::cerr<<"[DML] capture step 9: tensors created"<<std::endl;
            captureBinding_=std::make_unique<Ort::IoBinding>(*session_);
            captureBinding_->BindInput(inputName_.c_str(),*captureInputValue_);
            captureBinding_->BindOutput(outputName_.c_str(),*captureOutputValue_);

            std::cerr<<"[DML] capture step 10: bound in/out"<<std::endl;
            // The first of these runs performs the capture, the rest are replays.
            for(int warmup=0;warmup<3;++warmup)captureRunOnce();
            float maxAbs=0.0f;
            for(const float value:captureOutputHost_) {
                if(!std::isfinite(value))
                    throw std::runtime_error("captured output is not finite");
                maxAbs=std::max(maxAbs,std::abs(value));
            }
            if(maxAbs<=0.0f)throw std::runtime_error("captured output is all zeros");
            captureActive_=true;
            std::cerr<<"[DML] graph capture active (device tensors, DML1 adapter "
                     <<dmlDeviceId<<", gpu_graph_id="<<captureGraphId_
                     <<", output abs max "<<maxAbs<<")"<<std::endl;
            return true;
        } catch(const std::exception& e) {
            failCapture(e.what());
            return false;
        }
    }

    void rebuildSessionWithoutCapture() {
        Ort::SessionOptions options;
        options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        options.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
        if(!envFlag("CSASSIST_DML_MEM_PATTERN"))options.DisableMemPattern();
        options.SetIntraOpNumThreads(1);
        options.SetInterOpNumThreads(1);
        options.SetLogSeverityLevel(3);
        bool usedDml1=false;
        if(highPriorityDmlQueue_&&dmlDevice_&&dmlQueue_) {
            try {
                const OrtDmlApiV1* dmlApi=nullptr;
                Ort::ThrowOnError(Ort::GetApi().GetExecutionProviderApi(
                    "DML",ORT_API_VERSION,reinterpret_cast<const void**>(&dmlApi)));
                if(!dmlApi||!dmlApi->SessionOptionsAppendExecutionProvider_DML1)
                    throw std::runtime_error("DML1 API unavailable");
                Ort::ThrowOnError(dmlApi->SessionOptionsAppendExecutionProvider_DML1(
                    options,dmlDevice_.Get(),dmlQueue_.Get()));
                usedDml1=true;
            } catch(const std::exception&) {
                usedDml1=false;
            }
        }
        if(!usedDml1)
            Ort::ThrowOnError(OrtSessionOptionsAppendExecutionProvider_DML(options,dmlDeviceId_));
        session_.reset();
        session_=std::make_unique<Ort::Session>(*env_,modelPath_.c_str(),options);
        provider_="DirectML without graph capture (DXGI adapter "+
            std::to_string(dmlDeviceId_)+(usedDml1?", DML1 queue":"")+")";
        auto tensor=Ort::Value::CreateTensor<float>(*memory_,inputBuffer_.data(),
            inputBuffer_.size(),inputShape_.data(),inputShape_.size());
        const char* inNames[]={inputName_.c_str()};
        const char* outNames[]={outputName_.c_str()};
        for(int warmup=0;warmup<5;++warmup) {
            auto output=session_->Run(Ort::RunOptions{nullptr},inNames,&tensor,1,outNames,1);
            if(output.empty())throw std::runtime_error("Model warm-up returned no output.");
        }
        std::cerr<<"[DML] session rebuilt without graph capture"<<std::endl;
    }

    void makeInput(const std::vector<uint8_t>& bgra,int width,int height,
        float& meanValue,float& maxValue) {
        if(width<=0||height<=0||bgra.size()<static_cast<size_t>(width)*height*4)
            throw std::runtime_error("Invalid ROI image buffer");
        if(width!=mapWidth_||height!=mapHeight_) {
            xMap_.resize(inputSize_);
            yMap_.resize(inputSize_);
            for(int x=0;x<inputSize_;++x)
                xMap_[x]=std::min(width-1,static_cast<int>(
                    (static_cast<int64_t>(x)*width)/inputSize_));
            for(int y=0;y<inputSize_;++y)
                yMap_[y]=std::min(height-1,static_cast<int>(
                    (static_cast<int64_t>(y)*height)/inputSize_));
            mapWidth_=width;
            mapHeight_=height;
        }
        preprocessBgraToNchw(bgra.data(),width,height,inputSize_,xMap_.data(),yMap_.data(),
            inputBuffer_.data(),meanValue,maxValue);
    }

public:
    void initialize(const std::filesystem::path& modelPath,int dmlDeviceId,
        bool forceCpu=false,bool highPriorityDmlQueue=false) {
        if(!std::filesystem::exists(modelPath))
            throw std::runtime_error("Model file not found: "+modelPath.string()+
                ". Put cs1.6-26s-416-fp16.onnx beside WGCMonitorROI.exe.");
        env_=std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING,"CS16-YOLO26");
        Ort::SessionOptions options;
        options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        options.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
        // TAIL(3): keep the 3.1.12 default (memory pattern off). Set
        // CSASSIST_DML_MEM_PATTERN=1 to let ORT reuse its allocation plan and
        // compare the p95 tail: a constant ~5% of slow Runs points at the
        // per-Run allocation, not at GPU contention.
        {
            char patternFlag[8]{};
            const DWORD patternLength=GetEnvironmentVariableA("CSASSIST_DML_MEM_PATTERN",patternFlag,8);
            if(!(patternLength==1&&patternFlag[0]=='1'))options.DisableMemPattern();
            else std::cerr<<"[DML] memory pattern reuse enabled (experimental)"<<std::endl;
        }
        options.SetIntraOpNumThreads(1);
        options.SetInterOpNumThreads(1);
        options.SetLogSeverityLevel(3);
        // GRAPH(2): opt-in capture. A capture session needs the DML1 device and
        // queue so the frame can be fed from our own D3D12 buffers, so capture is
        // only armed when the DML1 path below succeeds; otherwise the request is
        // logged and the normal host-tensor path runs.
        modelPath_=modelPath;
        dmlDeviceId_=dmlDeviceId;
        highPriorityDmlQueue_=highPriorityDmlQueue;
        captureRequested_=!forceCpu&&envFlag("CSASSIST_DML_GRAPH")&&envFlag("CSASSIST_DML_IOBINDING");
        if(captureRequested_)
            std::cerr<<"[DML] graph capture requested (device tensors, DML1 queue)"<<std::endl;
        if(!forceCpu) {
            if(highPriorityDmlQueue||captureRequested_) {
                try {
                    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
                    HRESULT hr=CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()));
                    if(FAILED(hr))throw std::runtime_error("CreateDXGIFactory1 failed for DML1.");

                    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
                    hr=factory->EnumAdapters1(static_cast<UINT>(dmlDeviceId),adapter.GetAddressOf());
                    if(FAILED(hr))throw std::runtime_error("Could not find the DirectML DXGI adapter.");

                    hr=D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_11_0,
                        IID_PPV_ARGS(d3d12Device_.GetAddressOf()));
                    if(FAILED(hr))throw std::runtime_error("D3D12CreateDevice failed for DML1.");

                    hr=DMLCreateDevice1(d3d12Device_.Get(),DML_CREATE_DEVICE_FLAG_NONE,
                        DML_FEATURE_LEVEL_5_0,IID_PPV_ARGS(dmlDevice_.GetAddressOf()));
                    if(FAILED(hr))throw std::runtime_error("DMLCreateDevice1 failed.");

                    D3D12_COMMAND_QUEUE_DESC queueDesc{};
                    queueDesc.Type=D3D12_COMMAND_LIST_TYPE_COMPUTE;
                    // Capture only needs our own queue; keep NORMAL unless the
                    // user explicitly asked for the high-priority DML1 queue.
                    queueDesc.Priority=highPriorityDmlQueue?D3D12_COMMAND_QUEUE_PRIORITY_HIGH:
                        D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
                    queueDesc.Flags=D3D12_COMMAND_QUEUE_FLAG_NONE;
                    queueDesc.NodeMask=0;
                    hr=d3d12Device_->CreateCommandQueue(
                        &queueDesc,IID_PPV_ARGS(dmlQueue_.GetAddressOf()));
                    std::string queuePriority=highPriorityDmlQueue?"HIGH":"NORMAL";
                    if(FAILED(hr)) {
                        dmlQueue_.Reset();
                        queueDesc.Priority=D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
                        hr=d3d12Device_->CreateCommandQueue(
                            &queueDesc,IID_PPV_ARGS(dmlQueue_.GetAddressOf()));
                        queuePriority="NORMAL (HIGH unsupported)";
                    }
                    if(FAILED(hr))throw std::runtime_error("Could not create a DML1 command queue.");

                    const OrtDmlApiV1* dmlApi=nullptr;
                    Ort::ThrowOnError(Ort::GetApi().GetExecutionProviderApi(
                        "DML",ORT_API_VERSION,reinterpret_cast<const void**>(&dmlApi)));
                    if(!dmlApi||!dmlApi->SessionOptionsAppendExecutionProvider_DML1)
                        throw std::runtime_error("ONNX Runtime DML1 API is unavailable.");
                    Ort::ThrowOnError(dmlApi->SessionOptionsAppendExecutionProvider_DML1(
                        options,dmlDevice_.Get(),dmlQueue_.Get()));
                    provider_="DirectML DML1 (DXGI adapter "+std::to_string(dmlDeviceId)+
                        ", compute queue "+queuePriority+")";
                    if(captureRequested_) {
                        options.AddConfigEntry("ep.dml.enable_graph_capture","1");
                        captureReady_=true;
                        std::cerr<<"[DML] capture session option set on the DML1 device"
                                 <<std::endl;
                    }
                } catch(const std::exception& e) {
                    dmlQueue_.Reset();
                    dmlDevice_.Reset();
                    d3d12Device_.Reset();
                    if(captureRequested_)
                        std::cerr<<"[DML] graph capture rejected: DML1 device unavailable ("
                                 <<e.what()<<")"<<std::endl;
                    Ort::ThrowOnError(OrtSessionOptionsAppendExecutionProvider_DML(options,dmlDeviceId));
                    provider_="DirectML legacy fallback (DML1 unavailable: "+
                        std::string(e.what())+")";
                }
            } else {
                Ort::ThrowOnError(OrtSessionOptionsAppendExecutionProvider_DML(options,dmlDeviceId));
                provider_="DirectML legacy (DXGI adapter "+std::to_string(dmlDeviceId)+")";
            }
        } else {
            provider_="CPU (diagnostic)";
        }
        try {
            session_=std::make_unique<Ort::Session>(*env_,modelPath.c_str(),options);
        } catch(const std::exception& e) {
            // GRAPH(3): the DML EP validates capture support while the session is
            // created, before any frame runs, so a model with even one CPU-fallback
            // node would abort the whole core. Rebuild without capture and keep the
            // normal inference path alive.
            if(!captureReady_)throw;
            captureReady_=false;
            captureActive_=false;
            teardownCapture();
            std::cerr<<"[DML] graph capture rejected: "<<e.what()
                     <<" (the DML EP requires every node to be assigned to it; a model with"
                      " CPU-fallback nodes cannot be captured. The e2e head usually keeps one"
                      " int64 Mod node on the CPU: run Tools\\Patch-ModForDML.bat on the model"
                      " to rewrite it and make the graph capturable); retrying without capture"
                     <<std::endl;
            Ort::SessionOptions fallback;
            fallback.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
            fallback.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
            if(!envFlag("CSASSIST_DML_MEM_PATTERN"))fallback.DisableMemPattern();
            fallback.SetIntraOpNumThreads(1);
            fallback.SetInterOpNumThreads(1);
            fallback.SetLogSeverityLevel(3);
            bool reusedDml1=false;
            if(highPriorityDmlQueue&&dmlDevice_&&dmlQueue_) {
                try {
                    const OrtDmlApiV1* dmlApi=nullptr;
                    Ort::ThrowOnError(Ort::GetApi().GetExecutionProviderApi(
                        "DML",ORT_API_VERSION,reinterpret_cast<const void**>(&dmlApi)));
                    if(!dmlApi||!dmlApi->SessionOptionsAppendExecutionProvider_DML1)
                        throw std::runtime_error("ONNX Runtime DML1 API is unavailable.");
                    Ort::ThrowOnError(dmlApi->SessionOptionsAppendExecutionProvider_DML1(
                        fallback,dmlDevice_.Get(),dmlQueue_.Get()));
                    provider_="DirectML DML1 without graph capture (DXGI adapter "+
                        std::to_string(dmlDeviceId)+")";
                    reusedDml1=true;
                } catch(const std::exception&) {
                    reusedDml1=false;
                }
            }
            if(!reusedDml1) {
                Ort::ThrowOnError(OrtSessionOptionsAppendExecutionProvider_DML(fallback,dmlDeviceId));
                provider_="DirectML legacy without graph capture (DXGI adapter "+
                    std::to_string(dmlDeviceId)+")";
            }
            session_=std::make_unique<Ort::Session>(*env_,modelPath.c_str(),fallback);
        }

        Ort::AllocatorWithDefaultOptions allocator;
        auto inName=session_->GetInputNameAllocated(0,allocator);
        auto outName=session_->GetOutputNameAllocated(0,allocator);
        inputName_=inName.get();
        outputName_=outName.get();

        auto inputInfo=session_->GetInputTypeInfo(0).GetTensorTypeAndShapeInfo();
        inputShape_=inputInfo.GetShape();
        if(inputInfo.GetElementType()!=ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
           inputShape_.size()!=4 || inputShape_[0]!=1 || inputShape_[1]!=3 ||
           inputShape_[2]!=inputShape_[3] || inputShape_[2]<=0)
            throw std::runtime_error("Unsupported model input. Expected fixed FP32 [1,3,S,S].");
        inputSize_=static_cast<int>(inputShape_[2]);
        if(inputSize_!=256 && inputSize_!=320 && inputSize_!=416 && inputSize_!=512 && inputSize_!=640)
            throw std::runtime_error("Supported fixed ONNX input sizes: 256, 320, 416, 512, 640.");

        auto outputInfo=session_->GetOutputTypeInfo(0).GetTensorTypeAndShapeInfo();
        const auto outputDims=outputInfo.GetShape();
        if(outputInfo.GetElementType()!=ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
           outputDims.size()!=3 || outputDims[0]!=1 || outputDims[1]<=0 || outputDims[2]!=6)
            throw std::runtime_error("Unsupported model output. Expected FP32 [1,N,6].");
        outputRows_=static_cast<int>(outputDims[1]);

        memory_=std::make_unique<Ort::MemoryInfo>(
            Ort::MemoryInfo::CreateCpu(OrtArenaAllocator,OrtMemTypeDefault));
        inputBuffer_.assign(static_cast<size_t>(inputSize_)*inputSize_*3,0.0f);
        preprocessPath_=preprocessBackendName();

        // Multiple warm-up runs absorb DirectML graph compilation and first-use
        // allocations before live frames enter the inference worker. A capture
        // session must not see a non-binding Run (it returns a null output handle
        // from the second call on), so capture warms up through the D3D12 path.
        if(captureReady_) {
            if(!initDeviceCapture(dmlDeviceId)) {
                std::cerr<<"[DML] graph capture disabled for this session; rebuilding the"
                            " session without capture"<<std::endl;
                captureReady_=false;
                rebuildSessionWithoutCapture();
            }
        }
        if(!captureActive_) {
            auto tensor=Ort::Value::CreateTensor<float>(
                *memory_,inputBuffer_.data(),inputBuffer_.size(),
                inputShape_.data(),inputShape_.size());
            const char* inNames[]={inputName_.c_str()};
            const char* outNames[]={outputName_.c_str()};
            for(int warmup=0;warmup<5;++warmup) {
                auto output=session_->Run(Ort::RunOptions{nullptr},inNames,&tensor,1,outNames,1);
                if(output.empty())throw std::runtime_error("Model warm-up returned no output.");
            }
        }
    }

    const std::string& provider() const { return provider_; }
    const std::string& preprocessPath() const { return preprocessPath_; }
    int inputSize() const { return inputSize_; }

    std::vector<YoloDetection> infer(const std::vector<uint8_t>& bgra,int width,int height,
        YoloRunStats& stats) {
        if(!session_||!memory_)throw std::runtime_error("YOLO model is not initialized.");
        using clock=std::chrono::steady_clock;
        auto t0=clock::now();
        makeInput(bgra,width,height,stats.inputMean,stats.inputMax);
        auto t1=clock::now();
        auto tensor=Ort::Value::CreateTensor<float>(
            *memory_,inputBuffer_.data(),inputBuffer_.size(),inputShape_.data(),inputShape_.size());
        const char* inNames[]={inputName_.c_str()};
        const char* outNames[]={outputName_.c_str()};
        std::vector<Ort::Value> outputs;
        if(captureActive_) {
            try {
                outputs=captureInferOutputs();
            } catch(const std::exception& e) {
                // A capture session cannot fall back in place: a non-binding Run
                // returns a null output handle. Rebuild the session without
                // capture and report the reason once.
                captureReady_=false;
                captureActive_=false;
                teardownCapture();
                std::cerr<<"[DML] graph capture failed at runtime: "<<e.what()
                         <<"; rebuilding the session without capture"<<std::endl;
                rebuildSessionWithoutCapture();
            }
        }
        if(outputs.empty())
            outputs=session_->Run(Ort::RunOptions{nullptr},inNames,&tensor,1,outNames,1);
        auto t2=clock::now();

        std::vector<YoloDetection> detections;
        if(outputs.empty()||!outputs[0].IsTensor())
            throw std::runtime_error("YOLO returned an invalid output tensor.");
        auto info=outputs[0].GetTensorTypeAndShapeInfo();
        const auto shape=info.GetShape();
        if(shape.size()!=3||shape[0]!=1||shape[1]<=0||shape[2]!=6)
            throw std::runtime_error("YOLO output shape changed; expected [1,N,6].");
        const int count=static_cast<int>(shape[1]);
        const float* values=outputs[0].GetTensorData<float>();
        float maxAbs=0.0f;
        float outputAbsMax=0.0f;
        for(int i=0;i<count*6;++i) {
            const float v=values[i];
            if(std::isfinite(v))outputAbsMax=std::max(outputAbsMax,std::abs(v));
        }
        for(int i=0;i<count;++i) {
            for(int j=0;j<4;++j) {
                const float v=values[static_cast<size_t>(i)*6+j];
                if(std::isfinite(v))maxAbs=std::max(maxAbs,std::abs(v));
            }
        }
        std::copy_n(values,6,stats.rawRow0.begin());
        stats.outputAbsMax=outputAbsMax;
        const float coordinateScale=(maxAbs<=1.5f)?static_cast<float>(inputSize_):1.0f;
        const float toCanonical=416.0f/static_cast<float>(inputSize_);
        float topScore=0.0f;
        detections.reserve(32);
        // YOLO26 end-to-end export: each row is [x1,y1,x2,y2,score,class].
        // NMS is already handled by the end-to-end head; do not run a second NMS pass.
        for(int i=0;i<count;++i) {
            const float* row=values+static_cast<size_t>(i)*6;
            const float score=row[4];
            if(!std::isfinite(score))continue;
            topScore=std::max(topScore,score);
            if(score<confidenceThreshold_)continue;
            int cls=static_cast<int>(std::lround(row[5]));
            float x1=row[0]*coordinateScale*toCanonical;
            float y1=row[1]*coordinateScale*toCanonical;
            float x2=row[2]*coordinateScale*toCanonical;
            float y2=row[3]*coordinateScale*toCanonical;
            if(!std::isfinite(x1)||!std::isfinite(y1)||!std::isfinite(x2)||!std::isfinite(y2))continue;
            x1=std::clamp(x1,0.0f,416.0f);
            y1=std::clamp(y1,0.0f,416.0f);
            x2=std::clamp(x2,0.0f,416.0f);
            y2=std::clamp(y2,0.0f,416.0f);
            if(x2<=x1||y2<=y1)continue;
            detections.push_back({x1,y1,x2,y2,score,cls});
        }
        auto t3=clock::now();
        stats.preprocessMs=std::chrono::duration<double,std::milli>(t1-t0).count();
        stats.inferenceMs=std::chrono::duration<double,std::milli>(t2-t1).count();
        stats.postprocessMs=std::chrono::duration<double,std::milli>(t3-t2).count();
        stats.topScore=topScore;
        stats.detectionCount=static_cast<int>(detections.size());
        stats.modelInputSize=inputSize_;
        // Guard against a replay that keeps writing a stale captured result: if
        // the device upload is not reaching the graph, the input mean keeps
        // changing while a non-empty detection set repeats identically for many
        // frames. That tears capture down and rebuilds a plain session.
        if(captureActive_) {
            const double signature=static_cast<double>(topScore)*4093.0+
                static_cast<double>(detections.size());
            const bool inputChanged=std::fabs(stats.inputMean-captureLastInputMean_)>1.0e-6f;
            if(inputChanged&&!detections.empty()&&signature==captureLastSignature_) {
                if(++captureStaleRepeats_>=12) {
                    captureActive_=false;
                    captureReady_=false;
                    teardownCapture();
                    std::cerr<<"[DML] graph capture rejected: replay output froze while the"
                                " input kept changing; rebuilding the session without capture"
                             <<std::endl;
                    rebuildSessionWithoutCapture();
                }
            } else {
                captureStaleRepeats_=0;
            }
            captureLastInputMean_=stats.inputMean;
            captureLastSignature_=signature;
        }
        return detections;
    }
};