#pragma once
#ifndef CL_TARGET_OPENCL_VERSION
#define CL_TARGET_OPENCL_VERSION 300
#endif
#include "yolo_detector.h"
#include <openvino/openvino.hpp>
#include <openvino/core/preprocess/pre_post_process.hpp>
#include <openvino/runtime/properties.hpp>
#include <openvino/runtime/intel_gpu/properties.hpp>
#include <openvino/runtime/intel_gpu/remote_properties.hpp>
#include <openvino/op/fake_quantize.hpp>
#include <openvino/runtime/intel_gpu/ocl/dx.hpp>
#include <openvino/runtime/intel_gpu/ocl/ocl.hpp>
#include <openvino/runtime/remote_tensor.hpp>
#include <d3d11.h>
#include <CL/cl_d3d11.h>
#include <winrt/base.h>
#include <memory>
#include <string>
#include <functional>
#include <limits>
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
    std::vector<ov::InferRequest> requests_;
    struct WorkerState {
        std::vector<int> xMap;
        std::vector<int> yMap;
        std::vector<float> outputFloat;
        std::vector<float> inputScratch;
        ov::Tensor hostInput;
        ov::RemoteTensor remoteInput;
        bool remoteBound=false;
        winrt::com_ptr<ID3D11Buffer> d3dInputBuffer;
        cl_command_queue d3dInteropQueue=nullptr;
        clEnqueueAcquireD3D11ObjectsKHR_fn acquireD3D11=nullptr;
        clEnqueueReleaseD3D11ObjectsKHR_fn releaseD3D11=nullptr;
        bool d3dResourceIdentityMatch=false;
        size_t d3dBufferBytes=0,clBufferBytes=0;
        std::chrono::steady_clock::time_point prepStart{},inferStart{};
        int mapWidth=0,mapHeight=0;
    };
    std::vector<WorkerState> workers_;
    std::string provider_="OpenVINO uninitialized";
    std::string preprocessPath_=preprocessBackendName();
    int activeRequests_=1;
    bool asyncMode_=false;
    int inputSize_=416;
    ov::element::Type inputType_=ov::element::f32;
    bool nativeInput_=false;
    bool reuseBindings_=true,profileOps_=false;
    int outputRows_=300;
    std::string precisionName_="AUTO";
    std::string queuePriorityName_="MEDIUM";
    std::string queueThrottleName_="MEDIUM";
    float confidenceThreshold_=0.25f; // V1.27.1 baseline; default target confidence is 0.35
    void initializeD3D11Interop(int id,ID3D11Buffer* buffer) {
        auto& worker=workers_.at(static_cast<size_t>(id));
        if(!buffer)throw std::runtime_error("D3D11 remote input buffer is null");
        auto remote=worker.remoteInput.as<ov::intel_gpu::ocl::D3DBufferTensor>();
        cl_mem mem=remote.get();
        if(!mem)throw std::runtime_error("OpenVINO D3D11 RemoteTensor returned a null cl_mem handle");
        auto remoteContext=compiled_.get_context().as<ov::intel_gpu::ocl::ClContext>();
        cl_context context=remoteContext;
        if(!context)throw std::runtime_error("OpenVINO GPU RemoteContext returned a null OpenCL context");
        size_t deviceBytes=0;
        cl_int status=clGetContextInfo(context,CL_CONTEXT_DEVICES,0,nullptr,&deviceBytes);
        if(status!=CL_SUCCESS||deviceBytes<sizeof(cl_device_id)||deviceBytes%sizeof(cl_device_id)!=0)
            throw std::runtime_error("Unable to enumerate OpenCL devices from the OpenVINO D3D11 context");
        std::vector<cl_device_id> devices(deviceBytes/sizeof(cl_device_id));
        status=clGetContextInfo(context,CL_CONTEXT_DEVICES,deviceBytes,devices.data(),nullptr);
        if(status!=CL_SUCCESS)throw std::runtime_error("clGetContextInfo(CL_CONTEXT_DEVICES) failed: "+std::to_string(status));
        for(cl_device_id device:devices) {
            size_t extensionBytes=0;
            if(clGetDeviceInfo(device,CL_DEVICE_EXTENSIONS,0,nullptr,&extensionBytes)!=CL_SUCCESS||extensionBytes==0)continue;
            std::string extensions(extensionBytes,'\0');
            if(clGetDeviceInfo(device,CL_DEVICE_EXTENSIONS,extensionBytes,extensions.data(),nullptr)!=CL_SUCCESS)continue;
            if(extensions.find("cl_khr_d3d11_sharing")==std::string::npos)continue;
            cl_platform_id platform=nullptr;
            if(clGetDeviceInfo(device,CL_DEVICE_PLATFORM,sizeof(platform),&platform,nullptr)!=CL_SUCCESS||!platform)continue;
            auto acquire=reinterpret_cast<clEnqueueAcquireD3D11ObjectsKHR_fn>(
                clGetExtensionFunctionAddressForPlatform(platform,"clEnqueueAcquireD3D11ObjectsKHR"));
            auto release=reinterpret_cast<clEnqueueReleaseD3D11ObjectsKHR_fn>(
                clGetExtensionFunctionAddressForPlatform(platform,"clEnqueueReleaseD3D11ObjectsKHR"));
            if(!acquire||!release)continue;
            const cl_queue_properties queueProperties[]={0};
            cl_int queueStatus=CL_SUCCESS;
            cl_command_queue queue=clCreateCommandQueueWithProperties(context,device,queueProperties,&queueStatus);
            if(queueStatus!=CL_SUCCESS||!queue)continue;
            worker.d3dInteropQueue=queue;
            worker.acquireD3D11=acquire;
            worker.releaseD3D11=release;
            break;
        }
        if(!worker.d3dInteropQueue||!worker.acquireD3D11||!worker.releaseD3D11)
            throw std::runtime_error("OpenVINO GPU context does not expose a usable cl_khr_d3d11_sharing queue");
        worker.d3dInputBuffer.copy_from(buffer);
        ID3D11Buffer* importedBuffer=remote;
        if(!importedBuffer)throw std::runtime_error("D3DBufferTensor did not expose its underlying ID3D11Buffer");
        winrt::com_ptr<IUnknown> sourceIdentity,importedIdentity;
        winrt::check_hresult(buffer->QueryInterface(__uuidof(IUnknown),sourceIdentity.put_void()));
        winrt::check_hresult(importedBuffer->QueryInterface(__uuidof(IUnknown),importedIdentity.put_void()));
        worker.d3dResourceIdentityMatch=sourceIdentity.get()==importedIdentity.get();
        D3D11_BUFFER_DESC sourceDesc{},importedDesc{};
        buffer->GetDesc(&sourceDesc);importedBuffer->GetDesc(&importedDesc);
        worker.d3dBufferBytes=sourceDesc.ByteWidth;
        if(!worker.d3dResourceIdentityMatch)
            throw std::runtime_error("OpenVINO D3DBufferTensor does not reference the exact D3D11 preprocessing buffer");
        if(sourceDesc.ByteWidth!=importedDesc.ByteWidth||
           sourceDesc.ByteWidth!=worker.hostInput.get_byte_size())
            throw std::runtime_error("D3D11 remote input buffer byte width does not match the FP32 NCHW tensor");
        status=clGetMemObjectInfo(mem,CL_MEM_SIZE,sizeof(worker.clBufferBytes),&worker.clBufferBytes,nullptr);
        if(status!=CL_SUCCESS||worker.clBufferBytes!=sourceDesc.ByteWidth)
            throw std::runtime_error("OpenVINO cl_mem size does not match the imported D3D11 buffer");
    }

