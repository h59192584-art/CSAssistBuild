#pragma once
#include "yolo_detector.h"
#include <openvino/openvino.hpp>
#include <openvino/runtime/properties.hpp>
#include <openvino/runtime/intel_gpu/properties.hpp>
#include <iostream>
#include <filesystem>
#include <stdexcept>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>
#include <array>

// Native OpenVINO GPU backend. The input/output interface remains exactly the
// same as the ONNX model: FP32 NCHW input, [1,300,6] result. OpenVINO controls
// internal precision selection and kernels on Intel Arc graphics.
class OpenVinoDetector {
    ov::Core core_;
    ov::CompiledModel compiled_;
    ov::InferRequest request_;
    std::string provider_="OpenVINO uninitialized";
    std::string preprocessPath_=preprocessBackendName();
    std::vector<int> xMap_, yMap_;
    std::vector<float> outputFloat_;
    int mapWidth_=0, mapHeight_=0;
    float confidenceThreshold_=0.25f;
    static constexpr int InputSize=416;
    static constexpr size_t Plane=416u*416u;
public:
    void initialize(const std::filesystem::path& modelPath) {
        if(!std::filesystem::exists(modelPath))
            throw std::runtime_error("Model file not found: "+modelPath.string());
        std::cout << "[OpenVINO] Available devices:";
        const auto available=core_.get_available_devices();
        for (const auto& d: available) std::cout << " " << d;
        std::cout << std::endl;
        if(std::find_if(available.begin(),available.end(),[](const std::string& d) {
                return d=="GPU" || d.rfind("GPU.",0)==0;
            })==available.end())
            throw std::runtime_error("OpenVINO GPU plugin is unavailable");

        const auto cachePath=modelPath.parent_path()/"ov_cache";
        try {
            std::filesystem::create_directories(cachePath);
            core_.set_property(ov::cache_dir(cachePath.string()));
        } catch(const std::exception& e) {
            std::cout<<"[OpenVINO] Optional cache disabled: "<<e.what()<<std::endl;
        }

        std::cout<<"[OpenVINO] Reading ONNX model..."<<std::endl;
        const auto model=core_.read_model(modelPath.string());
        if(model->inputs().size()!=1 || model->outputs().size()!=1)
            throw std::runtime_error("Expected one input and one output");
        const auto inputShape=model->input().get_shape();
        const auto outputShape=model->output().get_shape();
        if(inputShape!=ov::Shape{1,3,416,416})
            throw std::runtime_error("Unexpected OpenVINO input shape");
        if(outputShape!=ov::Shape{1,300,6})
            throw std::runtime_error("Unexpected OpenVINO output shape");
        if(model->input().get_element_type()!=ov::element::f32)
            throw std::runtime_error("Model input is not FP32; do not reinterpret it");

        // LATENCY hint prioritizes request completion over parallel throughput.
        // GPU plugin chooses its own internal precision; there is no accidental
        // reinterpret cast from FP32 input to FP16/INT8.
        std::cout<<"[OpenVINO] Compiling model for GPU in LATENCY mode..."<<std::endl;
        compiled_=core_.compile_model(
            model,"GPU",ov::hint::performance_mode(ov::hint::PerformanceMode::LATENCY));
        request_=compiled_.create_infer_request();
        if(request_.get_input_tensor().get_element_type()!=ov::element::f32)
            throw std::runtime_error("Compiled model input is not FP32");
        auto outShape=request_.get_output_tensor().get_shape();
        if(outShape!=ov::Shape{1,300,6})
            throw std::runtime_error("Compiled output tensor does not match [1,300,6]");
        provider_="OpenVINO GPU LATENCY ("+core_.get_property("GPU",ov::device::full_name)+")";
        xMap_.resize(InputSize);
        yMap_.resize(InputSize);
        outputFloat_.resize(300*6);
        // A bounded warmup absorbs one-time kernel initialization.
        auto input=request_.get_input_tensor();
        std::fill_n(input.data<float>(),Plane*3,0.0f);
        for(int i=0;i<3;++i) request_.infer();
        std::cout<<"[OpenVINO] GPU model compiled; input FP32, internal precision auto."<<std::endl;
    }

    const std::string& provider() const { return provider_; }
    const std::string& preprocessPath() const { return preprocessPath_; }

    std::vector<YoloDetection> infer(
        const std::vector<uint8_t>& bgra,int width,int height,YoloRunStats& stats) {
        using clock=std::chrono::steady_clock;
        if(bgra.size()<static_cast<size_t>(width)*height*4||width<=0||height<=0)
            throw std::runtime_error("Invalid ROI for OpenVINO");
        if(mapWidth_!=width||mapHeight_!=height) {
            for(int i=0;i<InputSize;++i) {
                xMap_[i]=std::min(width-1,static_cast<int>(static_cast<int64_t>(i)*width/InputSize));
                yMap_[i]=std::min(height-1,static_cast<int>(static_cast<int64_t>(i)*height/InputSize));
            }
            mapWidth_=width;mapHeight_=height;
        }
        const auto t0=clock::now();
        auto input=request_.get_input_tensor();
        preprocessBgraToNchw(
            bgra.data(),width,height,xMap_.data(),yMap_.data(),
            input.data<float>(),stats.inputMean,stats.inputMax);
        const auto t1=clock::now();

        request_.infer();
        const auto t2=clock::now();
        const auto out=request_.get_output_tensor();
        const auto type=out.get_element_type();
        const float* values=nullptr;
        if(type==ov::element::f32) {
            values=out.data<const float>();
        } else if(type==ov::element::f16) {
            const auto* src=out.data<const ov::float16>();
            for(size_t i=0;i<outputFloat_.size();++i)
                outputFloat_[i]=static_cast<float>(src[i]);
            values=outputFloat_.data();
        } else {
            throw std::runtime_error("Unsupported OpenVINO output type");
        }
        constexpr int count=300;
        std::vector<YoloDetection> detections;
        detections.reserve(32);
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
        const float coordinateScale=(maxAbs<=1.5f)?static_cast<float>(416):1.0f;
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
            x1=std::clamp(x1,0.0f,static_cast<float>(416));
            y1=std::clamp(y1,0.0f,static_cast<float>(416));
            x2=std::clamp(x2,0.0f,static_cast<float>(416));
            y2=std::clamp(y2,0.0f,static_cast<float>(416));
            if(x2<=x1||y2<=y1)continue;
            detections.push_back({x1,y1,x2,y2,score,cls});
        }

        const auto t3=clock::now();
        stats.preprocessMs=std::chrono::duration<double,std::milli>(t1-t0).count();
        stats.inferenceMs=std::chrono::duration<double,std::milli>(t2-t1).count();
        stats.postprocessMs=std::chrono::duration<double,std::milli>(t3-t2).count();
        stats.topScore=topScore;
        stats.detectionCount=static_cast<int>(detections.size());
        return detections;
    }
};
