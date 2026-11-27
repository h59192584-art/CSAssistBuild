#pragma once
// GPU-only image preprocessing for the read-only vision research build.
// Owns a single in-order OpenCL queue shared with OpenVINO.
#include <d3d11.h>
#include <winrt/base.h>
#include <CL/cl.h>
#include <CL/cl_d3d11.h>
#include <vector>
#include <memory>
#include <stdexcept>
#include <string>
#include <cmath>
#include <mutex>
#include <cstdint>
#include <iostream>

class ClGpuInput {
    ID3D11Device* device_;
    ID3D11DeviceContext* dc_;
    cl_context context_=nullptr;
    cl_command_queue queue_=nullptr;
    cl_device_id clDevice_=nullptr;
    cl_program program_=nullptr;
    cl_kernel kernel_=nullptr;
    cl_mem buffer_=nullptr;
    clCreateFromD3D11Texture2DKHR_fn import_=nullptr;
    clEnqueueAcquireD3D11ObjectsKHR_fn acquire_=nullptr;
    clEnqueueReleaseD3D11ObjectsKHR_fn release_=nullptr;
    int side_=0;
    static void check(cl_int s,const char* where) {
        if(s!=CL_SUCCESS)throw std::runtime_error(std::string(where)+": OpenCL "+std::to_string(s));
    }
    template<class T> static T ext(cl_platform_id p,const char* name) {
        return reinterpret_cast<T>(clGetExtensionFunctionAddressForPlatform(p,name));
    }
    static constexpr char shader_[]=R"CLC(
constant sampler_t s=CLK_NORMALIZED_COORDS_FALSE|CLK_ADDRESS_CLAMP_TO_EDGE|CLK_FILTER_NEAREST;
kernel void pack(read_only image2d_t img,global float* dst,uint w,uint h,uint side) {
    uint x=get_global_id(0),y=get_global_id(1);
    if(x>=side||y>=side)return;
    float4 c=read_imagef(img,s,(int2)((int)(x*w/side),(int)(y*h/side)));
    uint i=y*side+x,n=side*side;
    dst[i]=c.x;dst[n+i]=c.y;dst[2*n+i]=c.z;
}
)CLC";
    void cleanup() noexcept {
        if(queue_)clFinish(queue_);
        if(kernel_)clReleaseKernel(kernel_);
        if(program_)clReleaseProgram(program_);
        if(buffer_)clReleaseMemObject(buffer_);
        if(queue_)clReleaseCommandQueue(queue_);
        if(context_)clReleaseContext(context_);
    }
