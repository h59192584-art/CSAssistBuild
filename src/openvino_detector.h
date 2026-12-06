#pragma once
#include "yolo_detector.h"
#include <openvino/openvino.hpp>
#include <openvino/core/preprocess/pre_post_process.hpp>
#include <openvino/runtime/properties.hpp>
#include <openvino/runtime/intel_gpu/properties.hpp>
#include <openvino/runtime/intel_gpu/remote_properties.hpp>
#include <openvino/op/fake_quantize.hpp>
#include <openvino/runtime/intel_gpu/ocl/dx.hpp>
#include <openvino/runtime/remote_tensor.hpp>
#include <d3d11.h>
#include <CL/cl_d3d11.h>
#include <memory>
#include <functional>
#include <limits>
#include <iostream>
#include <filesystem>
#include <string>
#include <stdexcept>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>
#include <array>
#include <cwchar>

// Native OpenVINO GPU backend. The input/output interface remains exactly the
// same as the ONNX model: FP32 NCHW input, [1,300,6] result. OpenVINO controls
// internal precision selection and kernels on Intel Arc graphics.
class OpenVinoDetector {
public:
    struct BridgeTimings {
        double acquireEnqueueMs=-1,copyEnqueueMs=-1,releaseEnqueueMs=-1,waitMs=-1,bindMs=-1;
    };
private:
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
        cl::Buffer bridgeBuffer;
        ov::RemoteTensor bridgeInput;
        cl_mem sharedMemory=nullptr;
        cl::CommandQueue bridgeQueue;
        bool bridgePoisoned=false;
        bool remoteBound=false;
        // PERF(#2): guards against a second acquire before the matching release.
        bool directAcquired=false;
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
    cl_context sharedClContext_=nullptr;
    cl_device_id sharedClDevice_=nullptr;
    bool interopInitialized_=false,bridgeFinishMode_=false,persistentBridgeBinding_=false;
    clEnqueueAcquireD3D11ObjectsKHR_fn acquireD3D11Objects_=nullptr;
    clEnqueueReleaseD3D11ObjectsKHR_fn releaseD3D11Objects_=nullptr;
    bool reuseBindings_=true,profileOps_=false;
    // PERF(#2): when enabled, the D3D11 UAV written by the preprocess shader is
    // bound directly as an OpenVINO RemoteTensor. The per-frame D3D11->OpenCL
    // bridge buffer, its 2 MB copy and the blocking clWaitForEvents disappear.
    bool directRemote_=false;
    // PERF(#2): true = the application acquires/releases the D3D11 buffer around
    // each inference; false = the GPU plugin owns the acquire/release pair.
    bool directExplicitAcquire_=true;
    int outputRows_=300;
    std::string precisionName_="AUTO";
    std::string queuePriorityName_="MEDIUM";
    std::string queueThrottleName_="MEDIUM";
    float confidenceThreshold_=0.25f; // V1.27.1 baseline; default target confidence is 0.35
    static std::string openClErrorText(cl_int error) {
        return "OpenCL error "+std::to_string(static_cast<int>(error));
    }
    void initializeD3D11Readback() {
        auto context=compiled_.get_context().as<ov::intel_gpu::ocl::ClContext>();
        sharedClContext_=context.get();
        if(!sharedClContext_)throw std::runtime_error("OpenVINO returned an empty shared OpenCL context");
        size_t devicesBytes=0;
        cl_int error=clGetContextInfo(sharedClContext_,CL_CONTEXT_DEVICES,0,nullptr,&devicesBytes);
        if(error!=CL_SUCCESS||devicesBytes<sizeof(cl_device_id)||devicesBytes%sizeof(cl_device_id)!=0)
            throw std::runtime_error("Cannot enumerate devices in the OpenVINO shared OpenCL context: "+openClErrorText(error));
        std::vector<cl_device_id> devices(devicesBytes/sizeof(cl_device_id));
        error=clGetContextInfo(sharedClContext_,CL_CONTEXT_DEVICES,devicesBytes,devices.data(),nullptr);
        if(error!=CL_SUCCESS||devices.empty())
            throw std::runtime_error("Cannot read devices from the OpenVINO shared OpenCL context: "+openClErrorText(error));
        sharedClDevice_=devices.front();
        cl_platform_id platform=nullptr;
        error=clGetDeviceInfo(sharedClDevice_,CL_DEVICE_PLATFORM,sizeof(platform),&platform,nullptr);
        if(error!=CL_SUCCESS||!platform)
            throw std::runtime_error("Cannot resolve the OpenCL platform for D3D11 interop: "+openClErrorText(error));
        size_t extensionBytes=0;
        error=clGetDeviceInfo(sharedClDevice_,CL_DEVICE_EXTENSIONS,0,nullptr,&extensionBytes);
        if(error!=CL_SUCCESS||extensionBytes==0)
            throw std::runtime_error("Cannot query OpenCL device extensions: "+openClErrorText(error));
        std::string extensions(extensionBytes,'\0');
        error=clGetDeviceInfo(sharedClDevice_,CL_DEVICE_EXTENSIONS,extensionBytes,extensions.data(),nullptr);
        if(error!=CL_SUCCESS)
            throw std::runtime_error("Cannot read OpenCL device extensions: "+openClErrorText(error));
        bool hasD3D11Sharing=extensions.find("cl_khr_d3d11_sharing")!=std::string::npos;
        if(!hasD3D11Sharing) {
            size_t platformExtensionBytes=0;
            error=clGetPlatformInfo(platform,CL_PLATFORM_EXTENSIONS,0,nullptr,&platformExtensionBytes);
            if(error==CL_SUCCESS&&platformExtensionBytes>0) {
                std::string platformExtensions(platformExtensionBytes,'\0');
                error=clGetPlatformInfo(platform,CL_PLATFORM_EXTENSIONS,platformExtensionBytes,
                    platformExtensions.data(),nullptr);
                hasD3D11Sharing=error==CL_SUCCESS&&
                    platformExtensions.find("cl_khr_d3d11_sharing")!=std::string::npos;
            }
        }
        if(!hasD3D11Sharing)
            throw std::runtime_error("The OpenVINO GPU platform/device does not expose cl_khr_d3d11_sharing");
        acquireD3D11Objects_=reinterpret_cast<clEnqueueAcquireD3D11ObjectsKHR_fn>(
            clGetExtensionFunctionAddressForPlatform(platform,"clEnqueueAcquireD3D11ObjectsKHR"));
        releaseD3D11Objects_=reinterpret_cast<clEnqueueReleaseD3D11ObjectsKHR_fn>(
            clGetExtensionFunctionAddressForPlatform(platform,"clEnqueueReleaseD3D11ObjectsKHR"));
        if(!acquireD3D11Objects_||!releaseD3D11Objects_)
            throw std::runtime_error("OpenCL D3D11 acquire/release entry points are unavailable");
        wchar_t mode[16]{};
        const DWORD modeLength=GetEnvironmentVariableW(L"CSASSIST_GPU_BRIDGE_SYNC",mode,16);
        bridgeFinishMode_=modeLength>0&&modeLength<16&&_wcsicmp(mode,L"finish")==0;
        interopInitialized_=true;
        char deviceName[256]{};
        clGetDeviceInfo(sharedClDevice_,CL_DEVICE_NAME,sizeof(deviceName),deviceName,nullptr);
        std::cout<<"[GPU-INPUT] Explicit OpenCL/D3D11 interop readback enabled | Device="<<deviceName<<std::endl;
    }
    static bool sameD3D11Identity(ID3D11Resource* imported,ID3D11Buffer* expected) {
        if(!imported||!expected)return false;
        IUnknown* importedIdentity=nullptr;
        IUnknown* expectedIdentity=nullptr;
        const HRESULT importedHr=imported->QueryInterface(__uuidof(IUnknown),reinterpret_cast<void**>(&importedIdentity));
        const HRESULT expectedHr=expected->QueryInterface(__uuidof(IUnknown),reinterpret_cast<void**>(&expectedIdentity));
        const bool same=SUCCEEDED(importedHr)&&SUCCEEDED(expectedHr)&&importedIdentity==expectedIdentity;
        if(importedIdentity)importedIdentity->Release();
        if(expectedIdentity)expectedIdentity->Release();
        return same;
    }
public:
    ~OpenVinoDetector() = default;
    void setPersistentBridgeBinding(bool enabled) noexcept {persistentBridgeBinding_=enabled;}
    const char* bridgeBindingMode() const noexcept {return directRemote_?"DIRECT_D3D11":(persistentBridgeBinding_?"PERSISTENT":"PER_FRAME");}
    const char* bridgeSyncMode() const noexcept {return bridgeFinishMode_?"FINISH":"RELEASE_EVENT";}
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
            // NOTE(实测): OpenVINO GPU 插件在部分版本会拒绝显式 num_requests
            // （"Invalid value for property PERFORMANCE_HINT_NUM_REQUESTS"），
            // 一旦拒绝会让下面整条回退链全部失败、GPU 后端直接初始化失败。
            // 因此恢复 3.1.12 的行为：只有 2 请求时下发，1 请求交给插件自己决定
            //（实测 OPTIMAL_NUMBER_OF_INFER_REQUESTS = 1）。
            if(activeRequests_==2)properties.insert(ov::hint::num_requests(static_cast<uint32_t>(activeRequests_)));
            // PERF(OV #3): optional execution hint, opt-in only so the default
            // behaviour is unchanged. CSASSIST_OV_EXECUTION_MODE=performance|accuracy
            {
                char executionMode[32]{};
                const DWORD executionLength=GetEnvironmentVariableA("CSASSIST_OV_EXECUTION_MODE",executionMode,32);
                if(executionLength>0&&executionLength<32) {
                    const std::string requested(executionMode);
                    if(requested=="performance")
                        properties.insert(ov::hint::execution_mode(ov::hint::ExecutionMode::PERFORMANCE));
                    else if(requested=="accuracy")
                        properties.insert(ov::hint::execution_mode(ov::hint::ExecutionMode::ACCURACY));
                }
            }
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
    // Explicit GPU-only resource handoff; each request owns its destination.
    // Keep the producer/consumer ownership boundary intact. Each request has
    // a private in-order queue. The normal path waits for its release event,
    // not for every command submitted to a shared queue.
    void transferRemoteInput(int id,BridgeTimings* timing=nullptr) {
        using clock=std::chrono::steady_clock;
        const auto elapsed=[](clock::time_point t){return std::chrono::duration<double,std::milli>(clock::now()-t).count();};
        auto& w=workers_.at(id);
        cl_mem src=w.sharedMemory,dst=w.bridgeBuffer();
        cl_command_queue queue=w.bridgeQueue();
        if(!src||!dst||!queue||w.bridgePoisoned)throw std::runtime_error("GPU bridge unavailable or quarantined");
        const size_t bytes=w.hostInput.get_byte_size();
        // In-order queue: copy follows acquire, and release follows copy.
        auto t=clock::now();
        const cl_int acquired=acquireD3D11Objects_(queue,1,&src,0,nullptr,nullptr);
        if(timing)timing->acquireEnqueueMs=elapsed(t);
        if(acquired!=CL_SUCCESS){
            w.bridgePoisoned=true;
            throw std::runtime_error("GPU bridge acquire: "+openClErrorText(acquired));
        }
        t=clock::now();
        const cl_int copied=clEnqueueCopyBuffer(queue,src,dst,0,0,bytes,0,nullptr,nullptr);
        if(timing)timing->copyEnqueueMs=elapsed(t);
        // Release even when copy enqueue fails. If release cannot be enqueued,
        // drain and attempt recovery once; never reuse the slot on an error.
        cl_event releaseEvent=nullptr;
        t=clock::now();
        const cl_int released=releaseD3D11Objects_(queue,1,&src,0,nullptr,&releaseEvent);
        if(timing)timing->releaseEnqueueMs=elapsed(t);
        cl::Event completion(releaseEvent,false);
        t=clock::now();
        cl_int waited=CL_INVALID_EVENT,execution=CL_INVALID_EVENT,queryStatus=CL_INVALID_EVENT;
        if(released==CL_SUCCESS&&releaseEvent){
            waited=bridgeFinishMode_?clFinish(queue):clWaitForEvents(1,&releaseEvent);
            if(waited==CL_SUCCESS)
                queryStatus=clGetEventInfo(releaseEvent,CL_EVENT_COMMAND_EXECUTION_STATUS,sizeof(execution),&execution,nullptr);
        }
        if(timing)timing->waitMs=elapsed(t);
        if(copied!=CL_SUCCESS||released!=CL_SUCCESS||waited!=CL_SUCCESS||queryStatus!=CL_SUCCESS||execution!=CL_COMPLETE){
            w.bridgePoisoned=true;
            // Exceptional cleanup only. A successful release enqueue must not
            // be repeated, even if its completion status was not established.
            const cl_int drain=clFinish(queue);
            cl_int recovery=CL_SUCCESS;
            if(released!=CL_SUCCESS&&drain==CL_SUCCESS){
                recovery=releaseD3D11Objects_(queue,1,&src,0,nullptr,nullptr);
                if(recovery==CL_SUCCESS)recovery=clFinish(queue);
            }
            throw std::runtime_error("GPU bridge copy/release/wait/event/query/drain/recovery: "+
                std::to_string(copied)+"/"+std::to_string(released)+"/"+std::to_string(waited)+"/"+
                std::to_string(execution)+"/"+std::to_string(queryStatus)+"/"+
                std::to_string(drain)+"/"+std::to_string(recovery));
        }
    }
    uint64_t bindRemote(int id,ID3D11Buffer* buffer,const std::vector<float>& expectedInput,std::vector<float>* referenceOutput=nullptr) {
        if(!buffer)throw std::runtime_error("Empty D3D11 input buffer");
        auto& w=workers_.at(id);
        if(!interopInitialized_)initializeD3D11Readback();
        auto context=compiled_.get_context().as<ov::intel_gpu::ocl::D3DContext>();
        w.remoteInput=context.create_tensor(ov::element::f32,w.hostInput.get_shape(),buffer);
        auto importedTensor=w.remoteInput.as<ov::intel_gpu::ocl::D3DBufferTensor>();
        w.sharedMemory=importedTensor.get();
        if(!w.sharedMemory)throw std::runtime_error("GPU bridge imported memory empty");
        const size_t bytes=w.hostInput.get_size()*sizeof(float);
        size_t actual=0;
        cl_int error=clGetMemObjectInfo(w.sharedMemory,CL_MEM_SIZE,sizeof(actual),&actual,nullptr);
        if(error!=CL_SUCCESS||actual!=bytes)throw std::runtime_error("GPU bridge source size mismatch");
        ID3D11Resource* imported=nullptr;
        error=clGetMemObjectInfo(w.sharedMemory,CL_MEM_D3D11_RESOURCE_KHR,sizeof(imported),&imported,nullptr);
        if(error!=CL_SUCCESS||!sameD3D11Identity(imported,buffer))throw std::runtime_error("GPU bridge resource identity mismatch");
        cl_mem allocation=clCreateBuffer(sharedClContext_,CL_MEM_READ_WRITE,bytes,nullptr,&error);
        if(error!=CL_SUCCESS||!allocation)throw std::runtime_error("GPU bridge allocation: "+openClErrorText(error));
        w.bridgeBuffer=cl::Buffer(allocation,false);
        cl_command_queue queue=clCreateCommandQueue(sharedClContext_,sharedClDevice_,0,&error);
        if(error!=CL_SUCCESS||!queue)throw std::runtime_error("GPU bridge request queue: "+openClErrorText(error));
        w.bridgeQueue=cl::CommandQueue(queue,false);
        auto clContext=compiled_.get_context().as<ov::intel_gpu::ocl::ClContext>();
        w.bridgeInput=clContext.create_tensor(ov::element::f32,w.hostInput.get_shape(),allocation);
        return validateRemoteInput(id,expectedInput,referenceOutput);
    }
    uint64_t validateRemoteInput(int id,const std::vector<float>& expectedInput,std::vector<float>* referenceOutput=nullptr) {
        auto& w=workers_.at(id);auto& request=requests_.at(id);
        if(expectedInput.size()!=w.hostInput.get_size())throw std::runtime_error("GPU bridge reference size mismatch");
        try {
            YoloRunStats stats;
            prepareRemote(id,std::chrono::steady_clock::now(),stats);
            request.infer();
            const auto remoteOutput=copyOutput(id);
            double readbackMs=-1.0;
            const auto input=copyRemoteInput(id,nullptr,&readbackMs);
            const auto check=compareGpuRemoteTensorInput(input,expectedInput,readbackMs);
            if(!check.valid||!check.matches)throw std::runtime_error("GPU bridge input mismatch: "+check.error+" max="+std::to_string(check.maxAbsDiff));
            releaseRemoteBinding(id);
            std::copy(input.begin(),input.end(),w.hostInput.data<float>());
            request.infer();
            const auto hostOutput=copyOutput(id);
            const auto comparison=compareGpuRemoteAndHostOutputs(remoteOutput,hostOutput);
            if(!comparison.valid||!comparison.matches)throw std::runtime_error("GPU bridge output mismatch: "+comparison.error+" max="+std::to_string(comparison.maxAbsDiff));
            std::cout<<"[GPU-INPUT] GPU bridge startup pattern passed | slot="<<id<<" | input_hash="<<std::hex<<check.remoteHash<<" | output_hash="<<comparison.remoteHash<<std::dec<<std::endl;
            if(referenceOutput)*referenceOutput=hostOutput;
            return comparison.remoteHash;
        }catch(...){releaseRemoteBinding(id);throw;}
    }
    // Startup-only consecutive inference validation without input readback or rebinding.
    void validatePersistentFrame(int id,const std::vector<float>& referenceOutput,bool callbackExecution) {
        if(!persistentBridgeBinding_||referenceOutput.empty())throw std::runtime_error("Persistent binding validation not initialized");
        YoloRunStats stats;
        prepareRemote(id,std::chrono::steady_clock::now(),stats);
        auto& request=requests_.at(id);
        if(callbackExecution){request.start_async();request.wait();}
        else request.infer();
        const auto comparison=compareGpuRemoteAndHostOutputs(copyOutput(id),referenceOutput);
        if(!comparison.valid||!comparison.matches)
            throw std::runtime_error("Persistent bridge output mismatch: "+comparison.error+" max="+std::to_string(comparison.maxAbsDiff));
    }
    void completeRemoteFrame(int id){
        if(directRemote_){if(directExplicitAcquire_){try{directRelease(id);}catch(const std::exception& e){std::cerr<<"[GPU-INPUT] "<<e.what()<<std::endl;}}return;}
        if(!persistentBridgeBinding_)releaseRemoteBinding(id);
    }
    // PERF(#2) entry points -------------------------------------------------
    void enableDirectRemote() {if(!workers_.empty()&&workers_.front().remoteInput)directRemote_=true;}
    void disableDirectRemote() noexcept {directRemote_=false;}
    bool directRemoteEnabled() const noexcept {return directRemote_;}
    // OpenCL/D3D11 sharing contract. Two variants exist in the wild: some GPU
    // plugin builds acquire the imported D3D11 buffer themselves, others expect
    // the application to acquire it. Startup tries EXPLICIT first, then PLUGIN,
    // and falls back to the bridge copy path if both fail.
    void setDirectAcquireMode(bool explicitAcquire) noexcept {directExplicitAcquire_=explicitAcquire;}
    const char* directAcquireMode() const noexcept {return directExplicitAcquire_?"EXPLICIT":"PLUGIN";}
    void directAcquire(int id) {
        if(!directExplicitAcquire_)return;
        auto& w=workers_.at(id);
        cl_command_queue queue=w.bridgeQueue();
        if(!acquireD3D11Objects_||!w.sharedMemory||!queue)
            throw std::runtime_error("direct interop is unavailable");
        if(w.directAcquired){directRelease(id);}
        cl_event acquired=nullptr;
        const cl_int status=acquireD3D11Objects_(queue,1,&w.sharedMemory,0,nullptr,&acquired);
        if(status!=CL_SUCCESS)throw std::runtime_error("Direct RemoteTensor acquire failed: "+openClErrorText(status));
        const cl_int waited=clWaitForEvents(1,&acquired);
        if(acquired)clReleaseEvent(acquired);
        if(waited!=CL_SUCCESS)throw std::runtime_error("Direct RemoteTensor acquire wait failed: "+openClErrorText(waited));
        w.directAcquired=true;
    }
    void directRelease(int id) {
        if(!directExplicitAcquire_)return;
        auto& w=workers_.at(id);
        cl_command_queue queue=w.bridgeQueue();
        if(!releaseD3D11Objects_||!w.sharedMemory||!queue)return;
        if(!w.directAcquired)return;
        cl_event released=nullptr;
        const cl_int status=releaseD3D11Objects_(queue,1,&w.sharedMemory,0,nullptr,&released);
        if(status!=CL_SUCCESS)throw std::runtime_error("Direct RemoteTensor release failed: "+openClErrorText(status));
        const cl_int waited=clWaitForEvents(1,&released);
        if(released)clReleaseEvent(released);
        if(waited!=CL_SUCCESS)throw std::runtime_error("Direct RemoteTensor release wait failed: "+openClErrorText(waited));
        w.directAcquired=false;
    }
    // Startup-only proof: inferring straight from the D3D11 shader buffer must
    // produce the same output tensor as feeding those exact values as a host
    // tensor. Any mismatch throws and the caller falls back to the bridge path.
    void validateDirectRemote(int id,const std::vector<float>& expectedInput) {
        auto& w=workers_.at(id);auto& request=requests_.at(id);
        if(!w.remoteInput)throw std::runtime_error("Direct RemoteTensor is not available");
        if(expectedInput.size()!=w.hostInput.get_size())
            throw std::runtime_error("Direct RemoteTensor reference size mismatch");
        try {
            directAcquire(id);
            request.set_input_tensor(w.remoteInput);
            w.remoteBound=true;
            request.infer();
            const auto remoteOutput=copyOutput(id);
            try{directRelease(id);}catch(const std::exception& releaseError){std::cerr<<"[GPU-INPUT] "<<releaseError.what()<<std::endl;}
            request.set_input_tensor(w.hostInput);
            w.remoteBound=false;
            std::copy(expectedInput.begin(),expectedInput.end(),w.hostInput.data<float>());
            request.infer();
            const auto hostOutput=copyOutput(id);
            const auto comparison=compareGpuRemoteAndHostOutputs(remoteOutput,hostOutput);
            if(!comparison.valid||!comparison.matches)
                throw std::runtime_error("Direct RemoteTensor output mismatch: "+comparison.error+
                    " max="+std::to_string(comparison.maxAbsDiff));
            std::cout<<"[GPU-INPUT] Direct D3D11 RemoteTensor passed same-input inference validation | slot="
                     <<id<<" | acquire="<<directAcquireMode()
                     <<" | output_hash="<<std::hex<<comparison.remoteHash<<std::dec<<std::endl;
        } catch(...) {
            try{directRelease(id);}catch(...){}
            request.set_input_tensor(w.hostInput);
            w.remoteBound=false;
            throw;
        }
    }
    // Per-frame direct submission: no bridge buffer and no pixel copy. When the
    // plugin does not acquire the D3D11 buffer itself, an explicit acquire /
    // release pair (metadata only) keeps the sharing contract valid.
    void prepareRemoteDirect(int id,std::chrono::steady_clock::time_point start,YoloRunStats& stats) {
        auto& w=workers_.at(id);
        if(!w.remoteInput)throw std::runtime_error("Direct RemoteTensor is not available");
        w.prepStart=start;
        directAcquire(id);
        if(!w.remoteBound){requests_.at(id).set_input_tensor(w.remoteInput);w.remoteBound=true;}
        w.inferStart=std::chrono::steady_clock::now();
        stats.inputMean=stats.inputMax=-1.0f;
    }
    void prepareRemote(int id,std::chrono::steady_clock::time_point start,YoloRunStats& stats,BridgeTimings* timing=nullptr) {
        auto& w=workers_.at(id);w.prepStart=start;
        transferRemoteInput(id,timing);
        const auto bindStart=std::chrono::steady_clock::now();
        if(!persistentBridgeBinding_||!w.remoteBound){requests_.at(id).set_input_tensor(w.bridgeInput);w.remoteBound=true;}
        w.inferStart=std::chrono::steady_clock::now();
        if(timing)timing->bindMs=std::chrono::duration<double,std::milli>(w.inferStart-bindStart).count();
        stats.inputMean=stats.inputMax=-1.0f;
    }
    std::vector<float> copyRemoteInput(int id,ID3D11Buffer* expectedBuffer=nullptr,double* elapsedMs=nullptr) {
        using clock=std::chrono::steady_clock;const auto started=clock::now();auto& w=workers_.at(id);
        if(expectedBuffer){
            ID3D11Resource* imported=nullptr;
            const cl_int status=clGetMemObjectInfo(w.sharedMemory,CL_MEM_D3D11_RESOURCE_KHR,sizeof(imported),&imported,nullptr);
            if(status!=CL_SUCCESS||!sameD3D11Identity(imported,expectedBuffer))throw std::runtime_error("GPU bridge source identity mismatch");
        }
        std::vector<float> values(w.hostInput.get_size());
        const cl_int error=clEnqueueReadBuffer(w.bridgeQueue(),w.bridgeBuffer(),CL_TRUE,0,values.size()*sizeof(float),values.data(),0,nullptr,nullptr);
        if(error!=CL_SUCCESS)throw std::runtime_error("GPU bridge readback: "+openClErrorText(error));
        if(elapsedMs)*elapsedMs=std::chrono::duration<double,std::milli>(clock::now()-started).count();
        return values;
    }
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
        // PERF(#1): hash the live output tensor in place; the previous form
        // allocated a 1800-float temporary vector on every inference frame.
        stats.outputHash=gpuDiagnosticHashFloats(values,static_cast<size_t>(count)*6);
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