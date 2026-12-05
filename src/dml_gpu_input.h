#pragma once
#define NOMINMAX
#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_2.h>
#include <d3dcompiler.h>
#include <DirectML.h>
#include <onnxruntime_c_api.h>
#include <onnxruntime_cxx_api.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>

struct OrtDmlApiV1 {
    OrtStatus* (ORT_API_CALL* SessionOptionsAppendExecutionProvider_DML)(
        OrtSessionOptions*, int);
    OrtStatus* (ORT_API_CALL* SessionOptionsAppendExecutionProvider_DML1)(
        OrtSessionOptions*, IDMLDevice*, ID3D12CommandQueue*);
    OrtStatus* (ORT_API_CALL* CreateGPUAllocationFromD3DResource)(
        ID3D12Resource*, void**);
    OrtStatus* (ORT_API_CALL* FreeGPUAllocation)(void*);
    OrtStatus* (ORT_API_CALL* GetD3D12ResourceFromAllocation)(
        OrtAllocator*, void*, ID3D12Resource**);
};

// D3D11 capture texture -> shared D3D12 texture -> D3D12 compute NCHW FP32
// buffer -> ORT DirectML device tensor. All frame pixels remain GPU-resident;
// the caller is responsible for ordering the D3D11 producer before dispatch.
class DmlGpuInput {
    template<typename T> using ComPtr = Microsoft::WRL::ComPtr<T>;
    ComPtr<ID3D12Device> device_;
    ComPtr<ID3D12CommandQueue> queue_;
    const OrtDmlApiV1* api_=nullptr;
    int side_=0;
    ComPtr<ID3D12Resource> tensor_;
    void* allocation_=nullptr;
    ComPtr<ID3D12DescriptorHeap> descriptors_;
    ComPtr<ID3D12RootSignature> root_;
    ComPtr<ID3D12PipelineState> pipeline_;
    ComPtr<ID3D12CommandAllocator> allocator_;
    ComPtr<ID3D12GraphicsCommandList> list_;
    UINT descriptorIncrement_=0;
    struct SharedTextureEntry {
        ComPtr<ID3D11Texture2D> owner;
        ComPtr<ID3D12Resource> resource;
    };
    std::unordered_map<ID3D11Texture2D*,SharedTextureEntry> sharedTextures_;

    static void check(HRESULT hr,const char* what) {
        if(FAILED(hr))throw std::runtime_error(std::string(what)+" HRESULT="+
            std::to_string(static_cast<unsigned long>(hr)));
    }
    ID3D12Resource* openTexture(ID3D11Texture2D* texture) {
        auto it=sharedTextures_.find(texture);
        if(it!=sharedTextures_.end())return it->second.resource.Get();
        D3D11_TEXTURE2D_DESC td{};texture->GetDesc(&td);
        if(td.Format!=DXGI_FORMAT_B8G8R8A8_UNORM||td.SampleDesc.Count!=1||
           !(td.MiscFlags&D3D11_RESOURCE_MISC_SHARED_NTHANDLE))
            throw std::runtime_error("DML GPU input requires a shared BGRA8 single-sample D3D11 texture");
        ComPtr<IDXGIResource1> dxgi;
        check(texture->QueryInterface(IID_PPV_ARGS(&dxgi)),"Query IDXGIResource1");
        HANDLE handle=nullptr;
        check(dxgi->CreateSharedHandle(nullptr,DXGI_SHARED_RESOURCE_READ,nullptr,&handle),
              "Create D3D11 shared texture handle");
        ComPtr<ID3D12Resource> opened;
        HRESULT hr=device_->OpenSharedHandle(handle,IID_PPV_ARGS(&opened));
        CloseHandle(handle);
        check(hr,"Open D3D11 texture in D3D12");
        SharedTextureEntry entry;
        entry.owner=texture;
        entry.resource=std::move(opened);
        auto inserted=sharedTextures_.emplace(texture,std::move(entry));
        return inserted.first->second.resource.Get();
    }
    void createPipeline() {
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors=2;
        hd.Flags=D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        check(device_->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&descriptors_)),
              "Create DML input descriptor heap");
        descriptorIncrement_=device_->GetDescriptorHandleIncrementSize(hd.Type);

        D3D12_DESCRIPTOR_RANGE ranges[2]{};
        ranges[0].RangeType=D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        ranges[0].NumDescriptors=1;ranges[0].BaseShaderRegister=0;
        ranges[0].OffsetInDescriptorsFromTableStart=D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
        ranges[1].RangeType=D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        ranges[1].NumDescriptors=1;ranges[1].BaseShaderRegister=0;
        ranges[1].OffsetInDescriptorsFromTableStart=D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
        D3D12_ROOT_PARAMETER params[3]{};
        for(int i=0;i<2;++i){
            params[i].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[i].DescriptorTable.NumDescriptorRanges=1;
            params[i].DescriptorTable.pDescriptorRanges=&ranges[i];
            params[i].ShaderVisibility=D3D12_SHADER_VISIBILITY_ALL;
        }
        params[2].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[2].Constants.ShaderRegister=0;
        params[2].Constants.RegisterSpace=0;
        params[2].Constants.Num32BitValues=4;
        params[2].ShaderVisibility=D3D12_SHADER_VISIBILITY_ALL;
        D3D12_ROOT_SIGNATURE_DESC rs{};
        rs.NumParameters=3;rs.pParameters=params;
        rs.Flags=D3D12_ROOT_SIGNATURE_FLAG_NONE;
        ComPtr<ID3DBlob> serialized,errors;
        HRESULT hr=D3D12SerializeRootSignature(&rs,D3D_ROOT_SIGNATURE_VERSION_1,
            &serialized,&errors);
        if(FAILED(hr)){
            std::string detail=errors?std::string(static_cast<const char*>(errors->GetBufferPointer()),
                errors->GetBufferSize()):"";
            throw std::runtime_error("Serialize DML input root signature failed: "+detail);
        }
        check(device_->CreateRootSignature(0,serialized->GetBufferPointer(),
            serialized->GetBufferSize(),IID_PPV_ARGS(&root_)),"Create DML input root signature");
        static constexpr char shader[]=R"HLSL(