public:
    struct Image {
        winrt::com_ptr<ID3D11Texture2D> texture;
        cl_mem mem=nullptr;
        UINT w=0,h=0;
        ~Image(){if(mem)clReleaseMemObject(mem);}
        Image()=default;Image(const Image&)=delete;Image& operator=(const Image&)=delete;
    };
    ClGpuInput(ID3D11Device* device,ID3D11DeviceContext* dc):device_(device),dc_(dc) {
        try {
            cl_uint n=0;check(clGetPlatformIDs(0,nullptr,&n),"platform count");
            if(!n)throw std::runtime_error("No OpenCL platforms");
            std::vector<cl_platform_id> platforms(n);
            check(clGetPlatformIDs(n,platforms.data(),nullptr),"platform list");
            cl_platform_id platform=nullptr;
            for(auto p:platforms){
                auto get=ext<clGetDeviceIDsFromD3D11KHR_fn>(p,"clGetDeviceIDsFromD3D11KHR");
                auto im=ext<clCreateFromD3D11Texture2DKHR_fn>(p,"clCreateFromD3D11Texture2DKHR");
                auto ac=ext<clEnqueueAcquireD3D11ObjectsKHR_fn>(p,"clEnqueueAcquireD3D11ObjectsKHR");
                auto re=ext<clEnqueueReleaseD3D11ObjectsKHR_fn>(p,"clEnqueueReleaseD3D11ObjectsKHR");
                if(!get||!im||!ac||!re)continue;
                cl_device_id d=nullptr;
                if(get(p,CL_D3D11_DEVICE_KHR,device_,CL_PREFERRED_DEVICES_FOR_D3D11_KHR,1,&d,nullptr)==CL_SUCCESS&&d){
                    platform=p;clDevice_=d;import_=im;acquire_=ac;release_=re;break;
                }
            }
            if(!clDevice_)throw std::runtime_error("No OpenCL D3D11 interop device for capture adapter");
            size_t len=0;check(clGetDeviceInfo(clDevice_,CL_DEVICE_NAME,0,nullptr,&len),"device name");
            std::vector<char> name(len);
            check(clGetDeviceInfo(clDevice_,CL_DEVICE_NAME,len,name.data(),nullptr),"device name value");
            std::cout<<"[GPU INPUT] OpenCL device: "<<name.data()<<std::endl;
            if(std::string(name.data()).find("B580")==std::string::npos)
                throw std::runtime_error("V1.45 GPU research requires an Arc B580 capture adapter");
            cl_context_properties props[]={CL_CONTEXT_PLATFORM,reinterpret_cast<cl_context_properties>(platform),
                CL_CONTEXT_D3D11_DEVICE_KHR,reinterpret_cast<cl_context_properties>(device_),
                CL_CONTEXT_INTEROP_USER_SYNC,CL_FALSE,0};
            cl_int e=0;context_=clCreateContext(props,1,&clDevice_,nullptr,nullptr,&e);check(e,"interop context");
            queue_=clCreateCommandQueue(context_,clDevice_,0,&e);check(e,"in-order queue");
        }catch(...){cleanup();throw;}
    }
    ~ClGpuInput(){cleanup();}
    ClGpuInput(const ClGpuInput&)=delete;ClGpuInput& operator=(const ClGpuInput&)=delete;
    cl_command_queue queue() const{return queue_;}
    cl_mem buffer() const{return buffer_;}
    void configure(int side){
        if(side_||side<1||side>1440)throw std::runtime_error("Invalid/duplicate CL input size");
        side_=side;cl_int e=0;
        buffer_=clCreateBuffer(context_,CL_MEM_READ_WRITE,static_cast<size_t>(side)*side*3*sizeof(float),nullptr,&e);check(e,"input buffer");
        const char* src=shader_;
        program_=clCreateProgramWithSource(context_,1,&src,nullptr,&e);check(e,"kernel program");
        e=clBuildProgram(program_,1,&clDevice_,nullptr,nullptr,nullptr);
        if(e!=CL_SUCCESS){
            size_t n=0;clGetProgramBuildInfo(program_,clDevice_,CL_PROGRAM_BUILD_LOG,0,nullptr,&n);
            std::vector<char> log(n+1,0);
            clGetProgramBuildInfo(program_,clDevice_,CL_PROGRAM_BUILD_LOG,n,log.data(),nullptr);
            std::cerr<<log.data()<<std::endl;check(e,"kernel build");
        }
        kernel_=clCreateKernel(program_,"pack",&e);check(e,"kernel creation");
        check(clSetKernelArg(kernel_,1,sizeof(buffer_),&buffer_),"buffer arg");
        const cl_uint s=static_cast<cl_uint>(side_);
        check(clSetKernelArg(kernel_,4,sizeof(s),&s),"side arg");
    }
    std::shared_ptr<Image> makeImage(UINT w,UINT h){
        if(!w||!h)throw std::runtime_error("Invalid GPU image dimensions");
        auto im=std::make_shared<Image>();im->w=w;im->h=h;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width=w;desc.Height=h;desc.MipLevels=1;desc.ArraySize=1;
        desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;desc.SampleDesc.Count=1;
        desc.Usage=D3D11_USAGE_DEFAULT;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        winrt::check_hresult(device_->CreateTexture2D(&desc,nullptr,im->texture.put()));
        cl_int e=0;im->mem=import_(context_,CL_MEM_READ_ONLY,im->texture.get(),0,&e);check(e,"import BGRA texture");
        cl_image_format format{};
        check(clGetImageInfo(im->mem,CL_IMAGE_FORMAT,sizeof(format),&format,nullptr),"imported image format");
        if(format.image_channel_data_type!=CL_UNORM_INT8||
           (format.image_channel_order!=CL_BGRA&&format.image_channel_order!=CL_RGBA))
            throw std::runtime_error("Unsupported interop image format");
        return im;
    }
    // One in-flight request. No host readback or completion wait between
    // this submission and OpenVINO start_async. Acquire/Release own the image.
    void pack(const Image& im,std::mutex& immediateMutex){
        const cl_uint w=im.w,h=im.h;
        check(clSetKernelArg(kernel_,0,sizeof(im.mem),&im.mem),"image arg");
        check(clSetKernelArg(kernel_,2,sizeof(w),&w),"width arg");
        check(clSetKernelArg(kernel_,3,sizeof(h),&h),"height arg");
        bool owned=false;
        try{
            // Serialize interop API entry with immediate-context submissions.
            std::lock_guard<std::mutex> lock(immediateMutex);
            check(acquire_(queue_,1,&im.mem,0,nullptr,nullptr),"acquire image");owned=true;
            const size_t global[]={static_cast<size_t>(side_),static_cast<size_t>(side_)};
            check(clEnqueueNDRangeKernel(queue_,kernel_,2,nullptr,global,nullptr,0,nullptr,nullptr),"pack kernel");
            check(release_(queue_,1,&im.mem,0,nullptr,nullptr),"release image");owned=false;
            check(clEnqueueBarrierWithWaitList(queue_,0,nullptr,nullptr),"inference barrier");
            check(clFlush(queue_),"flush shared preprocessing queue");
        }catch(...){
            if(owned){std::lock_guard<std::mutex> lock(immediateMutex);release_(queue_,1,&im.mem,0,nullptr,nullptr);}
            clFinish(queue_);throw;
        }
    }
    void finish(){check(clFinish(queue_),"shared queue completion");}
    // Startup only: nonuniform BGRA reference verifies sampling, channel
    // order, normalization and planar layout. Never read input during capture.
    void selfTest(std::mutex& mu){
        constexpr UINT w=17,h=19;
        std::vector<uint8_t> src(w*h*4);
        for(UINT y=0;y<h;++y)for(UINT x=0;x<w;++x){
            const auto p=(y*w+x)*4;src[p]=static_cast<uint8_t>(x*11);
            src[p+1]=static_cast<uint8_t>(y*13);src[p+2]=static_cast<uint8_t>((x*3+y*7)%256);src[p+3]=255;
        }
        auto im=makeImage(w,h);
        {std::lock_guard<std::mutex> lock(mu);dc_->UpdateSubresource(im->texture.get(),0,nullptr,src.data(),w*4,0);dc_->Flush();}
        pack(*im,mu);
        const size_t n=static_cast<size_t>(side_)*side_;
        std::vector<float> result(n*3);
        check(clEnqueueReadBuffer(queue_,buffer_,CL_TRUE,0,result.size()*sizeof(float),result.data(),0,nullptr,nullptr),"startup reference read");
        for(int y=0;y<side_;++y)for(int x=0;x<side_;++x){
            const size_t p=(static_cast<UINT>(y)*h/side_*w+static_cast<UINT>(x)*w/side_)*4;
            const size_t i=static_cast<size_t>(y)*side_+x;
            for(int c=0;c<3;++c){
                const float v=result[c*n+i],expected=src[p+2-c]/255.0f;
                if(!std::isfinite(v)||std::abs(v-expected)>0.00002f)
                    throw std::runtime_error("OpenCL BGRA/NCHW startup reference mismatch");
            }
        }
        std::cout<<"[GPU INPUT] Nonuniform pixel reference PASS"<<std::endl;
    }
};
