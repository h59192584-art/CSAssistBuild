// Isolated synthetic GPU interoperability lab. No screen capture, application model,
// control output, or dependency on the existing application runtime.
#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <openvino/openvino.hpp>
#include <openvino/opsets/opset8.hpp>
#include <openvino/runtime/intel_gpu/ocl/ocl.hpp>
#include <openvino/runtime/intel_gpu/ocl/dx.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>
#ifdef HAVE_LEVEL_ZERO
#include <ze_api.h>
#endif
using Microsoft::WRL::ComPtr;
using Clock=std::chrono::steady_clock;
static void hr(HRESULT x,const char* step){
    if(FAILED(x))throw std::runtime_error(std::string(step)+" HRESULT="+std::to_string(static_cast<unsigned long>(x)));
}
static void ensure(bool ok,const char* step){if(!ok)throw std::runtime_error(step);}
struct Handle {
    HANDLE h=nullptr;
    ~Handle(){if(h)CloseHandle(h);}
    Handle()=default;Handle(const Handle&)=delete;Handle& operator=(const Handle&)=delete;
};
static void timeout(const char* where){
    std::cerr<<"FAIL: timeout, ownership not proven: "<<where<<std::endl;
    std::_Exit(3); // isolated process; never continue with potentially active resources
}
static void listAdapters(){
    ComPtr<IDXGIFactory1> f;hr(CreateDXGIFactory1(IID_PPV_ARGS(&f)),"CreateDXGIFactory1");
    for(UINT i=0;;++i){
        ComPtr<IDXGIAdapter1> a;auto r=f->EnumAdapters1(i,&a);
        if(r==DXGI_ERROR_NOT_FOUND)break;
        hr(r,"EnumAdapters1");
        DXGI_ADAPTER_DESC1 d{};hr(a->GetDesc1(&d),"GetDesc1");
        std::wcout<<i<<L": "<<d.Description<<L" | vendor=0x"<<std::hex<<d.VendorId
            <<L" | LUID="<<static_cast<unsigned long>(d.AdapterLuid.HighPart)<<L":"<<d.AdapterLuid.LowPart
            <<std::dec<<L" | software="<<((d.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)?1:0)<<std::endl;
    }
}
static ComPtr<IDXGIAdapter1> adapter(unsigned index){
    ComPtr<IDXGIFactory1> f;hr(CreateDXGIFactory1(IID_PPV_ARGS(&f)),"CreateDXGIFactory1");
    ComPtr<IDXGIAdapter1> a;hr(f->EnumAdapters1(index,&a),"EnumAdapters1");
    DXGI_ADAPTER_DESC1 d{};hr(a->GetDesc1(&d),"GetDesc1");
    std::wcout<<L"Adapter "<<index<<L": "<<d.Description<<L"\n";
    ensure(d.VendorId==0x8086 && !(d.Flags&DXGI_ADAPTER_FLAG_SOFTWARE),"Select a hardware Intel GPU");
    return a;
}
struct D11 {
    ComPtr<ID3D11Device> dev;ComPtr<ID3D11DeviceContext> ctx;
    explicit D11(IDXGIAdapter1* a){
        hr(D3D11CreateDevice(a,D3D_DRIVER_TYPE_UNKNOWN,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr,0,D3D11_SDK_VERSION,&dev,nullptr,&ctx),"D3D11CreateDevice");
    }
    void wait(){
        D3D11_QUERY_DESC d{};d.Query=D3D11_QUERY_EVENT;ComPtr<ID3D11Query> q;
        hr(dev->CreateQuery(&d,&q),"CreateQuery");ctx->End(q.Get());ctx->Flush();
        auto end=Clock::now()+std::chrono::seconds(10);
        for(;;){auto r=ctx->GetData(q.Get(),nullptr,0,0);if(r==S_OK)return;
            hr(r,"D3D11 GetData");if(Clock::now()>end)timeout("D3D11 event");Sleep(1);}
    }
};
struct D12 {
    ComPtr<ID3D12Device> dev;ComPtr<ID3D12Resource> shared,upload;
    ComPtr<ID3D12CommandQueue> queue;ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;ComPtr<ID3D12Fence> fence;
    Handle nt,event;UINT64 value=0,bytes;
    D12(IDXGIAdapter1* a,UINT64 n):bytes(n){
        hr(D3D12CreateDevice(a,D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&dev)),"D3D12CreateDevice");
        D3D12_HEAP_PROPERTIES hp{};hp.Type=D3D12_HEAP_TYPE_DEFAULT;hp.CreationNodeMask=1;hp.VisibleNodeMask=1;
        D3D12_RESOURCE_DESC desc{};desc.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;desc.Width=bytes;
        desc.Height=1;desc.DepthOrArraySize=1;desc.MipLevels=1;desc.SampleDesc.Count=1;desc.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        hr(dev->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_SHARED,&desc,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&shared)),"Create shared D3D12 buffer");
        hr(dev->CreateSharedHandle(shared.Get(),nullptr,GENERIC_ALL,nullptr,&nt.h),"CreateSharedHandle");
        hp.Type=D3D12_HEAP_TYPE_UPLOAD;
        hr(dev->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&desc,D3D12_RESOURCE_STATE_GENERIC_READ,nullptr,IID_PPV_ARGS(&upload)),"Create upload buffer");
        D3D12_COMMAND_QUEUE_DESC q{};q.Type=D3D12_COMMAND_LIST_TYPE_DIRECT;
        hr(dev->CreateCommandQueue(&q,IID_PPV_ARGS(&queue)),"CreateCommandQueue");
        hr(dev->CreateCommandAllocator(q.Type,IID_PPV_ARGS(&allocator)),"CreateCommandAllocator");
        hr(dev->CreateCommandList(0,q.Type,allocator.Get(),nullptr,IID_PPV_ARGS(&list)),"CreateCommandList");
        hr(list->Close(),"Initial Close");
        hr(dev->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)),"CreateFence");
        event.h=CreateEventW(nullptr,FALSE,FALSE,nullptr);ensure(event.h!=nullptr,"CreateEvent");
    }
    void write(const std::vector<float>& v){
        ensure(v.size()*sizeof(float)==bytes,"size mismatch");
        void* p=nullptr;D3D12_RANGE noRead{0,0};
        hr(upload->Map(0,&noRead,&p),"Map synthetic upload");std::memcpy(p,v.data(),static_cast<size_t>(bytes));
        D3D12_RANGE written{0,static_cast<SIZE_T>(bytes)};upload->Unmap(0,&written);
        hr(allocator->Reset(),"Allocator Reset");hr(list->Reset(allocator.Get(),nullptr),"List Reset");
        D3D12_RESOURCE_BARRIER b{};b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource=shared.Get();b.Transition.Subresource=D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore=D3D12_RESOURCE_STATE_COMMON;b.Transition.StateAfter=D3D12_RESOURCE_STATE_COPY_DEST;
        list->ResourceBarrier(1,&b);list->CopyBufferRegion(shared.Get(),0,upload.Get(),0,bytes);
        std::swap(b.Transition.StateBefore,b.Transition.StateAfter);list->ResourceBarrier(1,&b);
        hr(list->Close(),"List Close");ID3D12CommandList* lists[]={list.Get()};queue->ExecuteCommandLists(1,lists);
        if(FAILED(queue->Signal(fence.Get(),++value)))timeout("D3D12 signal");
        if(fence->GetCompletedValue()<value){
            if(FAILED(fence->SetEventOnCompletion(value,event.h)))timeout("D3D12 fence setup");
            if(WaitForSingleObject(event.h,10000)!=WAIT_OBJECT_0)timeout("D3D12 fence");
        }
        const auto completed=fence->GetCompletedValue();
        if(completed==UINT64_MAX)throw std::runtime_error("D3D12 device removed");
        if(completed<value)timeout("D3D12 fence signaled before requested value");
    }
};
static std::vector<float> pattern(size_t n,unsigned i){
    // Unique per-pass values: a two-pass-old result must not match the current pass.
    // Multiples of 1/4 are exactly representable in FP32 and FP16 at this range.
    std::vector<float> v(n);
    for(size_t j=0;j<n;++j)v[j]=float((j*13u+size_t(i)*7u)%17u)*0.25f+float(i)*0.25f+float(i/4u)*8.0f;
    return v;
}
static void check(const float* got,const std::vector<float>& ref,float bias){
    for(size_t i=0;i<ref.size();++i)
        if(!std::isfinite(got[i])||std::abs(got[i]-(ref[i]+bias))>0.0001f)
            throw std::runtime_error("numerical mismatch index="+std::to_string(i)+" actual="+std::to_string(got[i])+" expected="+std::to_string(ref[i]+bias));
}
static unsigned long long decimal(const char* raw,const char* name,unsigned long long lo,unsigned long long hi){
    std::string s(raw);
    if(s.empty()||s.find_first_not_of("0123456789")!=std::string::npos)throw std::runtime_error(std::string("Invalid decimal ")+name);
    auto value=std::stoull(s);
    if(value<lo||value>hi)throw std::runtime_error(std::string("Out of range ")+name);
    return value;
}
static void selfTest(){
    constexpr size_t n=257;
    for(unsigned i=0;i<128;++i){
        auto ref=pattern(n,i);auto out=ref;
        for(auto& x:out)x+=2.0f;
        check(out.data(),ref,2.f);
        if(i>=2){
            auto stale=pattern(n,i-2);for(auto& x:stale)x+=2.0f;
            bool rejected=false;try{check(stale.data(),ref,2.f);}catch(const std::runtime_error&){rejected=true;}
            ensure(rejected,"self-test failed to reject stale result");
        }
    }
    auto ref=pattern(n,0);auto out=ref;out[n/2]=std::numeric_limits<float>::quiet_NaN();
    bool rejected=false;try{check(out.data(),ref,0.f);}catch(const std::runtime_error&){rejected=true;}
    ensure(rejected,"self-test failed to reject NaN");
    out=ref;out.back()+=1.0f;rejected=false;
    try{check(out.data(),ref,0.f);}catch(const std::runtime_error&){rejected=true;}
    ensure(rejected,"self-test failed to reject corrupted element");
    ensure(decimal("65536","elements",16384,4194304)==65536,"valid decimal rejected");
    for(const char* x:{"-1","1abc"," 3","18446744073709551616","129"}){
        rejected=false;try{(void)decimal(x,"passes",2,128);}catch(const std::exception&){rejected=true;}
        ensure(rejected,"invalid decimal accepted");
    }
    std::cout<<"PASS host-only synthetic validation self-test; no GPU used"<<std::endl;
}
static std::shared_ptr<ov::Model> model(size_t n){
    auto p=std::make_shared<ov::opset8::Parameter>(ov::element::f32,ov::Shape{1,n});
    auto c=ov::opset8::Constant::create(ov::element::f32,ov::Shape{},std::vector<float>{2.0f});
    auto sum=std::make_shared<ov::opset8::Add>(p,c);
    return std::make_shared<ov::Model>(ov::OutputVector{sum},ov::ParameterVector{p},"synthetic-add");
}
static void infer(ov::InferRequest& r,const std::vector<float>& expected){
    r.infer();auto out=r.get_output_tensor();ensure(out.get_size()==expected.size(),"output size");check(out.data<const float>(),expected,2.f);
}
#ifdef HAVE_LEVEL_ZERO
static void zecheck(ze_result_t r,const char* where){if(r!=ZE_RESULT_SUCCESS)throw std::runtime_error(std::string(where)+" ZE="+std::to_string(static_cast<unsigned>(r)));}
struct L0 {
    HMODULE dll=nullptr;ze_context_handle_t ctx=nullptr;ze_device_handle_t dev=nullptr;
    ze_command_list_handle_t cmd=nullptr;void *external=nullptr,*host=nullptr;
#define ZE_FN(name) decltype(&name) p_##name=nullptr
    ZE_FN(zeInit);ZE_FN(zeDriverGet);ZE_FN(zeDeviceGet);ZE_FN(zeDeviceGetProperties);
    ZE_FN(zeDeviceGetExternalMemoryProperties);ZE_FN(zeDeviceGetCommandQueueGroupProperties);
    ZE_FN(zeContextCreate);ZE_FN(zeContextDestroy);ZE_FN(zeMemAllocDevice);ZE_FN(zeMemAllocHost);ZE_FN(zeMemFree);
    ZE_FN(zeCommandListCreateImmediate);ZE_FN(zeCommandListAppendMemoryCopy);ZE_FN(zeCommandListDestroy);
#undef ZE_FN
    void init(LUID luid,HANDLE h,size_t bytes){
        // Use installed loader, not a DLL from the current directory.
        dll=LoadLibraryExW(L"ze_loader.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32|LOAD_LIBRARY_SEARCH_USER_DIRS);
        ensure(dll!=nullptr,"Level Zero loader missing from trusted DLL search directories");
#define LOAD(name) p_##name=reinterpret_cast<decltype(p_##name)>(GetProcAddress(dll,#name));ensure(p_##name!=nullptr,#name)
        LOAD(zeInit);LOAD(zeDriverGet);LOAD(zeDeviceGet);LOAD(zeDeviceGetProperties);
        LOAD(zeDeviceGetExternalMemoryProperties);LOAD(zeDeviceGetCommandQueueGroupProperties);
        LOAD(zeContextCreate);LOAD(zeContextDestroy);LOAD(zeMemAllocDevice);LOAD(zeMemAllocHost);LOAD(zeMemFree);
        LOAD(zeCommandListCreateImmediate);LOAD(zeCommandListAppendMemoryCopy);LOAD(zeCommandListDestroy);
#undef LOAD
        zecheck(p_zeInit(ZE_INIT_FLAG_GPU_ONLY),"zeInit");uint32_t count=0;
        zecheck(p_zeDriverGet(&count,nullptr),"zeDriverGet");ensure(count>0,"No Level Zero driver");
        std::vector<ze_driver_handle_t> drivers(count);zecheck(p_zeDriverGet(&count,drivers.data()),"zeDriverGet list");
        ze_driver_handle_t selected=nullptr;
        for(auto dr:drivers){
            uint32_t n=0;zecheck(p_zeDeviceGet(dr,&n,nullptr),"zeDeviceGet");if(!n)continue;
            std::vector<ze_device_handle_t> devices(n);zecheck(p_zeDeviceGet(dr,&n,devices.data()),"zeDeviceGet list");
            for(auto d:devices){
                ze_device_luid_ext_properties_t id{};id.stype=ZE_STRUCTURE_TYPE_DEVICE_LUID_EXT_PROPERTIES;
                ze_device_properties_t prop{};prop.stype=ZE_STRUCTURE_TYPE_DEVICE_PROPERTIES;prop.pNext=&id;
                if(p_zeDeviceGetProperties(d,&prop)!=ZE_RESULT_SUCCESS)continue;
                if(prop.type==ZE_DEVICE_TYPE_GPU&&id.nodeMask==1&&std::memcmp(&id.luid,&luid,sizeof(luid))==0){dev=d;selected=dr;break;}
            }
            if(dev)break;
        }
        ensure(dev!=nullptr,"No matching Level Zero LUID");
        ze_device_external_memory_properties_t ep{};ep.stype=ZE_STRUCTURE_TYPE_DEVICE_EXTERNAL_MEMORY_PROPERTIES;
        zecheck(p_zeDeviceGetExternalMemoryProperties(dev,&ep),"zeDeviceGetExternalMemoryProperties");
        ensure((ep.memoryAllocationImportTypes&ZE_EXTERNAL_MEMORY_TYPE_FLAG_D3D12_RESOURCE)!=0,"D3D12 resource import unsupported");
        ze_context_desc_t cd{};cd.stype=ZE_STRUCTURE_TYPE_CONTEXT_DESC;
        zecheck(p_zeContextCreate(selected,&cd,&ctx),"zeContextCreate");
        ze_external_memory_import_win32_handle_t im{};im.stype=ZE_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMPORT_WIN32;
        im.flags=ZE_EXTERNAL_MEMORY_TYPE_FLAG_D3D12_RESOURCE;im.handle=h;
        ze_device_mem_alloc_desc_t ad{};ad.stype=ZE_STRUCTURE_TYPE_DEVICE_MEM_ALLOC_DESC;ad.pNext=&im;
        zecheck(p_zeMemAllocDevice(ctx,&ad,bytes,0,dev,&external),"zeMemAllocDevice import");
        ze_host_mem_alloc_desc_t hd{};hd.stype=ZE_STRUCTURE_TYPE_HOST_MEM_ALLOC_DESC;
        zecheck(p_zeMemAllocHost(ctx,&hd,bytes,0,&host),"zeMemAllocHost diagnostic");
        uint32_t groups=0;zecheck(p_zeDeviceGetCommandQueueGroupProperties(dev,&groups,nullptr),"queue groups");
        ensure(groups>0,"No Level Zero queues");
        std::vector<ze_command_queue_group_properties_t> props(groups);
        for(auto& g:props)g.stype=ZE_STRUCTURE_TYPE_COMMAND_QUEUE_GROUP_PROPERTIES;
        zecheck(p_zeDeviceGetCommandQueueGroupProperties(dev,&groups,props.data()),"queue properties");
        uint32_t ordinal=0;
        for(;ordinal<groups;++ordinal)if(props[ordinal].numQueues&&(props[ordinal].flags&ZE_COMMAND_QUEUE_GROUP_PROPERTY_FLAG_COPY))break;
        ensure(ordinal<groups,"No Level Zero copy queue");
        ze_command_queue_desc_t q{};q.stype=ZE_STRUCTURE_TYPE_COMMAND_QUEUE_DESC;q.ordinal=ordinal;
        q.mode=ZE_COMMAND_QUEUE_MODE_SYNCHRONOUS;q.priority=ZE_COMMAND_QUEUE_PRIORITY_NORMAL;
        zecheck(p_zeCommandListCreateImmediate(ctx,dev,&q,&cmd),"zeCommandListCreateImmediate");
    }
    void verify(const std::vector<float>& expected){
        std::fill_n(static_cast<float*>(host),expected.size(),std::numeric_limits<float>::quiet_NaN());
        const auto result=p_zeCommandListAppendMemoryCopy(cmd,host,external,expected.size()*sizeof(float),nullptr,0,nullptr);
        if(result!=ZE_RESULT_SUCCESS){std::cerr<<"FAIL Level Zero copy ZE="<<unsigned(result)<<std::endl;std::_Exit(3);}
        check(static_cast<const float*>(host),expected,0.f);
    }
    ~L0(){if(cmd)p_zeCommandListDestroy(cmd);if(host)p_zeMemFree(ctx,host);if(external)p_zeMemFree(ctx,external);if(ctx)p_zeContextDestroy(ctx);if(dll)FreeLibrary(dll);}
};
#endif
int main(int argc,char** argv){
    try{
        if(argc==2&&std::string(argv[1])=="--self-test"){selfTest();return 0;}
        if(argc==2&&std::string(argv[1])=="--list-adapters"){listAdapters();return 0;}
        if(argc<2||std::string(argv[1])=="--help"){
            std::cout<<"InteropLab322.exe d3d11|d3d12|levelzero [adapter=0] [elements=65536] [passes=8]\nInteropLab322.exe --self-test | --list-adapters\n";
            return argc<2?2:0;
        }
        std::string mode=argv[1];ensure(mode=="d3d11"||mode=="d3d12"||mode=="levelzero","Unknown mode");
        ensure(argc<=5,"Too many arguments");
        unsigned idx=argc>2?static_cast<unsigned>(decimal(argv[2],"adapter",0,1024)):0;
        size_t n=argc>3?static_cast<size_t>(decimal(argv[3],"elements",16384,4194304)):65536;
        unsigned passes=argc>4?static_cast<unsigned>(decimal(argv[4],"passes",2,128)):8;
        ensure(n%16384==0,"Elements must be multiple of 16384");
        std::cout<<"Mode="<<mode<<" elements="<<n<<" passes="<<passes<<std::endl;
        auto a=adapter(idx);
        if(mode=="levelzero"){
#ifndef HAVE_LEVEL_ZERO
            throw std::runtime_error("Level Zero probe not compiled; set LEVEL_ZERO_HEADERS_DIR");
#else
            D12 source(a.Get(),n*sizeof(float));L0 l0;l0.init(source.dev->GetAdapterLuid(),source.nt.h,n*sizeof(float));
            for(unsigned i=0;i<passes;++i){auto v=pattern(n,i);source.write(v);l0.verify(v);}
            std::cout<<"PASS Level Zero D3D12 external allocation import and diagnostic readback; NOT OpenVINO inference or direct USM binding\n";return 0;
#endif
        }
        D11 d(a.Get());ov::Core core;
        auto context=ov::intel_gpu::ocl::D3DContext(core,d.dev.Get());
        auto compiled=core.compile_model(model(n),context);ov::Shape shape{1,n};
        if(mode=="d3d11"){
            ComPtr<ID3D11Buffer> buffer;D3D11_BUFFER_DESC bd{};bd.ByteWidth=static_cast<UINT>(n*sizeof(float));bd.Usage=D3D11_USAGE_DEFAULT;bd.BindFlags=D3D11_BIND_UNORDERED_ACCESS;
            hr(d.dev->CreateBuffer(&bd,nullptr,&buffer),"D3D11 CreateBuffer");
            auto tensor=context.create_tensor(ov::element::f32,shape,buffer.Get());
            auto req=compiled.create_infer_request();req.set_input_tensor(tensor);
            for(unsigned i=0;i<passes;++i){auto v=pattern(n,i);d.ctx->UpdateSubresource(buffer.Get(),0,nullptr,v.data(),0,0);d.wait();infer(req,v);}
        }else{
            D12 source(a.Get(),n*sizeof(float));
            auto cl=context.as<ov::intel_gpu::ocl::ClContext>();
            auto tensor=cl.create_tensor(ov::element::f32,shape,ov::intel_gpu::SharedBufferHandle{source.nt.h});
            auto req=compiled.create_infer_request();req.set_input_tensor(tensor);
            for(unsigned i=0;i<passes;++i){auto v=pattern(n,i);source.write(v);infer(req,v);}
        }
        std::cout<<"PASS "<<mode<<" shared synthetic input / output unique-pattern comparison; driver implicit copies not measured\n";return 0;
    }catch(const std::exception& e){std::cerr<<"FAIL "<<e.what()<<std::endl;return 1;}
}