Texture2D<float4> sourceImage : register(t0);
RWStructuredBuffer<float> tensor : register(u0);
cbuffer Params : register(b0) { uint width; uint height; uint side; uint pad; };
[numthreads(8,8,1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= side || id.y >= side) return;
    uint2 p = uint2((id.x * width) / side, (id.y * height) / side);
    float4 c = sourceImage.Load(int3(p, 0));
    uint index = id.y * side + id.x;
    uint plane = side * side;
    tensor[index] = c.r;
    tensor[plane + index] = c.g;
    tensor[2 * plane + index] = c.b;
}
)HLSL";
        ComPtr<ID3DBlob> bytecode;
        check(D3DCompile(shader,sizeof(shader)-1,nullptr,nullptr,nullptr,"main","cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&bytecode,&errors),"Compile DML input shader");
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature=root_.Get();
        pd.CS.pShaderBytecode=bytecode->GetBufferPointer();
        pd.CS.BytecodeLength=bytecode->GetBufferSize();
        check(device_->CreateComputePipelineState(&pd,IID_PPV_ARGS(&pipeline_)),
              "Create DML input compute pipeline");
        check(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE,
            IID_PPV_ARGS(&allocator_)),"Create DML input command allocator");
        check(device_->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_COMPUTE,
            allocator_.Get(),pipeline_.Get(),IID_PPV_ARGS(&list_)),
            "Create DML input command list");
        check(list_->Close(),"Close initial DML input command list");

        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.ViewDimension=D3D12_UAV_DIMENSION_BUFFER;
        uav.Format=DXGI_FORMAT_UNKNOWN;
        uav.Buffer.NumElements=static_cast<UINT>(side_)*side_*3;
        uav.Buffer.StructureByteStride=sizeof(float);
        auto cpu=descriptors_->GetCPUDescriptorHandleForHeapStart();
        cpu.ptr+=descriptorIncrement_;
        device_->CreateUnorderedAccessView(tensor_.Get(),nullptr,&uav,cpu);
    }
