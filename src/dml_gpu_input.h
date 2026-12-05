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

// D3D11 packed FP32 NCHW -> one GPU copy to linear DirectML input.
// No D3D12 preprocessing shader; retain imported texture and tensor allocation.
class DmlGpuInput {
    template<typename T> using ComPtr=Microsoft::WRL::ComPtr<T>;
    ComPtr<ID3D12Device> device_;
    ComPtr<ID3D12CommandQueue> queue_;
    const OrtDmlApiV1* api_=nullptr;
    int side_=0;
    ComPtr<ID3D12Resource> tensor_,source_;
    ComPtr<ID3D11Texture2D> sourceOwner_;
    ComPtr<ID3D12CommandAllocator> allocator_;
    ComPtr<ID3D12GraphicsCommandList> list_;
    ComPtr<ID3D12Fence> fence_;
    UINT64 submitted_=0;
    struct Event { HANDLE h=nullptr; ~Event(){if(h)CloseHandle(h);} } event_;
    void* allocation_=nullptr;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint_{};
    static void check(HRESULT hr,const char* what) {
        if(FAILED(hr))throw std::runtime_error(std::string(what)+" HRESULT="+std::to_string(static_cast<unsigned long>(hr)));
    }
    void openPacked(ID3D11Texture2D* packed) {
        if(sourceOwner_.Get()==packed&&source_)return;
        waitForCopy();
        D3D11_TEXTURE2D_DESC td{};packed->GetDesc(&td);
        if(td.Width!=256||td.Height!=static_cast<UINT>(side_*side_*3/256)||
           td.Format!=DXGI_FORMAT_R32_FLOAT||td.SampleDesc.Count!=1||
           !(td.MiscFlags&D3D11_RESOURCE_MISC_SHARED_NTHANDLE))throw std::runtime_error("Invalid packed FP32 input texture");
        ComPtr<IDXGIResource1> dxgi;
        check(packed->QueryInterface(IID_PPV_ARGS(&dxgi)),"Query packed IDXGIResource1");
        HANDLE h=nullptr;
        check(dxgi->CreateSharedHandle(nullptr,DXGI_SHARED_RESOURCE_READ,nullptr,&h),"Share packed D3D11 FP32 texture");
        ComPtr<ID3D12Resource> opened;
        HRESULT hr=device_->OpenSharedHandle(h,IID_PPV_ARGS(&opened));CloseHandle(h);
        check(hr,"Open D3D11 packed tensor in D3D12");
        const auto rd=opened->GetDesc();
        if(rd.Dimension!=D3D12_RESOURCE_DIMENSION_TEXTURE2D||rd.Width!=td.Width||
           rd.Height!=td.Height||rd.Format!=td.Format||rd.DepthOrArraySize!=1||rd.MipLevels!=1)
            throw std::runtime_error("Opened packed tensor layout mismatch");
        UINT rows=0;UINT64 rowBytes=0,total=0;
        device_->GetCopyableFootprints(&rd,0,1,0,&footprint_,&rows,&rowBytes,&total);
        const UINT64 expected=static_cast<UINT64>(side_)*side_*3*sizeof(float);
        if(rows!=td.Height||rowBytes!=td.Width*sizeof(float)||footprint_.Footprint.RowPitch!=rowBytes||
           footprint_.Offset!=0||total!=expected)throw std::runtime_error("Packed FP32 tensor is not contiguous");
        source_=std::move(opened);sourceOwner_=packed;
    }
    static D3D12_RESOURCE_BARRIER transition(ID3D12Resource* r,D3D12_RESOURCE_STATES before,D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER b{};b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource=r;b.Transition.Subresource=D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore=before;b.Transition.StateAfter=after;return b;
    }
public:
    DmlGpuInput(ID3D12Device* device,ID3D12CommandQueue* queue,const OrtDmlApiV1* api,int side)
        :device_(device),queue_(queue),api_(api),side_(side) {
        if(!device||!queue||!api||!api->CreateGPUAllocationFromD3DResource||!api->FreeGPUAllocation||
           side<=0||(static_cast<UINT64>(side)*side*3)%256!=0)throw std::invalid_argument("Invalid DML packed input");
        const UINT64 bytes=static_cast<UINT64>(side_)*side_*3*sizeof(float);
        D3D12_HEAP_PROPERTIES hp{};hp.Type=D3D12_HEAP_TYPE_DEFAULT;hp.CreationNodeMask=1;hp.VisibleNodeMask=1;
        D3D12_RESOURCE_DESC rd{};rd.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;rd.Width=bytes;
        rd.Height=1;rd.DepthOrArraySize=1;rd.MipLevels=1;rd.SampleDesc.Count=1;
        rd.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;rd.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        check(device_->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&rd,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
            nullptr,IID_PPV_ARGS(&tensor_)),"Create persistent DML tensor");
        check(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE,IID_PPV_ARGS(&allocator_)),"Create bridge allocator");
        check(device_->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_COMPUTE,allocator_.Get(),nullptr,IID_PPV_ARGS(&list_)),"Create bridge list");
        check(list_->Close(),"Close initial bridge list");
        check(device_->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence_)),"Create bridge fence");
        event_.h=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        if(!event_.h)throw std::runtime_error("Create bridge completion event failed");
        Ort::ThrowOnError(api_->CreateGPUAllocationFromD3DResource(tensor_.Get(),&allocation_));
    }
    ~DmlGpuInput() {
        try{waitForCopy();}catch(...){}
        if(allocation_){auto s=api_->FreeGPUAllocation(allocation_);if(s)Ort::GetApi().ReleaseStatus(s);}
    }
    void* allocation() const noexcept{return allocation_;}
    void waitForCopy() {
        if(!submitted_)return;
        UINT64 complete=fence_->GetCompletedValue();
        if(complete==UINT64_MAX)throw std::runtime_error("DML bridge device removed");
        if(complete<submitted_){
            check(fence_->SetEventOnCompletion(submitted_,event_.h),"Set bridge completion event");
            if(WaitForSingleObject(event_.h,2000)!=WAIT_OBJECT_0)throw std::runtime_error("DML bridge copy timeout");
            complete=fence_->GetCompletedValue();
            if(complete==UINT64_MAX||complete<submitted_)throw std::runtime_error("Invalid bridge completion");
        }
    }
    double dispatch(ID3D11Texture2D* packed) {
        if(!packed)throw std::invalid_argument("Missing packed D3D11 tensor");
        using clock=std::chrono::steady_clock;const auto start=clock::now();
        waitForCopy();openPacked(packed);
        check(allocator_->Reset(),"Reset bridge allocator");
        check(list_->Reset(allocator_.Get(),nullptr),"Reset bridge list");
        D3D12_RESOURCE_BARRIER before[]={transition(source_.Get(),D3D12_RESOURCE_STATE_COMMON,D3D12_RESOURCE_STATE_COPY_SOURCE),
            transition(tensor_.Get(),D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_DEST)};
        list_->ResourceBarrier(2,before);
        D3D12_TEXTURE_COPY_LOCATION src{},dst{};
        src.pResource=source_.Get();src.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;src.SubresourceIndex=0;
        dst.pResource=tensor_.Get();dst.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;dst.PlacedFootprint=footprint_;
        list_->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
        D3D12_RESOURCE_BARRIER after[]={transition(source_.Get(),D3D12_RESOURCE_STATE_COPY_SOURCE,D3D12_RESOURCE_STATE_COMMON),
            transition(tensor_.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_UNORDERED_ACCESS)};
        list_->ResourceBarrier(2,after);
        check(list_->Close(),"Close bridge list");
        ID3D12CommandList* lists[]={list_.Get()};queue_->ExecuteCommandLists(1,lists);
        check(queue_->Signal(fence_.Get(),++submitted_),"Signal bridge completion");
        return std::chrono::duration<double,std::milli>(clock::now()-start).count();
    }
};