public:
    void initialize(const std::filesystem::path& modelPath,int requestedWorkers=1,
        const std::string& queuePriority="medium",const std::string& queueThrottle="medium",bool asyncMode=false,ID3D11Device* sharedDevice=nullptr,bool requireInt8=false,const std::string& inputPrecision="fp32",bool nativeInput=false,bool reuseBindings=true,bool profileOps=false) {
        reuseBindings_=reuseBindings;profileOps_=profileOps;
        nativeInput_=nativeInput;
        if(nativeInput_&&sharedDevice)throw std::runtime_error("Native host input experiment does not support remote buffers");
        asyncMode_=asyncMode;
        activeRequests_=std::clamp(requestedWorkers,1,2);
        const auto toPriority=[](const std::string& value) {
            if(value=="low")return ov::hint::Priority::LOW;
            if(value=="high")return ov::hint::Priority::HIGH;
            return ov::hint::Priority::MEDIUM;
        };
        const auto toThrottle=[](const std::string& value) {
            if(value=="low")return ov::intel_gpu::hint::ThrottleLevel::LOW;
            if(value=="medium")return ov::intel_gpu::hint::ThrottleLevel::MEDIUM;
            return ov::intel_gpu::hint::ThrottleLevel::HIGH;
        };
        const auto gpuQueuePriority=toPriority(queuePriority);
        const auto gpuQueueThrottle=toThrottle(queueThrottle);
        queuePriorityName_=queuePriority;queueThrottleName_=queueThrottle;
        if(!std::filesystem::exists(modelPath))
            throw std::runtime_error("Model file not found. Check that cs1.6-26s-416-fp16.onnx is beside WGCMonitorROI.exe.");
        std::cout << "[OpenVINO] Available devices:";
        const auto available=core_.get_available_devices();
        for (const auto& d: available) std::cout << " " << d;
        std::cout << std::endl;
        if(std::find_if(available.begin(),available.end(),[](const std::string& d) {
                return d=="GPU" || d.rfind("GPU.",0)==0;
            })==available.end())
            throw std::runtime_error("OpenVINO GPU plugin is unavailable");

        const auto cachePath=modelPath.parent_path()/"ov_cache";
        const auto cacheWide=cachePath.wstring();
        const bool cachePathAscii=std::all_of(cacheWide.begin(),cacheWide.end(),
            [](wchar_t ch){return ch>=0&&ch<=0x7f;});
        if(cachePathAscii) {
            try {
                std::filesystem::create_directories(cachePath);
                core_.set_property(ov::cache_dir(cachePath.string()));
            } catch(const std::exception& e) {
                std::cout<<"[OpenVINO] Optional cache disabled: "<<e.what()<<std::endl;
            }
        } else {
            std::cout<<"[OpenVINO] Optional model-folder cache disabled for a non-ASCII path; "
                     <<"the model itself will be opened through std::filesystem::path."<<std::endl;
        }

        std::cout<<"[OpenVINO] Reading ONNX model with Unicode-safe filesystem path..."<<std::endl;
        auto model=core_.read_model(modelPath);
        if(model->inputs().size()!=1 || model->outputs().size()!=1)
            throw std::runtime_error("Expected one input and one output");
        const auto inputShape=model->input().get_shape();
        const auto outputShape=model->output().get_shape();
        if(inputShape.size()!=4 || inputShape[0]!=1 || inputShape[1]!=3 ||
           inputShape[2]!=inputShape[3] ||
           (inputShape[2]!=256 && inputShape[2]!=320 && inputShape[2]!=416 && inputShape[2]!=512 && inputShape[2]!=640))
            throw std::runtime_error("Unsupported OpenVINO input. Expected fixed square [1,3,S,S] where S is 256, 320, 416, 512, or 640.");
        if(outputShape.size()!=3 || outputShape[0]!=1 || outputShape[1]<=0 || outputShape[2]!=6)
            throw std::runtime_error("Unsupported OpenVINO output. Expected [1,N,6].");
        const auto originalType=model->input().get_element_type();
        if(originalType!=ov::element::f32&&originalType!=ov::element::f16)
            throw std::runtime_error("Model input must be FP32 or FP16");
        if(inputPrecision!="fp32"&&inputPrecision!="fp16")
            throw std::runtime_error("Input precision must be fp32 or fp16");
        inputType_=inputPrecision=="fp16"?ov::element::f16:ov::element::f32;
        if(sharedDevice&&inputType_!=ov::element::f32)
            throw std::runtime_error("Remote input currently supports only FP32");
        if(inputType_!=originalType) {
            ov::preprocess::PrePostProcessor ppp(model);
            ppp.input().tensor().set_element_type(inputType_);
            ppp.input().preprocess().convert_element_type(originalType);
            model=ppp.build();
        }
        std::cout<<"[OpenVINO] OriginalInputType="<<originalType.get_type_name()
            <<" | ExternalInputType="<<inputType_.get_type_name()<<std::endl;
        inputSize_=static_cast<int>(inputShape[2]);
        outputRows_=static_cast<int>(outputShape[1]);
        size_t quantOps=0;
        for(const auto& op:model->get_ops()) {
            auto fq=std::dynamic_pointer_cast<ov::op::v0::FakeQuantize>(op);
            if(fq&&(fq->get_levels()==255||fq->get_levels()==256))++quantOps;
        }
        if(requireInt8&&quantOps==0)throw std::runtime_error("INT8 mode requires a calibrated quantized model (8-bit FakeQuantize); FP16 hint is not quantization");
        std::cout<<"[OpenVINO] QuantizedGraphOps="<<quantOps<<" | INT8 required="<<(requireInt8?1:0)<<std::endl;
        // Use OpenVINO's documented Windows D3D11 interop context. VA_SHARED
        // expects a VA display/device handle; ID3D11Device* must be wrapped by
        // D3DContext rather than passed through va_device.
        std::unique_ptr<ov::intel_gpu::ocl::D3DContext> shared;
        if(sharedDevice) {
            shared=std::make_unique<ov::intel_gpu::ocl::D3DContext>(core_,sharedDevice,-1);
            std::cout<<"[OpenVINO] Official D3D11 remote context created"<<std::endl;
        }

        // Single request: choose low single-image latency.
        // Two independent requests: choose throughput mode with two inflight frames.
        // This is A/B testable because parallel work can compete with game graphics.
        const auto mode=activeRequests_==2
            ?ov::hint::PerformanceMode::THROUGHPUT
            :ov::hint::PerformanceMode::LATENCY;
        std::cout<<"[OpenVINO] Compiling GPU model with "<<activeRequests_
            <<" request(s), "<<(activeRequests_==2?"THROUGHPUT":"LATENCY")
            <<" hint..."<<std::endl;
        auto compileWithOptions=[&](bool forceFp16,bool applyQueueHints) {
            ov::AnyMap properties;
            properties.insert(ov::hint::performance_mode(mode));
            if(profileOps_)properties.insert(ov::enable_profiling(true));
            if(forceFp16&&!requireInt8)properties.insert(ov::hint::inference_precision(ov::element::f16));
            if(activeRequests_==2)properties.insert(ov::hint::num_requests(static_cast<uint32_t>(activeRequests_)));
            if(applyQueueHints){properties.insert(ov::intel_gpu::hint::queue_priority(gpuQueuePriority));properties.insert(ov::intel_gpu::hint::queue_throttle(gpuQueueThrottle));}
            compiled_=shared?core_.compile_model(model,*shared,properties):core_.compile_model(model,"GPU",properties);
        };
        bool queueHintsApplied=true;
        try {
            compileWithOptions(true,true);
            precisionName_="FP16 hint";
        } catch(const std::exception& first) {
            std::cout<<"[OpenVINO] FP16/queue hints rejected: "<<first.what()<<std::endl;
            try {
                compileWithOptions(true,false);
                precisionName_="FP16 hint";queueHintsApplied=false;
            } catch(const std::exception& second) {
                std::cout<<"[OpenVINO] FP16 hint rejected without queue properties: "<<second.what()<<std::endl;
                try {
                    compileWithOptions(false,true);
                    precisionName_="AUTO fallback";
                } catch(const std::exception& third) {
                    std::cout<<"[OpenVINO] Queue properties unavailable; retrying default GPU properties: "<<third.what()<<std::endl;
                    compileWithOptions(false,false);
                    precisionName_="AUTO fallback";queueHintsApplied=false;
                }
            }
        }
        if(!queueHintsApplied) {
            queuePriorityName_="runtime-default";
            queueThrottleName_="runtime-default";
        }
        if(requireInt8)precisionName_="calibrated INT8 graph (mixed precision)";
        requests_.reserve(static_cast<size_t>(activeRequests_));
        workers_.resize(static_cast<size_t>(activeRequests_));
        for(int i=0;i<activeRequests_;++i) {
            requests_.push_back(compiled_.create_infer_request());
            auto& request=requests_.back();
            if(request.get_input_tensor().get_element_type()!=inputType_)
                throw std::runtime_error("Compiled model input type does not match requested input precision");
            const auto compiledOutputShape=request.get_output_tensor().get_shape();
            if(compiledOutputShape.size()!=3 || compiledOutputShape[0]!=1 ||
               compiledOutputShape[1]!=static_cast<size_t>(outputRows_) || compiledOutputShape[2]!=6)
                throw std::runtime_error("Compiled output tensor does not match [1,N,6]");
            workers_[static_cast<size_t>(i)].hostInput=nativeInput_?request.get_input_tensor():ov::Tensor(inputType_,ov::Shape{1,3,static_cast<size_t>(inputSize_),static_cast<size_t>(inputSize_)});
            if(inputType_==ov::element::f16)
                workers_[static_cast<size_t>(i)].inputScratch.resize(static_cast<size_t>(inputSize_)*inputSize_*3);
            if(!nativeInput_)request.set_input_tensor(workers_[static_cast<size_t>(i)].hostInput);
            workers_[static_cast<size_t>(i)].outputFloat.resize(static_cast<size_t>(outputRows_)*6);
        }
        provider_="OpenVINO GPU "+std::string(activeRequests_==2?"THROUGHPUT":"LATENCY")+
            " ("+std::to_string(activeRequests_)+" req, "+precisionName_+
            ", queue="+queuePriorityName_+", throttle="+queueThrottleName_+", "+
            core_.get_property("GPU",ov::device::full_name)+")";
        provider_+=" [INPUT="+std::string(inputPrecisionName())+"]";
        provider_+=nativeInput_?" [NATIVE-HOST-TENSOR]":" [EXTERNAL-HOST-TENSOR]";
        provider_+=asyncMode_?" [ASYNC-CALLBACK]":" [SYNC]";
        if(sharedDevice)provider_+=" [D3D11-CONTEXT]";
        try {std::cout<<"[OpenVINO] Runtime recommended requests="<<compiled_.get_property(ov::optimal_number_of_infer_requests)<<std::endl;}catch(const std::exception& e){std::cout<<"[OpenVINO] Request recommendation unavailable: "<<e.what()<<std::endl;}
        for(int i=0;i<activeRequests_;++i) {
            auto input=requests_[static_cast<size_t>(i)].get_input_tensor();
            const size_t count=static_cast<size_t>(inputSize_)*inputSize_*3;
            if(inputType_==ov::element::f16)std::fill_n(input.data<ov::float16>(),count,ov::float16(0.0f));
            else std::fill_n(input.data<float>(),count,0.0f);
            for(int warm=0;warm<3;++warm)requests_[static_cast<size_t>(i)].infer();
        }
        std::cout<<"[OpenVINO] GPU model compiled; input="<<inputSize_<<"x"<<inputSize_
                 <<" output rows="<<outputRows_<<" precision="<<precisionName_<<std::endl;
    }

    ~OpenVinoDetector() {
        for(auto& worker:workers_)if(worker.d3dInteropQueue){
            clFinish(worker.d3dInteropQueue);
            clReleaseCommandQueue(worker.d3dInteropQueue);
            worker.d3dInteropQueue=nullptr;
        }
    }
    const std::string& provider() const { return provider_; }
    const std::string& preprocessPath() const { return preprocessPath_; }
    int inputSize() const { return inputSize_; }
    const char* inputPrecisionName() const { return inputType_==ov::element::f16?"FP16":"FP32"; }

    void prepareCpu(
        const std::vector<uint8_t>& bgra,int width,int height,YoloRunStats& stats,int workerId=0) {
        using clock=std::chrono::steady_clock;
        if(bgra.size()<static_cast<size_t>(width)*height*4||width<=0||height<=0)
            throw std::runtime_error("Invalid ROI for OpenVINO");
        if(workerId<0||workerId>=activeRequests_)
            throw std::runtime_error("OpenVINO worker ID out of range");
        // Each worker owns its own InferRequest, coordinate maps and output
        // conversion buffer. Concurrent workers never share mutable tensors.
        auto& worker=workers_[static_cast<size_t>(workerId)];
        auto& request=requests_[static_cast<size_t>(workerId)];
        if(worker.mapWidth!=width||worker.mapHeight!=height) {
            worker.xMap.resize(static_cast<size_t>(inputSize_));
            worker.yMap.resize(static_cast<size_t>(inputSize_));
            for(int i=0;i<inputSize_;++i) {
                worker.xMap[static_cast<size_t>(i)]=std::min(width-1,
                    static_cast<int>(static_cast<int64_t>(i)*width/inputSize_));
                worker.yMap[static_cast<size_t>(i)]=std::min(height-1,
                    static_cast<int>(static_cast<int64_t>(i)*height/inputSize_));
            }
            worker.mapWidth=width;worker.mapHeight=height;
        }
        worker.prepStart=clock::now();
        if(!nativeInput_&&(!reuseBindings_||worker.remoteBound)){request.set_input_tensor(worker.hostInput);worker.remoteBound=false;}
        auto input=worker.hostInput;
        float* dst=inputType_==ov::element::f16?worker.inputScratch.data():input.data<float>();
        preprocessBgraToNchw(
            bgra.data(),width,height,inputSize_,worker.xMap.data(),worker.yMap.data(),
            dst,stats.inputMean,stats.inputMax);
        if(inputType_==ov::element::f16) {
            auto* half=input.data<ov::float16>();
            for(size_t i=0;i<worker.inputScratch.size();++i)half[i]=ov::float16(dst[i]);
        }
        worker.inferStart=clock::now();
    }
    void bindRemote(int id,ID3D11Buffer* buffer) {
        auto& worker=workers_.at(static_cast<size_t>(id));
        auto context=compiled_.get_context().as<ov::intel_gpu::ocl::D3DContext>();
        worker.remoteInput=context.create_tensor(ov::element::f32,worker.hostInput.get_shape(),buffer);
        initializeD3D11Interop(id,buffer);
        auto& request=requests_.at(static_cast<size_t>(id));
        request.set_input_tensor(worker.remoteInput);
        auto bound=request.get_input_tensor().as<ov::intel_gpu::ocl::D3DBufferTensor>();
        auto expected=worker.remoteInput.as<ov::intel_gpu::ocl::D3DBufferTensor>();
        if(bound.get()!=expected.get())
            throw std::runtime_error("InferRequest did not retain the expected D3D11 RemoteTensor binding");
        worker.remoteBound=true;
        (void)synchronizeRemoteInput(id);
        request.infer();
        releaseRemoteBinding(id);
    }
    double synchronizeRemoteInput(int id) {
        using clock=std::chrono::steady_clock;
        auto& worker=workers_.at(static_cast<size_t>(id));
        if(!worker.d3dInteropQueue||!worker.acquireD3D11||!worker.releaseD3D11)
            throw std::runtime_error("D3D11/OpenCL interop synchronization is not initialized");
        auto remote=worker.remoteInput.as<ov::intel_gpu::ocl::D3DBufferTensor>();
        cl_mem mem=remote.get();
        const auto started=clock::now();
        cl_int status=worker.acquireD3D11(worker.d3dInteropQueue,1,&mem,0,nullptr,nullptr);
        if(status!=CL_SUCCESS)
            throw std::runtime_error("clEnqueueAcquireD3D11ObjectsKHR failed: "+std::to_string(status));
        status=worker.releaseD3D11(worker.d3dInteropQueue,1,&mem,0,nullptr,nullptr);
        if(status!=CL_SUCCESS){
            clFinish(worker.d3dInteropQueue);
            throw std::runtime_error("clEnqueueReleaseD3D11ObjectsKHR failed: "+std::to_string(status));
        }
        status=clFinish(worker.d3dInteropQueue);
        if(status!=CL_SUCCESS)
            throw std::runtime_error("OpenCL D3D11 interop synchronization clFinish failed: "+std::to_string(status));
        return std::chrono::duration<double,std::milli>(clock::now()-started).count();
    }
    void prepareRemote(int id,std::chrono::steady_clock::time_point start,YoloRunStats& stats) {
        auto& worker=workers_.at(id);worker.prepStart=start;
        // Always explicitly bind on the remote path after D3D11 completion.
        auto& request=requests_.at(static_cast<size_t>(id));
        request.set_input_tensor(worker.remoteInput);worker.remoteBound=true;
        auto bound=request.get_input_tensor().as<ov::intel_gpu::ocl::D3DBufferTensor>();
        auto expected=worker.remoteInput.as<ov::intel_gpu::ocl::D3DBufferTensor>();
        if(bound.get()!=expected.get())
            throw std::runtime_error("InferRequest remote input binding changed before dispatch");
        worker.inferStart=std::chrono::steady_clock::now();
        stats.inputMean=stats.inputMax=-1.0f; // No CPU readback solely for debug statistics.
    }
    std::vector<float> copyRemoteInput(int id,double* elapsedMs=nullptr) {
        using clock=std::chrono::steady_clock;
        const auto started=clock::now();
        auto& worker=workers_.at(id);
        const auto& remote=worker.remoteInput;
        if(remote.get_element_type()!=ov::element::f32||
           remote.get_shape()!=worker.hostInput.get_shape()||
           remote.get_size()!=worker.hostInput.get_size())
            throw std::runtime_error("Remote input tensor type/shape/size does not match the OpenVINO host input");
        ov::Tensor host(ov::element::f32,remote.get_shape());
        // RemoteTensor::copy_to is the supported device-to-host readback API.
        // This is called only for sampled diagnostics, never on normal frames.
        remote.copy_to(host);
        const auto* src=host.data<const float>();
        std::vector<float> values(src,src+host.get_size());
        if(elapsedMs)*elapsedMs=std::chrono::duration<double,std::milli>(clock::now()-started).count();
        return values;
    }
    std::vector<float> copyRemoteInputInterop(int id,double* elapsedMs=nullptr) {
        using clock=std::chrono::steady_clock;
        const auto started=clock::now();
        auto& worker=workers_.at(static_cast<size_t>(id));
        if(!worker.d3dInteropQueue||!worker.acquireD3D11||!worker.releaseD3D11)
            throw std::runtime_error("D3D11/OpenCL interop readback is not initialized");
        auto remote=worker.remoteInput.as<ov::intel_gpu::ocl::D3DBufferTensor>();
        cl_mem mem=remote.get();
        const size_t bytes=worker.hostInput.get_byte_size();
        if(bytes!=worker.clBufferBytes||bytes%sizeof(float)!=0)
            throw std::runtime_error("D3D11/OpenCL remote readback byte size is invalid");
        std::vector<float> values(bytes/sizeof(float));
        cl_int status=worker.acquireD3D11(worker.d3dInteropQueue,1,&mem,0,nullptr,nullptr);
        if(status!=CL_SUCCESS)
            throw std::runtime_error("Remote diagnostic clEnqueueAcquireD3D11ObjectsKHR failed: "+std::to_string(status));
        const cl_int readStatus=clEnqueueReadBuffer(worker.d3dInteropQueue,mem,CL_TRUE,0,bytes,
            values.data(),0,nullptr,nullptr);
        const cl_int releaseStatus=worker.releaseD3D11(worker.d3dInteropQueue,1,&mem,0,nullptr,nullptr);
        const cl_int finishStatus=clFinish(worker.d3dInteropQueue);
        if(readStatus!=CL_SUCCESS)
            throw std::runtime_error("Remote diagnostic clEnqueueReadBuffer failed: "+std::to_string(readStatus));
        if(releaseStatus!=CL_SUCCESS)
            throw std::runtime_error("Remote diagnostic clEnqueueReleaseD3D11ObjectsKHR failed: "+std::to_string(releaseStatus));
        if(finishStatus!=CL_SUCCESS)
            throw std::runtime_error("Remote diagnostic clFinish failed: "+std::to_string(finishStatus));
        if(elapsedMs)*elapsedMs=std::chrono::duration<double,std::milli>(clock::now()-started).count();
        return values;
    }
    bool remoteD3DResourceMatches(int id) const {return workers_.at(static_cast<size_t>(id)).d3dResourceIdentityMatch;}
    size_t remoteD3DBufferBytes(int id) const {return workers_.at(static_cast<size_t>(id)).d3dBufferBytes;}
    size_t remoteClBufferBytes(int id) const {return workers_.at(static_cast<size_t>(id)).clBufferBytes;}
    void runBoundRemote(int id){if(!workers_.at(id).remoteBound)throw std::runtime_error("Remote tensor not bound");requests_.at(id).infer();}
    void releaseRemoteBinding(int id){auto& worker=workers_.at(id);if(worker.remoteBound){requests_.at(id).set_input_tensor(worker.hostInput);worker.remoteBound=false;}}
    void submit(int id,std::function<void(std::exception_ptr)> cb) {
        auto& req=requests_.at(id);req.set_callback(std::move(cb));req.start_async();
    }
    void wait(int id){requests_.at(id).wait();}
    std::vector<float> copyOutput(int id) {
        auto out=requests_.at(id).get_output_tensor();
        const auto shape=out.get_shape();
        if(shape.size()!=3||shape[0]!=1||shape[1]<=0||shape[2]!=6)
            throw std::runtime_error("OpenVINO output snapshot expected [1,N,6]");
        const size_t count=shape[1]*shape[2];
        std::vector<float> values(count);
        const auto type=out.get_element_type();
        if(type==ov::element::f32){
            const auto* src=out.data<const float>();
            std::copy_n(src,count,values.data());
        }else if(type==ov::element::f16){
            const auto* src=out.data<const ov::float16>();
            for(size_t i=0;i<count;++i)values[i]=static_cast<float>(src[i]);
        }else{
            throw std::runtime_error("Unsupported OpenVINO output snapshot type");
        }
        return values;
    }
    std::vector<YoloDetection> infer(const std::vector<uint8_t>& bgra,int width,int height,YoloRunStats& stats,int id=0) {
        prepareCpu(bgra,width,height,stats,id);requests_.at(id).infer();return decode(id,stats,std::chrono::steady_clock::now());
    }
    std::vector<YoloDetection> decode(int id,YoloRunStats& stats,std::chrono::steady_clock::time_point completed) {
        using clock=std::chrono::steady_clock;
        auto& worker=workers_.at(id);auto& request=requests_.at(id);
        const auto t0=worker.prepStart,t1=worker.inferStart,t2=completed;
        const auto decodeStart=clock::now();
        const auto out=request.get_output_tensor();
        const auto type=out.get_element_type();
        const auto outShape=out.get_shape();
        if(outShape.size()!=3 || outShape[0]!=1 || outShape[1]<=0 || outShape[2]!=6)
            throw std::runtime_error("OpenVINO output tensor changed; expected [1,N,6].");
        const int count=static_cast<int>(outShape[1]);
        const float* values=nullptr;
        if(type==ov::element::f32) {
            values=out.data<const float>();
        } else if(type==ov::element::f16) {
            const auto* src=out.data<const ov::float16>();
            const size_t countValues=static_cast<size_t>(count)*6;
            if(worker.outputFloat.size()<countValues)worker.outputFloat.resize(countValues);
            for(size_t i=0;i<countValues;++i)
                worker.outputFloat[i]=static_cast<float>(src[i]);
            values=worker.outputFloat.data();
        } else {
            throw std::runtime_error("Unsupported OpenVINO output type");
        }
        std::vector<YoloDetection> detections;
        detections.reserve(32);
        float maxAbs=0.0f;
        float outputAbsMax=0.0f;
        stats.outputNonFiniteValues=0;
        stats.scoreNonZeroRows=0;
        stats.scoreMin=std::numeric_limits<float>::infinity();
        stats.scoreMax=-std::numeric_limits<float>::infinity();
        stats.outputHash=gpuDiagnosticHashFloats(std::vector<float>(values,values+static_cast<size_t>(count)*6));
        for(int i=0;i<count*6;++i) {
            const float v=values[i];
            if(std::isfinite(v))outputAbsMax=std::max(outputAbsMax,std::abs(v));
            else ++stats.outputNonFiniteValues;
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
        float topScore=-std::numeric_limits<float>::infinity();
        stats.finiteScoreRows=0;stats.aboveThresholdRows=0;
        stats.validClassRows=0;stats.validBoxRows=0;
        stats.bestCandidateIndex=-1;stats.bestCandidate.fill(0.0f);
        detections.reserve(32);
        // YOLO26 end-to-end export: each row is [x1,y1,x2,y2,score,class].
        // Count each rejection stage independently to diagnose zero detections.
        for(int i=0;i<count;++i) {
            const float* row=values+static_cast<size_t>(i)*6;
            const float score=row[4];
            if(!std::isfinite(score))continue;
            ++stats.finiteScoreRows;
            stats.scoreMin=(std::min)(stats.scoreMin,score);
            stats.scoreMax=(std::max)(stats.scoreMax,score);
            if(std::abs(score)>1.0e-7f)++stats.scoreNonZeroRows;
            if(score>topScore) {
                topScore=score;stats.bestCandidateIndex=i;
                std::copy_n(row,6,stats.bestCandidate.begin());
            }
            if(score<confidenceThreshold_)continue;
            ++stats.aboveThresholdRows;
            if(!std::isfinite(row[5])||row[5]<0||row[5]>10000)continue;
            ++stats.validClassRows;
            int cls=static_cast<int>(std::lround(row[5]));
            float x1=row[0]*coordinateScale*toCanonical;
            float y1=row[1]*coordinateScale*toCanonical;
            float x2=row[2]*coordinateScale*toCanonical;
            float y2=row[3]*coordinateScale*toCanonical;
            if(!std::isfinite(x1)||!std::isfinite(y1)||!std::isfinite(x2)||!std::isfinite(y2))continue;
            x1=std::clamp(x1,0.0f,416.0f);y1=std::clamp(y1,0.0f,416.0f);
            x2=std::clamp(x2,0.0f,416.0f);y2=std::clamp(y2,0.0f,416.0f);
            if(x2<=x1||y2<=y1)continue;
            ++stats.validBoxRows;
            detections.push_back({x1,y1,x2,y2,score,cls});
        }
        if(!std::isfinite(topScore))topScore=0.0f;
        if(!std::isfinite(stats.scoreMin))stats.scoreMin=0.0f;
        if(!std::isfinite(stats.scoreMax))stats.scoreMax=0.0f;

        const auto t3=clock::now();
        if(profileOps_){
            try{const auto profilingStart=clock::now();const auto info=request.get_profiling_info();double sum=0;size_t n=0;
                for(const auto& op:info)if(op.status==ov::ProfilingInfo::Status::EXECUTED){sum+=std::chrono::duration<double,std::milli>(op.real_time).count();++n;}
                if(n){stats.ovProfileSumMs=sum;stats.ovProfileNodes=static_cast<double>(n);}
                stats.ovProfileReadMs=std::chrono::duration<double,std::milli>(clock::now()-profilingStart).count();
            }catch(const std::exception&){/* unavailable profiling is reported as NA */}
        }
        stats.preprocessMs=std::chrono::duration<double,std::milli>(t1-t0).count();
        stats.inferenceMs=std::chrono::duration<double,std::milli>(t2-t1).count();
        stats.postprocessMs=std::chrono::duration<double,std::milli>(t3-decodeStart).count();
        stats.topScore=topScore;
        stats.detectionCount=static_cast<int>(detections.size());
        stats.modelInputSize=inputSize_;
        return detections;
    }
};