public:
    DmlGpuInput(ID3D12Device* device,ID3D12CommandQueue* queue,
        const OrtDmlApiV1* api,int side)
        :device_(device),queue_(queue),api_(api),side_(side) {
        if(!device||!queue||!api||!api->CreateGPUAllocationFromD3DResource||
           !api->FreeGPUAllocation||side<=0)
            throw std::invalid_argument("Invalid DML GPU input initialization");
        const UINT64 bytes=static_cast<UINT64>(side_)*side_*3*sizeof(float);
        D3D12_HEAP_PROPERTIES hp{};hp.Type=D3D12_HEAP_TYPE_DEFAULT;
        hp.CreationNodeMask=1;hp.VisibleNodeMask=1;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;rd.Width=bytes;
        rd.Height=1;rd.DepthOrArraySize=1;rd.MipLevels=1;
        rd.SampleDesc.Count=1;rd.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        rd.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        check(device_->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&rd,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS,nullptr,IID_PPV_ARGS(&tensor_)),
            "Create DML input tensor buffer");
        Ort::ThrowOnError(api_->CreateGPUAllocationFromD3DResource(tensor_.Get(),&allocation_));
        try{createPipeline();}catch(...){
            if(allocation_){auto s=api_->FreeGPUAllocation(allocation_);if(s)Ort::GetApi().ReleaseStatus(s);allocation_=nullptr;}
            throw;
        }
    }
    ~DmlGpuInput() {
        sharedTextures_.clear();
        if(allocation_){
            auto s=api_->FreeGPUAllocation(allocation_);
            if(s)Ort::GetApi().ReleaseStatus(s);
            allocation_=nullptr;
        }
    }
    void* allocation() const noexcept{return allocation_;}
    double dispatch(ID3D11Texture2D* texture,UINT width,UINT height) {
        if(!texture||!width||!height)throw std::invalid_argument("Empty DML GPU input texture");
        auto* source=openTexture(texture);
        D3D12_RESOURCE_DESC desc=source->GetDesc();
        if(desc.Dimension!=D3D12_RESOURCE_DIMENSION_TEXTURE2D||
           desc.Width!=width||desc.Height!=height)
            throw std::runtime_error("DML shared texture dimensions changed");
        using clock=std::chrono::steady_clock;
        const auto started=clock::now();
        check(allocator_->Reset(),"Reset DML input allocator");
        check(list_->Reset(allocator_.Get(),pipeline_.Get()),"Reset DML input command list");
        D3D12_RESOURCE_BARRIER toRead{};
        toRead.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        toRead.Transition.pResource=source;
        toRead.Transition.Subresource=D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        toRead.Transition.StateBefore=D3D12_RESOURCE_STATE_COMMON;
        toRead.Transition.StateAfter=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        list_->ResourceBarrier(1,&toRead);
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
        srv.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels=1;
        auto cpu=descriptors_->GetCPUDescriptorHandleForHeapStart();
        device_->CreateShaderResourceView(source,&srv,cpu);
        ID3D12DescriptorHeap* heaps[]={descriptors_.Get()};
        list_->SetDescriptorHeaps(1,heaps);
        list_->SetComputeRootSignature(root_.Get());
        list_->SetPipelineState(pipeline_.Get());
        auto gpu=descriptors_->GetGPUDescriptorHandleForHeapStart();
        list_->SetComputeRootDescriptorTable(0,gpu);
        auto uavGpu=gpu;uavGpu.ptr+=descriptorIncrement_;
        list_->SetComputeRootDescriptorTable(1,uavGpu);
        const UINT constants[4]={width,height,static_cast<UINT>(side_),0};
        list_->SetComputeRoot32BitConstants(2,4,constants,0);
        list_->Dispatch((static_cast<UINT>(side_)+7)/8,
            (static_cast<UINT>(side_)+7)/8,1);
        D3D12_RESOURCE_BARRIER barriers[2]{};
        barriers[0].Type=D3D12_RESOURCE_BARRIER_TYPE_UAV;
        barriers[0].UAV.pResource=tensor_.Get();
        barriers[1].Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barriers[1].Transition.pResource=source;
        barriers[1].Transition.Subresource=D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barriers[1].Transition.StateBefore=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        barriers[1].Transition.StateAfter=D3D12_RESOURCE_STATE_COMMON;
        list_->ResourceBarrier(2,barriers);
        check(list_->Close(),"Close DML input command list");
        ID3D12CommandList* lists[]={list_.Get()};
        queue_->ExecuteCommandLists(1,lists);
        return std::chrono::duration<double,std::milli>(clock::now()-started).count();
    }
};
