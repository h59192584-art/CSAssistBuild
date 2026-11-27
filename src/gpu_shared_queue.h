#pragma once
// Optional Intel GPU interop for read-only image processing.
// D3D11 texture -> acquired CL image -> FP32 CL buffer -> shared OV queue.
// No host image readback in steady state. Driver-internal copies are possible.
#include <d3d11.h>
#include <CL/cl.h>
#include <CL/cl_d3d11.h>
#include <winrt/base.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

class GpuSharedQueue {
    winrt::com_ptr<ID3D11Device> dev_;
    winrt::com_ptr<ID3D11DeviceContext> ctx_;
    cl_context context_=nullptr;
    cl_command_queue queue_=nullptr;
    cl_program program_=nullptr;
    cl_kernel kernel_=nullptr;
    cl_mem input_=nullptr;
    clCreateFromD3D11Texture2DKHR_fn import_=nullptr;
    clEnqueueAcquireD3D11ObjectsKHR_fn acquire_=nullptr;
    clEnqueueReleaseD3D11ObjectsKHR_fn release_=nullptr;
    std::array<cl_event,3> events_{};
    struct Image { winrt::com_ptr<ID3D11Texture2D> texture; cl_mem memory=nullptr; };
    std::vector<Image> images_;
    int side_=0;
    static constexpr char source_[]=R"CLC(
__constant sampler_t sample_mode = CLK_NORMALIZED_COORDS_FALSE | CLK_ADDRESS_NONE | CLK_FILTER_NEAREST;
__kernel void convert(read_only image2d_t source, __global float* dest, uint width, uint height, uint side) {
    uint x=get_global_id(0), y=get_global_id(1);
    if(x>=side || y>=side) return;
    int2 at=(int2)(x*width/side,y*height/side);
    float4 c=read_imagef(source,sample_mode,at);
    uint i=y*side+x,n=side*side;
    dest[i]=c.x; dest[n+i]=c.y; dest[2*n+i]=c.z;
}
)CLC";
    static void check(cl_int e,const char* stage) {
        if(e!=CL_SUCCESS)throw std::runtime_error(std::string(stage)+" (OpenCL "+std::to_string(e)+")");
    }
    void clearEvents() noexcept {
        for(auto& e:events_){if(e)clReleaseEvent(e);e=nullptr;}
    }
    cl_mem image(ID3D11Texture2D* texture) {
        for(auto& item:images_)if(item.texture.get()==texture)return item.memory;
        // Exactly one request; previous dispatch and release have completed
        // before entering this function. Bounded cache also handles ROI changes.
        if(images_.size()>=8){clReleaseMemObject(images_.front().memory);images_.erase(images_.begin());}
        cl_int err=0;
        cl_mem m=import_(context_,CL_MEM_READ_ONLY,texture,0,&err);
        check(err,"D3D11 texture import");
        if(!m)throw std::runtime_error("Null shared CL image");
        try{
            cl_image_format format{};
            check(clGetImageInfo(m,CL_IMAGE_FORMAT,sizeof(format),&format,nullptr),"Shared image format");
            if(format.image_channel_data_type!=CL_UNORM_INT8||
               (format.image_channel_order!=CL_BGRA&&format.image_channel_order!=CL_RGBA))
                throw std::runtime_error("Unsupported shared texture channel format");
            Image item;item.texture.copy_from(texture);item.memory=m;
            images_.push_back(std::move(item));
        }catch(...){clReleaseMemObject(m);throw;}
        return m;
    }
