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
#include <dxgi.h>
#include <cstdint>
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
        int remoteBoundSlot=-1;
        std::chrono::steady_clock::time_point prepStart{},inferStart{};
        int mapWidth=0,mapHeight=0;
    };
    std::vector<WorkerState> workers_;
    std::vector<ov::RemoteTensor> remoteInputs_;
    std::vector<ID3D11Buffer*> remoteBuffers_;
    cl::CommandQueue diagnosticQueue_;
    ID3D11Device* sharedD3DDevice_=nullptr;
    bool adapterLuidMatched_=false;
    std::string matchedGpuDevice_;
    std::string provider_="OpenVINO uninitialized";
    std::string preprocessPath_=preprocessBackendName();
    int activeRequests_=1;
    int activeInflight_=1;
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
    int outputRows_=300;
    std::string precisionName_="AUTO";
    std::string queuePriorityName_="MEDIUM";
    std::string queueThrottleName_="MEDIUM";
    float confidenceThreshold_=0.25f; // V1.27.1 baseline; default target confidence is 0.35
    static std::string openClErrorText(cl_int error) {
        return "OpenCL error "+std::to_string(static_cast<int>(error));
    }
    void validateAdapterLuid(ID3D11Device* device,const std::vector<std::string>& available) {
        if(!device)throw std::runtime_error("DXGI adapter validation received an empty D3D11 device");
        IDXGIDevice* dxgi=nullptr;
        HRESULT hr=device->QueryInterface(__uuidof(IDXGIDevice),reinterpret_cast<void**>(&dxgi));
        if(FAILED(hr)||!dxgi)throw std::runtime_error("Cannot query IDXGIDevice for adapter identity");
        IDXGIAdapter* adapter=nullptr;
        hr=dxgi->GetAdapter(&adapter);
        dxgi->Release();
        if(FAILED(hr)||!adapter)throw std::runtime_error("Cannot resolve the DXGI adapter for the capture device");
        DXGI_ADAPTER_DESC desc{};
        hr=adapter->GetDesc(&desc);
        adapter->Release();
        if(FAILED(hr))throw std::runtime_error("Cannot read the DXGI adapter LUID");
        const auto* dxgiBytes=reinterpret_cast<const uint8_t*>(&desc.AdapterLuid);
        bool propertyExposed=false;
        for(const auto& name:available){
            if(name!="GPU"&&name.rfind("GPU.",0)!=0)continue;
            try{
                const auto luid=core_.get_property(name,ov::device::luid);
                propertyExposed=true;
                if(std::equal(luid.luid.begin(),luid.luid.end(),dxgiBytes)){
                    adapterLuidMatched_=true;matchedGpuDevice_=name;break;
                }
            }catch(const std::exception&){/* DEVICE_LUID may be unavailable on older plugin/driver. */}
        }
        if(propertyExposed&&!adapterLuidMatched_)
            throw std::runtime_error("DXGI capture adapter LUID does not match any OpenVINO GPU device");
        std::cout<<"[GPU-DEVICE] DXGI LUID="<<std::hex
                 <<static_cast<unsigned>(desc.AdapterLuid.HighPart)<<":"
                 <<desc.AdapterLuid.LowPart<<std::dec
                 <<" | OpenVINO GPU="<<(adapterLuidMatched_?matchedGpuDevice_:"LUID_UNAVAILABLE_PENDING_CL_ASSOCIATION")
                 <<std::endl;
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
        if(!adapterLuidMatched_){
            auto getD3DDevices=reinterpret_cast<clGetDeviceIDsFromD3D11KHR_fn>(
                clGetExtensionFunctionAddressForPlatform(platform,"clGetDeviceIDsFromD3D11KHR"));
            if(!getD3DDevices||!sharedD3DDevice_)
                throw std::runtime_error("GPU identity ambiguous: neither ov::device::luid nor clGetDeviceIDsFromD3D11KHR is available");
            cl_uint count=0;
            error=getD3DDevices(platform,CL_D3D11_DEVICE_KHR,sharedD3DDevice_,CL_PREFERRED_DEVICES_FOR_D3D11_KHR,0,nullptr,&count);
            if(error!=CL_SUCCESS||count==0)throw std::runtime_error("OpenCL cannot enumerate the selected D3D11 adapter");
            std::vector<cl_device_id> associated(count);
            error=getD3DDevices(platform,CL_D3D11_DEVICE_KHR,sharedD3DDevice_,CL_PREFERRED_DEVICES_FOR_D3D11_KHR,count,associated.data(),nullptr);
            if(error!=CL_SUCCESS||std::find(associated.begin(),associated.end(),sharedClDevice_)==associated.end())
                throw std::runtime_error("OpenVINO shared OpenCL context does not match the selected DXGI/D3D11 adapter");
            std::cout<<"[GPU-DEVICE] clGetDeviceIDsFromD3D11KHR association verified"<<std::endl;
        }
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
        cl_int queueError=CL_SUCCESS;
        cl_command_queue queue=clCreateCommandQueue(sharedClContext_,sharedClDevice_,0,&queueError);
        if(queueError!=CL_SUCCESS||!queue)throw std::runtime_error("Cannot create diagnostic-only OpenCL queue: "+openClErrorText(queueError));
        diagnosticQueue_=cl::CommandQueue(queue,false);
        wchar_t mode[16]{};
        const DWORD modeLength=GetEnvironmentVariableW(L"CSASSIST_GPU_BRIDGE_SYNC",mode,16);
        bridgeFinishMode_=modeLength>0&&modeLength<16&&_wcsicmp(mode,L"finish")==0;
        interopInitialized_=true;
        char deviceName[256]{},deviceVersion[256]{},driverVersion[256]{},vendorName[256]{};
        clGetDeviceInfo(sharedClDevice_,CL_DEVICE_NAME,sizeof(deviceName),deviceName,nullptr);
        clGetDeviceInfo(sharedClDevice_,CL_DEVICE_VERSION,sizeof(deviceVersion),deviceVersion,nullptr);
        clGetDeviceInfo(sharedClDevice_,CL_DRIVER_VERSION,sizeof(driverVersion),driverVersion,nullptr);
        clGetDeviceInfo(sharedClDevice_,CL_DEVICE_VENDOR,sizeof(vendorName),vendorName,nullptr);
        std::cout<<"[GPU-INPUT] OpenCL device="<<deviceName
                 <<" | Vendor="<<vendorName
                 <<" | DeviceVersion="<<deviceVersion
                 <<" | DriverVersion="<<driverVersion<<std::endl;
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
    void setInflightRequests(int count) noexcept {activeInflight_=std::clamp(count,1,2);}
    const char* bridgeBindingMode() const noexcept {return "DIRECT_PER_SLOT_REMOTE_TENSOR";}
    const char* bridgeSyncMode() const noexcept {return "OPENVINO_PLUGIN_OWNED";}
    void initialize(const std::filesystem::path& modelPath,int requestedWorkers=1,
        const std::string& queuePriority="medium",const std::string& queueThrottle="medium",bool asyncMode=false,ID3D11Device* sharedDevice=nullptr,bool requireInt8=false,const std::string& inputPrecision="fp32",bool nativeInput=false,bool reuseBindings=true,bool profileOps=false) {
        reuseBindings_=reuseBindings;profileOps_=profileOps;
        nativeInput_=nativeInput;
        if(nativeInput_&&sharedDevice)throw std::runtime_error("Native host input experiment does not support remote buffers");
        asyncMode_=asyncMode;
        activeRequests_=std::clamp(requestedWorkers,1,2);
        sharedD3DDevice_=sharedDevice;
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
        if(sharedDevice)validateAdapterLuid(sharedDevice,available);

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
        const auto mode=activeInflight_>=2
            ?ov::hint::PerformanceMode::THROUGHPUT
            :ov::hint::PerformanceMode::LATENCY;
        std::cout<<"[OpenVINO] Compiling GPU model with "<<activeRequests_
            <<" request(s), "<<activeInflight_<<" in-flight, "<<(activeInflight_>=2?"THROUGHPUT":"LATENCY")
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
        provider_="OpenVINO GPU "+std::string(activeInflight_>=2?"THROUGHPUT":"LATENCY")+
            " ("+std::to_string(activeRequests_)+" req, "+std::to_string(activeInflight_)+" in-flight, "+precisionName_+
            ", queue="+queuePriorityName_+", throttle="+queueThrottleName_+", "+
            core_.get_property("GPU",ov::device::full_name)+")";
        provider_+=" [INPUT="+std::string(inputPrecisionName())+"]";
        provider_+=nativeInput_?" [NATIVE-HOST-TENSOR]":" [EXTERNAL-HOST-TENSOR]";
        provider_+=asyncMode_?" [ASYNC-CALLBACK]":" [SYNC]";
        if(sharedDevice){provider_+=" [D3D11-CONTEXT]";remoteInputs_.resize(3);remoteBuffers_.resize(3,nullptr);}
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
        if(!nativeInput_&&(!reuseBindings_||worker.remoteBoundSlot>=0)){request.set_input_tensor(worker.hostInput);worker.remoteBoundSlot=-1;}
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
    // Each D3D11 typed input buffer is wrapped once as an OpenVINO RemoteTensor.
    // The production path performs no app-owned CL allocation or per-frame copy.
    uint64_t bindRemoteSlot(int slotId,ID3D11Buffer* buffer,
        const std::vector<float>& expectedInput,std::vector<float>* referenceOutput=nullptr) {
        if(!buffer)throw std::runtime_error("Empty D3D11 input buffer");
        if(slotId<0||static_cast<size_t>(slotId)>=remoteInputs_.size())
            throw std::runtime_error("Remote input slot out of range");
        if(!interopInitialized_)initializeD3D11Readback();
        auto context=compiled_.get_context().as<ov::intel_gpu::ocl::D3DContext>();
        auto remote=context.create_tensor(ov::element::f32,workers_.front().hostInput.get_shape(),buffer);
        auto imported=remote.as<ov::intel_gpu::ocl::D3DBufferTensor>();
        cl_mem memory=imported.get();
        if(!memory)throw std::runtime_error("OpenVINO D3D11 RemoteTensor returned empty imported memory");
        const size_t bytes=workers_.front().hostInput.get_size()*sizeof(float);
        size_t actual=0;
        cl_int error=clGetMemObjectInfo(memory,CL_MEM_SIZE,sizeof(actual),&actual,nullptr);
        if(error!=CL_SUCCESS||actual!=bytes)throw std::runtime_error("D3D11 RemoteTensor byte size mismatch");
        ID3D11Resource* importedResource=nullptr;
        error=clGetMemObjectInfo(memory,CL_MEM_D3D11_RESOURCE_KHR,sizeof(importedResource),&importedResource,nullptr);
        if(error!=CL_SUCCESS||!sameD3D11Identity(importedResource,buffer))
            throw std::runtime_error("D3D11 RemoteTensor resource identity mismatch");
        D3D11_BUFFER_DESC bufferDesc{};buffer->GetDesc(&bufferDesc);
        cl_mem_object_type memoryType=0;cl_mem_flags memoryFlags=0;
        (void)clGetMemObjectInfo(memory,CL_MEM_TYPE,sizeof(memoryType),&memoryType,nullptr);
        (void)clGetMemObjectInfo(memory,CL_MEM_FLAGS,sizeof(memoryFlags),&memoryFlags,nullptr);
        std::cout<<"[GPU-INPUT] Slot="<<slotId
                 <<" | D3D11Bytes="<<bufferDesc.ByteWidth
                 <<" | Usage="<<static_cast<unsigned>(bufferDesc.Usage)
                 <<" | BindFlags=0x"<<std::hex<<bufferDesc.BindFlags
                 <<" | MiscFlags=0x"<<bufferDesc.MiscFlags
                 <<" | CLType=0x"<<memoryType
                 <<" | CLFlags=0x"<<memoryFlags<<std::dec<<std::endl;
        remoteInputs_[static_cast<size_t>(slotId)]=remote;
        remoteBuffers_[static_cast<size_t>(slotId)]=buffer;
        return validateRemoteInput(slotId,expectedInput,referenceOutput);
    }

    uint64_t validateRemoteInput(int slotId,const std::vector<float>& expectedInput,
        std::vector<float>* referenceOutput=nullptr) {
        if(slotId<0||static_cast<size_t>(slotId)>=remoteInputs_.size()||
           remoteBuffers_[static_cast<size_t>(slotId)]==nullptr)
            throw std::runtime_error("Remote input slot is not initialized");
        auto& worker=workers_.front();
        auto& request=requests_.front();
        if(expectedInput.size()!=worker.hostInput.get_size())
            throw std::runtime_error("Remote input reference size mismatch");
        try {
            YoloRunStats stats;
            prepareRemote(0,slotId,std::chrono::steady_clock::now(),stats);
            request.infer();
            const auto remoteOutput=copyOutput(0);
            request.infer();
            const auto remoteRepeatOutput=copyOutput(0);
            double readbackMs=-1.0;
            const auto input=copyRemoteInput(slotId,remoteBuffers_[static_cast<size_t>(slotId)],&readbackMs);
            const auto check=compareGpuRemoteTensorInput(input,expectedInput,readbackMs);
            if(!check.valid||!check.matches)
                throw std::runtime_error("Direct RemoteTensor input mismatch: "+check.error+
                    " max="+std::to_string(check.maxAbsDiff));
            releaseRemoteBinding(0);
            std::copy(input.begin(),input.end(),worker.hostInput.data<float>());
            request.infer();
            const auto hostOutput=copyOutput(0);
            request.infer();
            const auto hostRepeatOutput=copyOutput(0);
            const auto comparison=compareGpuRemoteAndHostOutputs(remoteOutput,hostOutput);
            const auto remoteRepeat=compareGpuRemoteAndHostOutputs(remoteOutput,remoteRepeatOutput);
            const auto hostRepeat=compareGpuRemoteAndHostOutputs(hostOutput,hostRepeatOutput);
            const auto logCompare=[](const char* name,const GpuOutputDiagnostics& value) {
                std::cout<<"[GPU-PARITY] "<<name
                    <<" | positional_max="<<value.maxAbsDiff
                    <<" | positional_mean="<<value.meanAbsDiff
                    <<" | positional_mismatch_values="<<value.positionalMismatchValues
                    <<" | row_order_independent_max="<<value.orderIndependentMaxAbsDiff
                    <<" | row_order_independent_mean="<<value.orderIndependentMeanAbsDiff
                    <<" | row_order_independent_match="<<(value.orderIndependentMatches?1:0)
                    <<" | remote_detections="<<value.remoteDetections
                    <<" | host_detections="<<value.hostDetections
                    <<" | remote_top_score="<<value.remoteTopScore
                    <<" | host_top_score="<<value.hostTopScore
                    <<" | active_set_informative="<<(value.activeDetectionSetInformative?1:0)
                    <<" | active_set_match="<<(value.activeDetectionSetMatches?1:0)
                    <<" | active_set_max="<<value.activeDetectionSetMaxAbsDiff
                    <<" | remote_hash="<<std::hex<<value.remoteHash
                    <<" | host_hash="<<value.hostHash<<std::dec<<std::endl;
            };
            logCompare("REMOTE_VS_HOST",comparison);
            logCompare("REMOTE_REPEAT",remoteRepeat);
            logCompare("HOST_REPEAT",hostRepeat);
            for(size_t row=0;row<(std::min)(size_t{4},remoteOutput.size()/6);++row) {
                const size_t p=row*6;
                std::cout<<"[GPU-PARITY] ROW "<<row
                    <<" remote=["<<remoteOutput[p]<<","<<remoteOutput[p+1]<<","<<remoteOutput[p+2]<<","<<remoteOutput[p+3]<<","<<remoteOutput[p+4]<<","<<remoteOutput[p+5]<<"]"
                    <<" host=["<<hostOutput[p]<<","<<hostOutput[p+1]<<","<<hostOutput[p+2]<<","<<hostOutput[p+3]<<","<<hostOutput[p+4]<<","<<hostOutput[p+5]<<"]"<<std::endl;
            }
            if(!comparison.valid||!comparison.matches)
                throw std::runtime_error("Direct RemoteTensor output mismatch: "+comparison.error+
                    " positional_max="+std::to_string(comparison.maxAbsDiff)+
                    " row_order_independent_max="+std::to_string(comparison.orderIndependentMaxAbsDiff)+
                    " row_order_independent_match="+std::to_string(comparison.orderIndependentMatches?1:0)+
                    " remote_repeat_max="+std::to_string(remoteRepeat.maxAbsDiff)+
                    " host_repeat_max="+std::to_string(hostRepeat.maxAbsDiff));
            std::cout<<"[GPU-INPUT] Direct D3D11 RemoteTensor startup pattern passed | slot="
                <<slotId<<" | input_hash="<<std::hex<<check.remoteHash
                <<" | output_hash="<<comparison.remoteHash<<std::dec<<std::endl;
            if(referenceOutput)*referenceOutput=hostOutput;
            return comparison.remoteHash;
        }catch(...){releaseRemoteBinding(0);throw;}
    }

    void validateRemoteSlotFrame(int slotId,const std::vector<float>& referenceOutput,bool callbackExecution) {
        if(referenceOutput.empty())throw std::runtime_error("Remote slot reference output is empty");
        YoloRunStats stats;
        prepareRemote(0,slotId,std::chrono::steady_clock::now(),stats);
        auto& request=requests_.front();
        if(callbackExecution){request.start_async();request.wait();}
        else request.infer();
        const auto comparison=compareGpuRemoteAndHostOutputs(copyOutput(0),referenceOutput);
        if(!comparison.valid||!comparison.matches)
            throw std::runtime_error("Direct RemoteTensor repeated-frame mismatch: "+comparison.error+
                " max="+std::to_string(comparison.maxAbsDiff));
        releaseRemoteBinding(0);
    }

    void prepareRemote(int requestId,int slotId,std::chrono::steady_clock::time_point start,
        YoloRunStats& stats,BridgeTimings* timing=nullptr) {
        if(slotId<0||static_cast<size_t>(slotId)>=remoteInputs_.size()||
           remoteBuffers_[static_cast<size_t>(slotId)]==nullptr)
            throw std::runtime_error("Direct RemoteTensor slot is not initialized");
        auto& worker=workers_.at(static_cast<size_t>(requestId));
        auto& request=requests_.at(static_cast<size_t>(requestId));
        worker.prepStart=start;
        const auto bindStart=std::chrono::steady_clock::now();
        if(worker.remoteBoundSlot!=slotId){
            request.set_input_tensor(remoteInputs_[static_cast<size_t>(slotId)]);
            worker.remoteBoundSlot=slotId;
        }
        worker.inferStart=std::chrono::steady_clock::now();
        if(timing)timing->bindMs=std::chrono::duration<double,std::milli>(worker.inferStart-bindStart).count();
        stats.inputMean=stats.inputMax=-1.0f;
    }

    // Explicit CPU readback is diagnostic/startup-only. Normal inference never
    // reads, maps, acquires or copies the input buffer from the application.
    std::vector<float> copyRemoteInput(int slotId,ID3D11Buffer* expectedBuffer=nullptr,double* elapsedMs=nullptr) {
        using clock=std::chrono::steady_clock;
        const auto started=clock::now();
        if(!interopInitialized_||!diagnosticQueue_())throw std::runtime_error("Diagnostic OpenCL readback is not initialized");
        auto remote=remoteInputs_.at(static_cast<size_t>(slotId)).as<ov::intel_gpu::ocl::D3DBufferTensor>();
        cl_mem memory=remote.get();
        if(!memory)throw std::runtime_error("Direct RemoteTensor imported memory is empty");
        if(expectedBuffer){
            ID3D11Resource* imported=nullptr;
            const cl_int status=clGetMemObjectInfo(memory,CL_MEM_D3D11_RESOURCE_KHR,sizeof(imported),&imported,nullptr);
            if(status!=CL_SUCCESS||!sameD3D11Identity(imported,expectedBuffer))
                throw std::runtime_error("Direct RemoteTensor source identity mismatch");
        }
        std::vector<float> values(workers_.front().hostInput.get_size());
        cl_event acquireEvent=nullptr,releaseEvent=nullptr;
        cl_int error=acquireD3D11Objects_(diagnosticQueue_(),1,&memory,0,nullptr,&acquireEvent);
        if(error!=CL_SUCCESS)throw std::runtime_error("Diagnostic D3D11 acquire: "+openClErrorText(error));
        if(acquireEvent){clWaitForEvents(1,&acquireEvent);clReleaseEvent(acquireEvent);}
        error=clEnqueueReadBuffer(diagnosticQueue_(),memory,CL_TRUE,0,values.size()*sizeof(float),values.data(),0,nullptr,nullptr);
        const cl_int releaseError=releaseD3D11Objects_(diagnosticQueue_(),1,&memory,0,nullptr,&releaseEvent);
        if(releaseError==CL_SUCCESS&&releaseEvent){
            if(bridgeFinishMode_)clFinish(diagnosticQueue_());
            else clWaitForEvents(1,&releaseEvent);
            clReleaseEvent(releaseEvent);
        }
        if(error!=CL_SUCCESS)throw std::runtime_error("Diagnostic direct RemoteTensor readback: "+openClErrorText(error));
        if(releaseError!=CL_SUCCESS)throw std::runtime_error("Diagnostic D3D11 release: "+openClErrorText(releaseError));
        if(elapsedMs)*elapsedMs=std::chrono::duration<double,std::milli>(clock::now()-started).count();
        return values;
    }

    void runBoundRemote(int id) {
        if(workers_.at(static_cast<size_t>(id)).remoteBoundSlot<0)throw std::runtime_error("Direct RemoteTensor is not bound");
        requests_.at(static_cast<size_t>(id)).infer();
    }
    void releaseRemoteBinding(int id) {
        auto& worker=workers_.at(static_cast<size_t>(id));
        if(worker.remoteBoundSlot>=0){
            requests_.at(static_cast<size_t>(id)).set_input_tensor(worker.hostInput);
            worker.remoteBoundSlot=-1;
        }
    }
    void completeRemoteFrame(int id){releaseRemoteBinding(id);}
    void submit(int id,std::function<void(std::exception_ptr)> cb) {
        auto& req=requests_.at(id);req.set_callback(std::move(cb));req.start_async();
    }
    void wait(int id){requests_.at(id).wait();}
    std::vector<float> copyOutput(int id,YoloRunStats* stats=nullptr,
        std::chrono::steady_clock::time_point completed=std::chrono::steady_clock::time_point{}) {
        using clock=std::chrono::steady_clock;
        const auto snapshotStart=clock::now();
        auto& request=requests_.at(static_cast<size_t>(id));
        auto out=request.get_output_tensor();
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
        }else throw std::runtime_error("Unsupported OpenVINO output snapshot type");
        const auto snapshotDone=clock::now();
        if(stats){
            stats->outputSnapshotMs=std::chrono::duration<double,std::milli>(snapshotDone-snapshotStart).count();
            auto& worker=workers_.at(static_cast<size_t>(id));
            const auto done=completed==clock::time_point{}?clock::now():completed;
            stats->preprocessMs=std::chrono::duration<double,std::milli>(worker.inferStart-worker.prepStart).count();
            stats->inferenceMs=std::chrono::duration<double,std::milli>(done-worker.inferStart).count();
            if(profileOps_){
                try{
                    const auto profilingStart=clock::now();const auto info=request.get_profiling_info();
                    double sum=0;size_t n=0;
                    for(const auto& op:info)if(op.status==ov::ProfilingInfo::Status::EXECUTED){
                        sum+=std::chrono::duration<double,std::milli>(op.real_time).count();++n;
                    }
                    if(n){stats->ovProfileSumMs=sum;stats->ovProfileNodes=static_cast<double>(n);}
                    stats->ovProfileReadMs=std::chrono::duration<double,std::milli>(clock::now()-profilingStart).count();
                }catch(const std::exception&){/* Profiling unavailable is reported as NA. */}
            }
        }
        return values;
    }
    std::vector<YoloDetection> infer(const std::vector<uint8_t>& bgra,int width,int height,YoloRunStats& stats,int id=0) {
        prepareCpu(bgra,width,height,stats,id);requests_.at(static_cast<size_t>(id)).infer();
        return decode(id,stats,std::chrono::steady_clock::now());
    }
    std::vector<YoloDetection> decodeOutput(std::vector<float> output,YoloRunStats& stats) {
        using clock=std::chrono::steady_clock;
        const auto decodeStart=clock::now();
        const int count=outputRows_;
        if(output.size()!=static_cast<size_t>(count)*6)
            throw std::runtime_error("Owned OpenVINO output snapshot has an unexpected size");
        const float* values=output.data();
        std::vector<YoloDetection> detections;
        detections.reserve(32);
        float maxAbs=0.0f;
        float outputAbsMax=0.0f;
        stats.outputNonFiniteValues=0;
        stats.scoreNonZeroRows=0;
        stats.scoreMin=std::numeric_limits<float>::infinity();
        stats.scoreMax=-std::numeric_limits<float>::infinity();
        stats.outputHash=gpuDiagnosticHashFloats(output);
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
        stats.postprocessMs=std::chrono::duration<double,std::milli>(t3-decodeStart).count();
        stats.topScore=topScore;
        stats.detectionCount=static_cast<int>(detections.size());
        stats.modelInputSize=inputSize_;
        return detections;
    }
    std::vector<YoloDetection> decode(int id,YoloRunStats& stats,std::chrono::steady_clock::time_point completed) {
        auto owned=copyOutput(id,&stats,completed);
        return decodeOutput(std::move(owned),stats);
    }
};