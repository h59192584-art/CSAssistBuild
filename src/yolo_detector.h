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
    bool memPatternEnabled_=true;
    // PERF(DML #2): the input Ort::Value wraps the persistent inputBuffer_, so it
    // only has to be built once instead of on every inference frame.
    Ort::Value inputTensor_;
    // PERF(DML #2): bind a persistent input tensor and a preallocated output
    // tensor once. ORT then writes the result straight into outputBuffer_, so a
    // frame costs no Value-vector allocation and no output copy.
    std::unique_ptr<Ort::IoBinding> binding_;
    std::unique_ptr<Ort::RunOptions> graphOptions_;
    bool graphCapture_=false;
    std::vector<float> outputBuffer_;
    Ort::Value outputTensor_;
    std::vector<int64_t> outputShape_;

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
        // PERF(DML #1): restore the 3.1.12 behaviour -- memory-pattern reuse is
        // OFF by default because enabling it measured slower on the DirectML EP.
        // Opt in with CSASSIST_DML_MEM_PATTERN=1 for an A/B test.
        {
            char patternFlag[8]{};
            const DWORD patternLength=GetEnvironmentVariableA("CSASSIST_DML_MEM_PATTERN",patternFlag,8);
            memPatternEnabled_=(patternLength==1&&patternFlag[0]=='1');
            if(!memPatternEnabled_)options.DisableMemPattern();
        }
        options.SetIntraOpNumThreads(1);
        options.SetInterOpNumThreads(1);
        options.SetLogSeverityLevel(3);
        if(!forceCpu) {
            if(highPriorityDmlQueue) {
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
                    queueDesc.Priority=D3D12_COMMAND_QUEUE_PRIORITY_HIGH;
                    queueDesc.Flags=D3D12_COMMAND_QUEUE_FLAG_NONE;
                    queueDesc.NodeMask=0;
                    hr=d3d12Device_->CreateCommandQueue(
                        &queueDesc,IID_PPV_ARGS(dmlQueue_.GetAddressOf()));
                    std::string queuePriority="HIGH";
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
                } catch(const std::exception& e) {
                    dmlQueue_.Reset();
                    dmlDevice_.Reset();
                    d3d12Device_.Reset();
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
        session_=std::make_unique<Ort::Session>(*env_,modelPath.c_str(),options);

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
        provider_+=" [mem-pattern="+std::string(memPatternEnabled_?"ON":"OFF")+"]";
        inputTensor_=Ort::Value::CreateTensor<float>(
            *memory_,inputBuffer_.data(),inputBuffer_.size(),inputShape_.data(),inputShape_.size());

        // Multiple warm-up runs absorb DirectML graph compilation and first-use
        // allocations before live frames enter the inference worker.
        const char* inNames[]={inputName_.c_str()};
        const char* outNames[]={outputName_.c_str()};
        for(int warmup=0;warmup<5;++warmup) {
            auto output=session_->Run(Ort::RunOptions{nullptr},inNames,&inputTensor_,1,outNames,1);
            if(output.empty())throw std::runtime_error("Model warm-up returned no output.");
        }
        // NOTE: IoBinding/预绑定输出在部分 DirectML 驱动组合上会写不满输出缓冲，
        // 表现为"推理不报错但没有任何目标"。为了不再影响可用性，默认走 3.1.12 的
        // 普通 Session::Run；需要试验绑定路径时设 CSASSIST_DML_IOBINDING=1。
        {
            char bindFlag[8]{};
            const DWORD bindLength=GetEnvironmentVariableA("CSASSIST_DML_IOBINDING",bindFlag,8);
            const bool useBinding=bindLength==1&&bindFlag[0]=='1';
            if(useBinding) {
                outputShape_={1,static_cast<int64_t>(outputRows_),6};
                outputBuffer_.assign(static_cast<size_t>(outputRows_)*6,0.0f);
                outputTensor_=Ort::Value::CreateTensor<float>(*memory_,outputBuffer_.data(),
                    outputBuffer_.size(),outputShape_.data(),outputShape_.size());
                binding_=std::make_unique<Ort::IoBinding>(*session_);
                binding_->BindInput(inputName_.c_str(),inputTensor_);
                binding_->BindOutput(outputName_.c_str(),outputTensor_);
                std::cout<<"[DML] IoBinding output reuse enabled (experimental)"<<std::endl;
            }
        }
        {
            char graphFlag[8]{};
            const DWORD graphLength=GetEnvironmentVariableA("CSASSIST_DML_GRAPH",graphFlag,8);
            if(graphLength==1&&graphFlag[0]=='1') {
                graphOptions_=std::make_unique<Ort::RunOptions>();
                graphOptions_->AddConfigEntry("gpu_graph_id","1");
                graphCapture_=true;
                std::cout<<"[DML] graph capture requested (gpu_graph_id=1); falls back automatically if rejected"<<std::endl;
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
        const char* inNames[]={inputName_.c_str()};
        const char* outNames[]={outputName_.c_str()};
        std::vector<Ort::Value> outputs;
        std::vector<YoloDetection> detections;
        const float* values=nullptr;
        int count=0;
        if(binding_) {
            if(graphCapture_&&graphOptions_) {
                try {
                    session_->Run(*graphOptions_,*binding_);
                } catch(const std::exception& graphError) {
                    graphCapture_=false;
                    std::cerr<<"[DML] graph capture rejected: "<<graphError.what()
                             <<" | continuing with bound IoBinding runs"<<std::endl;
                    session_->Run(Ort::RunOptions{nullptr},*binding_);
                }
            } else {
                session_->Run(Ort::RunOptions{nullptr},*binding_);
            }
            count=outputRows_;
            values=outputBuffer_.data();
        } else {
            outputs=session_->Run(Ort::RunOptions{nullptr},inNames,&inputTensor_,1,outNames,1);
            if(outputs.empty()||!outputs[0].IsTensor())
                throw std::runtime_error("YOLO returned an invalid output tensor.");
            auto info=outputs[0].GetTensorTypeAndShapeInfo();
            const auto shape=info.GetShape();
            if(shape.size()!=3||shape[0]!=1||shape[1]<=0||shape[2]!=6)
                throw std::runtime_error("YOLO output shape changed; expected [1,N,6].");
            count=static_cast<int>(shape[1]);
            values=outputs[0].GetTensorData<float>();
        }
        auto t2=clock::now();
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
        return detections;
    }
};