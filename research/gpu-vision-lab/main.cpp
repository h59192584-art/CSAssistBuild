#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <CL/cl.h>
#include <CL/cl_d3d11.h>
#include <openvino/openvino.hpp>
#include <openvino/opsets/opset13.hpp>
#include <openvino/runtime/intel_gpu/ocl/ocl.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
using Microsoft::WRL::ComPtr;
using Clock=std::chrono::steady_clock;
static void check(cl_int s,const char* what){if(s!=CL_SUCCESS)throw std::runtime_error(std::string(what)+": OpenCL "+std::to_string(s));}
static void hr(HRESULT s,const char* what){if(FAILED(s))throw std::runtime_error(std::string(what)+": HRESULT "+std::to_string(static_cast<unsigned>(s)));}
template<class T> T ext(cl_platform_id p,const char* n){return reinterpret_cast<T>(clGetExtensionFunctionAddressForPlatform(p,n));}
constexpr size_t W=224,H=224,SW=320,SH=240;
static std::array<float,4> color(unsigned i){
    return {float((i*37u+13u)%256u)/255.f,float((i*73u+71u)%256u)/255.f,float((i*19u+191u)%256u)/255.f,1.f};
}
static double percentile(std::vector<double> a,double p){
    if(a.empty())throw std::runtime_error("empty timing set");
    std::sort(a.begin(),a.end()); double k=(a.size()-1)*p;
    auto lo=static_cast<size_t>(k),hi=std::min(lo+1,a.size()-1);
    return a[lo]+(a[hi]-a[lo])*(k-lo);
}
static void verify(const float* got,const std::array<float,4>& expected){
    for(size_t c=0;c<3;++c)
        if(!std::isfinite(got[c])||std::abs(got[c]-expected[c])>0.003f)
            throw std::runtime_error("output mismatch at RGB channel "+std::to_string(c)+": "+std::to_string(got[c])+" expected "+std::to_string(expected[c]));
}
static void selftest(){
    if(std::abs(percentile({1,2,3,4},.5)-2.5)>1e-9)throw std::runtime_error("percentile");
    if(std::abs(percentile({1,2,3,4},.95)-3.85)>1e-9)throw std::runtime_error("percentile95");
    auto c=color(0);verify(c.data(),c);
    bool rejected=false;auto wrong=c;wrong[0]+=0.1f;
    try{verify(wrong.data(),c);}catch(...){rejected=true;}
    if(!rejected)throw std::runtime_error("validation failed");
    rejected=false;wrong=c;wrong[1]=NAN;
    try{verify(wrong.data(),c);}catch(...){rejected=true;}
    if(!rejected||color(0)==color(1))throw std::runtime_error("validation failed");
    std::cout<<"CPU self-test PASS (no GPU execution)\n";
}
struct State {
    cl_context context=nullptr;cl_command_queue queue=nullptr;cl_mem image=nullptr,buffer=nullptr;
    cl_program program=nullptr;cl_kernel kernel=nullptr;bool acquired=false;
    clEnqueueReleaseD3D11ObjectsKHR_fn release=nullptr;
    ~State(){
        if(queue&&acquired&&release&&image)release(queue,1,&image,0,nullptr,nullptr);
        if(queue)clFinish(queue);
        if(kernel)clReleaseKernel(kernel);if(program)clReleaseProgram(program);
        if(buffer)clReleaseMemObject(buffer);if(image)clReleaseMemObject(image);
        if(queue)clReleaseCommandQueue(queue);if(context)clReleaseContext(context);
    }
    State()=default;State(const State&)=delete;State& operator=(const State&)=delete;
};
static const char* shader=R"CLC(
__constant sampler_t smp=CLK_NORMALIZED_COORDS_FALSE|CLK_ADDRESS_CLAMP_TO_EDGE|CLK_FILTER_NEAREST;
__kernel void pack(read_only image2d_t src,__global float* dst){
    size_t x=get_global_id(0),y=get_global_id(1);
    if(x>=224||y>=224)return;
    float4 rgba=read_imagef(src,smp,(int2)((int)(x*320/224),(int)(y*240/224)));
    size_t i=y*224+x;
    dst[i]=rgba.x;dst[224*224+i]=rgba.y;dst[2*224*224+i]=rgba.z;
}
)CLC";
int main(int argc,char** argv){
try{
    int frames=200;
    if(argc==2&&std::string(argv[1])=="--self-test"){selftest();return 0;}
    if(argc==3&&std::string(argv[1])=="--frames"){
        size_t end=0;std::string n=argv[2];frames=std::stoi(n,&end);
        if(end!=n.size()||frames<1||frames>10000)throw std::runtime_error("frames must be 1..10000");
    }else if(argc!=1){std::cerr<<"Usage: GpuVisionLab.exe [--self-test | --frames N]\n";return 2;}
    selftest();
    ComPtr<IDXGIFactory1> factory;hr(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())),"DXGI factory");
    ComPtr<IDXGIAdapter1> adapter;
    for(UINT i=0;;++i){
        ComPtr<IDXGIAdapter1> a;auto s=factory->EnumAdapters1(i,a.GetAddressOf());
        if(s==DXGI_ERROR_NOT_FOUND)break;hr(s,"EnumAdapters1");
        DXGI_ADAPTER_DESC1 d{};hr(a->GetDesc1(&d),"GetDesc1");
        if(d.VendorId==0x8086&&std::wstring(d.Description).find(L"B580")!=std::wstring::npos){
            if(adapter)throw std::runtime_error("multiple B580 adapters; ambiguous selection");
            adapter=a;std::wcout<<L"DXGI adapter: "<<d.Description<<L"\n";
        }
    }
    if(!adapter)throw std::runtime_error("Intel Arc B580 DXGI adapter not found; no CPU fallback");
    ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> dc;
    hr(D3D11CreateDevice(adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,0,nullptr,0,D3D11_SDK_VERSION,device.GetAddressOf(),nullptr,dc.GetAddressOf()),"D3D11CreateDevice");
    D3D11_TEXTURE2D_DESC desc{};desc.Width=SW;desc.Height=SH;desc.MipLevels=1;desc.ArraySize=1;
    desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;desc.SampleDesc.Count=1;desc.Usage=D3D11_USAGE_DEFAULT;desc.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> texture;hr(device->CreateTexture2D(&desc,nullptr,texture.GetAddressOf()),"CreateTexture2D");
    ComPtr<ID3D11RenderTargetView> rtv;hr(device->CreateRenderTargetView(texture.Get(),nullptr,rtv.GetAddressOf()),"CreateRenderTargetView");
    State st;
    cl_uint np=0;check(clGetPlatformIDs(0,nullptr,&np),"platform count");if(!np)throw std::runtime_error("no OpenCL platform");
    std::vector<cl_platform_id> platforms(np);check(clGetPlatformIDs(np,platforms.data(),nullptr),"platform list");
    cl_platform_id platform=nullptr;cl_device_id cldev=nullptr;
    clCreateFromD3D11Texture2DKHR_fn import=nullptr;clEnqueueAcquireD3D11ObjectsKHR_fn acquire=nullptr;
    for(auto p:platforms){
        auto get=ext<clGetDeviceIDsFromD3D11KHR_fn>(p,"clGetDeviceIDsFromD3D11KHR");
        auto im=ext<clCreateFromD3D11Texture2DKHR_fn>(p,"clCreateFromD3D11Texture2DKHR");
        auto ac=ext<clEnqueueAcquireD3D11ObjectsKHR_fn>(p,"clEnqueueAcquireD3D11ObjectsKHR");
        auto re=ext<clEnqueueReleaseD3D11ObjectsKHR_fn>(p,"clEnqueueReleaseD3D11ObjectsKHR");
        if(!get||!im||!ac||!re)continue;
        cl_device_id d=nullptr;
        if(get(p,CL_D3D11_DEVICE_KHR,device.Get(),CL_PREFERRED_DEVICES_FOR_D3D11_KHR,1,&d,nullptr)==CL_SUCCESS&&d){
            platform=p;cldev=d;import=im;acquire=ac;st.release=re;break;
        }
    }
    if(!cldev)throw std::runtime_error("D3D11/OpenCL sharing unavailable for selected adapter");
    size_t nameBytes=0;check(clGetDeviceInfo(cldev,CL_DEVICE_NAME,0,nullptr,&nameBytes),"device name size");
    std::vector<char> name(nameBytes);check(clGetDeviceInfo(cldev,CL_DEVICE_NAME,name.size(),name.data(),nullptr),"device name");
    std::cout<<"OpenCL device: "<<name.data()<<"\n";
    cl_context_properties props[]={CL_CONTEXT_PLATFORM,reinterpret_cast<cl_context_properties>(platform),CL_CONTEXT_D3D11_DEVICE_KHR,reinterpret_cast<cl_context_properties>(device.Get()),CL_CONTEXT_INTEROP_USER_SYNC,CL_FALSE,0};
    cl_int err=0;st.context=clCreateContext(props,1,&cldev,nullptr,nullptr,&err);check(err,"create interop context");
    st.queue=clCreateCommandQueue(st.context,cldev,0,&err);check(err,"create in-order queue");
    st.image=import(st.context,CL_MEM_READ_ONLY,texture.Get(),0,&err);check(err,"import RGBA texture");
    st.buffer=clCreateBuffer(st.context,CL_MEM_READ_WRITE,3*W*H*sizeof(float),nullptr,&err);check(err,"create input buffer");
    st.program=clCreateProgramWithSource(st.context,1,&shader,nullptr,&err);check(err,"create kernel program");
    err=clBuildProgram(st.program,1,&cldev,nullptr,nullptr,nullptr);
    if(err!=CL_SUCCESS){
        size_t n=0;clGetProgramBuildInfo(st.program,cldev,CL_PROGRAM_BUILD_LOG,0,nullptr,&n);std::vector<char> log(n+1,0);
        clGetProgramBuildInfo(st.program,cldev,CL_PROGRAM_BUILD_LOG,n,log.data(),nullptr);std::cerr<<log.data()<<"\n";check(err,"build kernel");
    }
    st.kernel=clCreateKernel(st.program,"pack",&err);check(err,"create kernel");
    check(clSetKernelArg(st.kernel,0,sizeof(st.image),&st.image),"image arg");
    check(clSetKernelArg(st.kernel,1,sizeof(st.buffer),&st.buffer),"buffer arg");
    ov::Core core;
    auto x=std::make_shared<ov::opset13::Parameter>(ov::element::f32,ov::Shape{1,3,H,W});
    auto axes=ov::opset13::Constant::create(ov::element::i64,ov::Shape{2},std::vector<int64_t>{2,3});
    auto y=std::make_shared<ov::opset13::ReduceMean>(x,axes,false);
    auto model=std::make_shared<ov::Model>(ov::OutputVector{y},ov::ParameterVector{x},"synthetic_color_mean");
    ov::intel_gpu::ocl::ClContext shared(core,st.queue);
    auto compiled=core.compile_model(model,shared,ov::hint::performance_mode(ov::hint::PerformanceMode::LATENCY));
    auto req=compiled.create_infer_request();
    auto remote=shared.create_tensor(ov::element::f32,ov::Shape{1,3,H,W},st.buffer);
    req.set_input_tensor(remote);
    struct Row{double submit,total;std::array<float,3> rgb;};std::vector<Row> rows;rows.reserve(frames);
    std::vector<double> totals,submits;totals.reserve(frames);submits.reserve(frames);
    const size_t grid[]={W,H};const int warmup=30;
    for(int i=0;i<warmup+frames;++i){
        auto c=color(static_cast<unsigned>(i));auto t0=Clock::now();
        dc->ClearRenderTargetView(rtv.Get(),c.data());
        check(acquire(st.queue,1,&st.image,0,nullptr,nullptr),"acquire texture");st.acquired=true;
        check(clEnqueueNDRangeKernel(st.queue,st.kernel,2,nullptr,grid,nullptr,0,nullptr,nullptr),"GPU pack");
        check(st.release(st.queue,1,&st.image,0,nullptr,nullptr),"release texture");st.acquired=false;
        check(clEnqueueBarrierWithWaitList(st.queue,0,nullptr,nullptr),"pre-inference barrier");
        req.start_async();auto t1=Clock::now();
        req.wait();check(clFinish(st.queue),"finish shared queue");
        auto out=req.get_output_tensor();
        if(out.get_element_type()!=ov::element::f32||out.get_size()!=3)throw std::runtime_error("unexpected output shape/type");
        auto p=out.data<const float>();verify(p,c);auto t2=Clock::now();
        if(i>=warmup){
            double a=std::chrono::duration<double,std::milli>(t1-t0).count(),b=std::chrono::duration<double,std::milli>(t2-t0).count();
            rows.push_back({a,b,{p[0],p[1],p[2]}});submits.push_back(a);totals.push_back(b);
        }
    }
    std::ofstream csv("gpu_vision_results.csv");if(!csv)throw std::runtime_error("cannot create CSV");
    csv<<"frame,host_submit_ms,validated_completion_ms,r,g,b\n"<<std::setprecision(9);
    for(size_t i=0;i<rows.size();++i){auto& r=rows[i];csv<<i<<','<<r.submit<<','<<r.total<<','<<r.rgb[0]<<','<<r.rgb[1]<<','<<r.rgb[2]<<'\n';}
    csv.close();if(!csv)throw std::runtime_error("CSV write failed");
    std::cout<<"GPU validation PASS: "<<frames<<" frames, 30 warm-up frames\n";
    std::cout<<"Host submit P50/P95/P99 ms: "<<percentile(submits,.5)<<'/'<<percentile(submits,.95)<<'/'<<percentile(submits,.99)<<"\n";
    std::cout<<"Validated completion P50/P95/P99 ms: "<<percentile(totals,.5)<<'/'<<percentile(totals,.95)<<'/'<<percentile(totals,.99)<<"\n";
    std::cout<<"CSV: gpu_vision_results.csv\n";return 0;
}catch(const std::exception& e){std::cerr<<"FAILED: "<<e.what()<<"\n";return 1;}
}