public:
    GpuSharedQueue()=default;
    GpuSharedQueue(const GpuSharedQueue&)=delete;
    GpuSharedQueue& operator=(const GpuSharedQueue&)=delete;
    ~GpuSharedQueue(){
        if(queue_)clFinish(queue_);
        clearEvents();
        for(auto& item:images_)if(item.memory)clReleaseMemObject(item.memory);
        if(input_)clReleaseMemObject(input_);
        if(kernel_)clReleaseKernel(kernel_);
        if(program_)clReleaseProgram(program_);
        if(queue_)clReleaseCommandQueue(queue_);
        if(context_)clReleaseContext(context_);
    }
    void initialize(ID3D11Device* d,ID3D11DeviceContext* c,int side){
        if(!d||!c||(side!=256&&side!=320&&side!=416))throw std::runtime_error("Invalid shared queue configuration");
        side_=side;dev_.copy_from(d);ctx_.copy_from(c);
        cl_uint n=0;check(clGetPlatformIDs(0,nullptr,&n),"OpenCL platform count");
        std::vector<cl_platform_id> platforms(n);
        if(!n)throw std::runtime_error("No OpenCL platforms");
        check(clGetPlatformIDs(n,platforms.data(),nullptr),"OpenCL platform list");
        cl_platform_id chosen=nullptr;cl_device_id device=nullptr;
        for(auto p:platforms){
            auto get=reinterpret_cast<clGetDeviceIDsFromD3D11KHR_fn>(clGetExtensionFunctionAddressForPlatform(p,"clGetDeviceIDsFromD3D11KHR"));
            auto make=reinterpret_cast<clCreateFromD3D11Texture2DKHR_fn>(clGetExtensionFunctionAddressForPlatform(p,"clCreateFromD3D11Texture2DKHR"));
            auto acq=reinterpret_cast<clEnqueueAcquireD3D11ObjectsKHR_fn>(clGetExtensionFunctionAddressForPlatform(p,"clEnqueueAcquireD3D11ObjectsKHR"));
            auto rel=reinterpret_cast<clEnqueueReleaseD3D11ObjectsKHR_fn>(clGetExtensionFunctionAddressForPlatform(p,"clEnqueueReleaseD3D11ObjectsKHR"));
            if(!get||!make||!acq||!rel)continue;
            cl_uint count=0;
            if(get(p,CL_D3D11_DEVICE_KHR,d,CL_PREFERRED_DEVICES_FOR_D3D11_KHR,0,nullptr,&count)!=CL_SUCCESS||!count)continue;
            std::vector<cl_device_id> candidates(count);
            if(get(p,CL_D3D11_DEVICE_KHR,d,CL_PREFERRED_DEVICES_FOR_D3D11_KHR,count,candidates.data(),nullptr)!=CL_SUCCESS)continue;
            for(auto candidate:candidates){
                cl_uint vendor=0;cl_device_type type=0;cl_bool images=CL_FALSE;
                if(clGetDeviceInfo(candidate,CL_DEVICE_VENDOR_ID,sizeof(vendor),&vendor,nullptr)!=CL_SUCCESS||
                   clGetDeviceInfo(candidate,CL_DEVICE_TYPE,sizeof(type),&type,nullptr)!=CL_SUCCESS||
                   clGetDeviceInfo(candidate,CL_DEVICE_IMAGE_SUPPORT,sizeof(images),&images,nullptr)!=CL_SUCCESS)continue;
                if(vendor!=0x8086||!(type&CL_DEVICE_TYPE_GPU)||!images)continue;
                chosen=p;device=candidate;import_=make;acquire_=acq;release_=rel;break;
            }
            if(device)break;
        }
        if(!device)throw std::runtime_error("No Intel GPU with compatible D3D11/OpenCL sharing on the selected adapter");
        const cl_context_properties props[]={CL_CONTEXT_PLATFORM,reinterpret_cast<cl_context_properties>(chosen),
            CL_CONTEXT_D3D11_DEVICE_KHR,reinterpret_cast<cl_context_properties>(d),CL_CONTEXT_INTEROP_USER_SYNC,CL_FALSE,0};
        cl_int err=0;context_=clCreateContext(props,1,&device,nullptr,nullptr,&err);check(err,"Create shared CL context");
        // OpenVINO exposes OpenCL 1.2 headers. The 1.2 API creates the same in-order profiling queue.
        queue_=clCreateCommandQueue(context_,device,CL_QUEUE_PROFILING_ENABLE,&err);check(err,"Create in-order CL queue");
        const char* source=source_;program_=clCreateProgramWithSource(context_,1,&source,nullptr,&err);check(err,"Create preprocessing program");
        err=clBuildProgram(program_,1,&device,"-cl-std=CL1.2",nullptr,nullptr);
        if(err!=CL_SUCCESS){
            size_t length=0;clGetProgramBuildInfo(program_,device,CL_PROGRAM_BUILD_LOG,0,nullptr,&length);
            std::string log(length,'\0');if(length)clGetProgramBuildInfo(program_,device,CL_PROGRAM_BUILD_LOG,length,log.data(),nullptr);
            throw std::runtime_error("OpenCL preprocessing build failed: "+log);
        }
        kernel_=clCreateKernel(program_,"convert",&err);check(err,"Create preprocessing kernel");
        input_=clCreateBuffer(context_,CL_MEM_READ_WRITE,static_cast<size_t>(side_)*side_*3*sizeof(float),nullptr,&err);check(err,"Allocate remote FP32 input");
    }
    cl_command_queue queue() const noexcept{return queue_;}
    cl_mem buffer() const noexcept{return input_;}
    winrt::com_ptr<ID3D11Texture2D> makeTexture(UINT w,UINT h){
        D3D11_TEXTURE2D_DESC td{};td.Width=w;td.Height=h;td.MipLevels=1;td.ArraySize=1;
        td.Format=DXGI_FORMAT_B8G8R8A8_UNORM;td.SampleDesc.Count=1;td.Usage=D3D11_USAGE_DEFAULT;
        td.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        winrt::com_ptr<ID3D11Texture2D> t;winrt::check_hresult(dev_->CreateTexture2D(&td,nullptr,t.put()));return t;
    }
    void enqueue(ID3D11Texture2D* texture,UINT w,UINT h){
        if(!texture||!w||!h)throw std::runtime_error("Invalid shared image");
        clearEvents();const cl_mem m=image(texture);
        const cl_uint width=w,height=h,side=static_cast<cl_uint>(side_);
        check(clSetKernelArg(kernel_,0,sizeof(m),&m),"Set image argument");
        check(clSetKernelArg(kernel_,1,sizeof(input_),&input_),"Set buffer argument");
        check(clSetKernelArg(kernel_,2,sizeof(width),&width),"Set width");
        check(clSetKernelArg(kernel_,3,sizeof(height),&height),"Set height");
        check(clSetKernelArg(kernel_,4,sizeof(side),&side),"Set side");
        bool acquired=false;
        try{
            check(acquire_(queue_,1,&m,0,nullptr,&events_[0]),"Acquire D3D11 image");acquired=true;
            const size_t global[]={static_cast<size_t>(side_),static_cast<size_t>(side_)};
            check(clEnqueueNDRangeKernel(queue_,kernel_,2,nullptr,global,nullptr,1,&events_[0],&events_[1]),"Enqueue preprocessing");
            check(release_(queue_,1,&m,1,&events_[1],&events_[2]),"Release D3D11 image");acquired=false;
            check(clEnqueueBarrierWithWaitList(queue_,1,&events_[2],nullptr),"Shared queue barrier");
            check(clFlush(queue_),"Submit shared queue");
        }catch(...){
            // Never recycle an acquired image on failure. The caller stops the
            // session after draining; it must not switch a live request in place.
            if(acquired)release_(queue_,1,&m,0,nullptr,nullptr);
            clFinish(queue_);throw;
        }
    }
    struct Timing {double acquire=-1,kernel=-1,release=-1;};
    Timing completedTiming(){
        Timing t;double* values[]={&t.acquire,&t.kernel,&t.release};
        for(size_t i=0;i<events_.size();++i){
            if(!events_[i])throw std::runtime_error("Missing shared-queue event");
            cl_int status=0;check(clGetEventInfo(events_[i],CL_EVENT_COMMAND_EXECUTION_STATUS,sizeof(status),&status,nullptr),"Shared event status");
            if(status!=CL_COMPLETE)throw std::runtime_error("Shared queue event did not complete with inference");
            cl_ulong start=0,end=0;
            if(clGetEventProfilingInfo(events_[i],CL_PROFILING_COMMAND_START,sizeof(start),&start,nullptr)==CL_SUCCESS&&
               clGetEventProfilingInfo(events_[i],CL_PROFILING_COMMAND_END,sizeof(end),&end,nullptr)==CL_SUCCESS&&end>=start)
                *values[i]=static_cast<double>(end-start)/1.0e6;
        }
        clearEvents();return t;
    }
    std::vector<float> selfTest(std::mutex& immediateMutex){
        constexpr UINT w=17,h=19;std::vector<uint8_t> src(w*h*4);
        for(UINT y=0;y<h;++y)for(UINT x=0;x<w;++x){size_t i=(y*w+x)*4;src[i]=static_cast<uint8_t>(x*11);src[i+1]=static_cast<uint8_t>(y*13);src[i+2]=static_cast<uint8_t>((x*3+y*7)%256);src[i+3]=255;}
        auto t=makeTexture(w,h);
        {std::lock_guard<std::mutex> lock(immediateMutex);ctx_->UpdateSubresource(t.get(),0,nullptr,src.data(),w*4,0);ctx_->Flush();}
        enqueue(t.get(),w,h);
        const size_t pixels=static_cast<size_t>(side_)*side_;
        std::vector<float> actual(pixels*3),expected(pixels*3);
        // Only at startup: readback proves channel order, indexing and ownership.
        check(clEnqueueReadBuffer(queue_,input_,CL_TRUE,0,actual.size()*sizeof(float),actual.data(),0,nullptr,nullptr),"Startup validation readback");
        completedTiming();
        for(int y=0;y<side_;++y)for(int x=0;x<side_;++x){
            size_t p=(static_cast<UINT>(y)*h/side_*w+static_cast<UINT>(x)*w/side_)*4,i=static_cast<size_t>(y)*side_+x;
            for(size_t channel=0;channel<3;++channel){
                size_t k=channel*pixels+i;expected[k]=src[p+2-channel]/255.0f;
                if(!std::isfinite(actual[k])||std::abs(actual[k]-expected[k])>0.00001f)
                    throw std::runtime_error("Shared queue preprocessing self-test failed");
            }
        }
        return expected;
    }
};
