#pragma once
#define NOMINMAX
#include <onnxruntime_cxx_api.h>
#include <onnxruntime_c_api.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

extern "C" {
ORT_API_STATUS(OrtSessionOptionsAppendExecutionProvider_DML, _In_ OrtSessionOptions* options, int device_id);
}

struct YoloDetection {
    float x1=0, y1=0, x2=0, y2=0;
    float confidence=0;
    int classId=-1;
};
struct YoloRunStats {
    double preprocessMs=0;
    double inferenceMs=0;
    double postprocessMs=0;
    float frameAgeMs=0;
    float topScore=0;
    float inputMean=0;
    float inputMax=0;
    float outputAbsMax=0;
    std::array<float,6> rawRow0{};
    int detectionCount=0;
};

class YoloDetector {
    std::unique_ptr<Ort::Env> env_;
    std::unique_ptr<Ort::Session> session_;
    std::unique_ptr<Ort::MemoryInfo> memory_;
    std::string inputName_, outputName_;
    std::string provider_="not initialized";
    std::vector<int64_t> inputShape_{1,3,416,416};
    static constexpr int InputSize=416;
    static constexpr size_t Plane=static_cast<size_t>(InputSize)*InputSize;
    float confidenceThreshold_=0.25f;

    std::vector<float> makeInput(const std::vector<uint8_t>& bgra,int width,int height,
        float& meanValue,float& maxValue) const {
        if(width<=0||height<=0||bgra.size()<static_cast<size_t>(width)*height*4)
            throw std::runtime_error("Invalid ROI image buffer");
        std::vector<float> input(Plane*3);
        double sum=0.0;
        float maximum=0.0f;
        for(int y=0;y<InputSize;++y) {
            const int sy=std::min(height-1,(y*height)/InputSize);
            for(int x=0;x<InputSize;++x) {
                const int sx=std::min(width-1,(x*width)/InputSize);
                const size_t src=(static_cast<size_t>(sy)*width+sx)*4;
                const size_t dst=static_cast<size_t>(y)*InputSize+x;
                // WGC staging buffer is BGRA; Ultralytics models expect RGB NCHW.
                const float red=static_cast<float>(bgra[src+2])*(1.0f/255.0f);
                const float green=static_cast<float>(bgra[src+1])*(1.0f/255.0f);
                const float blue=static_cast<float>(bgra[src])*(1.0f/255.0f);
                input[dst]=red;
                input[Plane+dst]=green;
                input[Plane*2+dst]=blue;
                sum+=static_cast<double>(red+green+blue);
                maximum=std::max({maximum,red,green,blue});
            }
        }
        meanValue=static_cast<float>(sum/static_cast<double>(Plane*3));
        maxValue=maximum;
        return input;
    }

public:
    void initialize(const std::filesystem::path& modelPath,int dmlDeviceId,bool forceCpu=false) {
        if(!std::filesystem::exists(modelPath))
            throw std::runtime_error("Model file not found: "+modelPath.string()+
                ". Put cs1.6-26s-416-fp16.onnx beside WGCMonitorROI.exe.");
        env_=std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING,"CS16-YOLO26");
        Ort::SessionOptions options;
        options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        options.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
        options.DisableMemPattern();
        options.SetIntraOpNumThreads(1);
        options.SetInterOpNumThreads(1);
        options.SetLogSeverityLevel(3);
        if(!forceCpu) {
            Ort::ThrowOnError(OrtSessionOptionsAppendExecutionProvider_DML(options,dmlDeviceId));
            provider_="DirectML (DXGI adapter "+std::to_string(dmlDeviceId)+")";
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
        const auto inputDims=inputInfo.GetShape();
        if(inputInfo.GetElementType()!=ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
           inputDims.size()!=4 || inputDims[1]!=3 || inputDims[2]!=416 || inputDims[3]!=416)
            throw std::runtime_error("Unexpected model input. Expected FP32 [1,3,416,416].");

        auto outputInfo=session_->GetOutputTypeInfo(0).GetTensorTypeAndShapeInfo();
        const auto outputDims=outputInfo.GetShape();
        if(outputInfo.GetElementType()!=ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
           outputDims.size()!=3 || outputDims[1]!=300 || outputDims[2]!=6)
            throw std::runtime_error("Unexpected model output. Expected FP32 [1,300,6].");

        memory_=std::make_unique<Ort::MemoryInfo>(
            Ort::MemoryInfo::CreateCpu(OrtArenaAllocator,OrtMemTypeDefault));

        // One warm-up run absorbs DirectML graph compilation and initial allocation.
        std::vector<float> warm(Plane*3,0.0f);
        auto tensor=Ort::Value::CreateTensor<float>(
            *memory_,warm.data(),warm.size(),inputShape_.data(),inputShape_.size());
        const char* inNames[]={inputName_.c_str()};
        const char* outNames[]={outputName_.c_str()};
        auto output=session_->Run(Ort::RunOptions{nullptr},inNames,&tensor,1,outNames,1);
        if(output.empty())throw std::runtime_error("Model warm-up returned no output.");
    }

    const std::string& provider() const { return provider_; }

    std::vector<YoloDetection> infer(const std::vector<uint8_t>& bgra,int width,int height,
        YoloRunStats& stats) {
        if(!session_||!memory_)throw std::runtime_error("YOLO model is not initialized.");
        using clock=std::chrono::steady_clock;
        auto t0=clock::now();
        auto input=makeInput(bgra,width,height,stats.inputMean,stats.inputMax);
        auto t1=clock::now();
        auto tensor=Ort::Value::CreateTensor<float>(
            *memory_,input.data(),input.size(),inputShape_.data(),inputShape_.size());
        const char* inNames[]={inputName_.c_str()};
        const char* outNames[]={outputName_.c_str()};
        auto outputs=session_->Run(Ort::RunOptions{nullptr},inNames,&tensor,1,outNames,1);
        auto t2=clock::now();

        std::vector<YoloDetection> detections;
        if(outputs.empty()||!outputs[0].IsTensor())
            throw std::runtime_error("YOLO returned an invalid output tensor.");
        auto info=outputs[0].GetTensorTypeAndShapeInfo();
        const auto shape=info.GetShape();
        if(shape.size()!=3||shape[2]!=6)
            throw std::runtime_error("YOLO output shape changed; expected [1,300,6].");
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
        const float coordinateScale=(maxAbs<=1.5f)?static_cast<float>(InputSize):1.0f;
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
            float x1=row[0]*coordinateScale;
            float y1=row[1]*coordinateScale;
            float x2=row[2]*coordinateScale;
            float y2=row[3]*coordinateScale;
            if(!std::isfinite(x1)||!std::isfinite(y1)||!std::isfinite(x2)||!std::isfinite(y2))continue;
            x1=std::clamp(x1,0.0f,static_cast<float>(InputSize));
            y1=std::clamp(y1,0.0f,static_cast<float>(InputSize));
            x2=std::clamp(x2,0.0f,static_cast<float>(InputSize));
            y2=std::clamp(y2,0.0f,static_cast<float>(InputSize));
            if(x2<=x1||y2<=y1)continue;
            detections.push_back({x1,y1,x2,y2,score,cls});
        }
        auto t3=clock::now();
        stats.preprocessMs=std::chrono::duration<double,std::milli>(t1-t0).count();
        stats.inferenceMs=std::chrono::duration<double,std::milli>(t2-t1).count();
        stats.postprocessMs=std::chrono::duration<double,std::milli>(t3-t2).count();
        stats.topScore=topScore;
        stats.detectionCount=static_cast<int>(detections.size());
        return detections;
    }
};
