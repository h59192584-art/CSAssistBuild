#define NOMINMAX
#include <windows.h>
#include <wrl/client.h>
#include <dxgi1_6.h>
#include <d3d12.h>
#include <DirectML.h>
#include <onnxruntime_cxx_api.h>
#if __has_include(<dml_provider_factory.h>)
#include <dml_provider_factory.h>
#else
#include <onnxruntime/dml_provider_factory.h>
#endif
#include <array>
#include <vector>
#include <string>
#include <iostream>
#include <stdexcept>
#include <cmath>
#include <chrono>
using Microsoft::WRL::ComPtr;
static void check(HRESULT h){if(FAILED(h))throw std::runtime_error("HRESULT="+std::to_string(static_cast<unsigned long>(h)));}
struct Allocation {
  const OrtDmlApi* api; void* p=nullptr;
  ~Allocation(){if(p){auto s=api->FreeGPUAllocation(p);if(s)Ort::GetApi().ReleaseStatus(s);}}
};
struct Event {HANDLE h=CreateEventW(nullptr,FALSE,FALSE,nullptr);~Event(){if(h)CloseHandle(h);}};
int wmain(int argc,wchar_t** argv){
 try{
  if(argc!=2)throw std::runtime_error("Usage: dml_interop_lab.exe synthetic.onnx");
  ComPtr<IDXGIFactory4> factory;check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
  ComPtr<IDXGIAdapter1> adapter;
  for(UINT i=0;;++i){
   ComPtr<IDXGIAdapter1> candidate;auto h=factory->EnumAdapters1(i,&candidate);
   if(h==DXGI_ERROR_NOT_FOUND)break;check(h);
   DXGI_ADAPTER_DESC1 d{};check(candidate->GetDesc1(&d));
   if(!(d.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)&&d.VendorId==0x8086&&std::wstring(d.Description).find(L"B580")!=std::wstring::npos){adapter=candidate;break;}
  }
  if(!adapter)throw std::runtime_error("Intel Arc B580 not found; no fallback selected");
  DXGI_ADAPTER_DESC1 desc{};check(adapter->GetDesc1(&desc));std::wcout<<L"Adapter="<<desc.Description<<std::endl;
  ComPtr<ID3D12Device> dev;check(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&dev)));
  D3D12_COMMAND_QUEUE_DESC qd{};qd.Type=D3D12_COMMAND_LIST_TYPE_DIRECT;
  ComPtr<ID3D12CommandQueue> queue;check(dev->CreateCommandQueue(&qd,IID_PPV_ARGS(&queue)));
  ComPtr<IDMLDevice> dml;check(DMLCreateDevice(dev.Get(),DML_CREATE_DEVICE_FLAG_NONE,IID_PPV_ARGS(&dml)));
  Ort::Env env(ORT_LOGGING_LEVEL_WARNING,"offline_dml_interop");
  const OrtDmlApi* api=nullptr;Ort::ThrowOnError(Ort::GetApi().GetExecutionProviderApi("DML",ORT_API_VERSION,reinterpret_cast<const void**>(&api)));
  if(!api)throw std::runtime_error("DML EP API unavailable");
  Ort::SessionOptions opts;opts.DisableMemPattern();opts.SetExecutionMode(ORT_SEQUENTIAL);opts.SetGraphOptimizationLevel(ORT_ENABLE_ALL);opts.AddConfigEntry("session.disable_cpu_ep_fallback","1");
  Ort::ThrowOnError(api->SessionOptionsAppendExecutionProvider_DML1(opts,dml.Get(),queue.Get()));
  Ort::Session session(env,argv[1],opts);std::cout<<"ORT="<<OrtGetApiBase()->GetVersionString()<<std::endl;
  if(session.GetInputCount()!=1||session.GetOutputCount()!=1)throw std::runtime_error("wrong model signature");
  const std::array<int64_t,2> shape{1,16};constexpr UINT64 bytes=16*sizeof(float);
  for(bool input:{true,false}){
   auto t=input?session.GetInputTypeInfo(0):session.GetOutputTypeInfo(0);
   auto s=t.GetTensorTypeAndShapeInfo();
   if(s.GetElementType()!=ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT||s.GetShape()!=std::vector<int64_t>(shape.begin(),shape.end()))throw std::runtime_error("wrong tensor signature");
  }
  D3D12_HEAP_PROPERTIES hp{};hp.Type=D3D12_HEAP_TYPE_DEFAULT;hp.CreationNodeMask=1;hp.VisibleNodeMask=1;
  D3D12_RESOURCE_DESC rd{};rd.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;rd.Width=bytes;rd.Height=1;rd.DepthOrArraySize=1;rd.MipLevels=1;rd.SampleDesc.Count=1;rd.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;rd.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  ComPtr<ID3D12Resource> gpu;check(dev->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&rd,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&gpu)));
  D3D12_DESCRIPTOR_HEAP_DESC hd{};hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;hd.NumDescriptors=1;
  ComPtr<ID3D12DescriptorHeap> cpuHeap,gpuHeap;check(dev->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&cpuHeap)));hd.Flags=D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;check(dev->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&gpuHeap)));
  D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};ud.Format=DXGI_FORMAT_R32_FLOAT;ud.ViewDimension=D3D12_UAV_DIMENSION_BUFFER;ud.Buffer.NumElements=16;
  dev->CreateUnorderedAccessView(gpu.Get(),nullptr,&ud,cpuHeap->GetCPUDescriptorHandleForHeapStart());
  dev->CreateUnorderedAccessView(gpu.Get(),nullptr,&ud,gpuHeap->GetCPUDescriptorHandleForHeapStart());
  ComPtr<ID3D12CommandAllocator> ca;check(dev->CreateCommandAllocator(qd.Type,IID_PPV_ARGS(&ca)));
  ComPtr<ID3D12GraphicsCommandList> cl;check(dev->CreateCommandList(0,qd.Type,ca.Get(),nullptr,IID_PPV_ARGS(&cl)));check(cl->Close());
  ComPtr<ID3D12Fence> fence;check(dev->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)));Event event;if(!event.h)throw std::runtime_error("event failed");UINT64 seq=0;
  auto wait=[&](){check(queue->Signal(fence.Get(),++seq));check(fence->SetEventOnCompletion(seq,event.h));if(WaitForSingleObject(event.h,10000)!=WAIT_OBJECT_0)throw std::runtime_error("GPU wait timed out");check(dev->GetDeviceRemovedReason());};
  Allocation alloc{api};Ort::ThrowOnError(api->CreateGPUAllocationFromD3DResource(gpu.Get(),&alloc.p));
  Ort::MemoryInfo dmi("DML",OrtDeviceAllocator,0,OrtMemTypeDefault);
  auto cpu=Ort::MemoryInfo::CreateCpu(OrtArenaAllocator,OrtMemTypeDefault);
  auto x=Ort::Value::CreateTensor(dmi,alloc.p,bytes,shape.data(),shape.size(),ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT);
  std::array<float,16> output{};
  auto y=Ort::Value::CreateTensor<float>(cpu,output.data(),output.size(),shape.data(),shape.size());
  Ort::AllocatorWithDefaultOptions a;auto xn=session.GetInputNameAllocated(0,a);auto yn=session.GetOutputNameAllocated(0,a);
  Ort::IoBinding binding(session);Ort::RunOptions run;
  for(int frame=0;frame<20;++frame){
   const float v=float(frame)-10.0f;
   check(ca->Reset());check(cl->Reset(ca.Get(),nullptr));
   D3D12_RESOURCE_BARRIER b{};b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;b.Transition.pResource=gpu.Get();b.Transition.Subresource=D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;b.Transition.StateBefore=D3D12_RESOURCE_STATE_COMMON;b.Transition.StateAfter=D3D12_RESOURCE_STATE_UNORDERED_ACCESS;cl->ResourceBarrier(1,&b);
   ID3D12DescriptorHeap* heaps[]={gpuHeap.Get()};cl->SetDescriptorHeaps(1,heaps);
   const float values[4]={v,v,v,v};cl->ClearUnorderedAccessViewFloat(gpuHeap->GetGPUDescriptorHandleForHeapStart(),cpuHeap->GetCPUDescriptorHandleForHeapStart(),gpu.Get(),values,0,nullptr);
   b.Transition.StateBefore=D3D12_RESOURCE_STATE_UNORDERED_ACCESS;b.Transition.StateAfter=D3D12_RESOURCE_STATE_COMMON;cl->ResourceBarrier(1,&b);check(cl->Close());
   ID3D12CommandList* lists[]={cl.Get()};queue->ExecuteCommandLists(1,lists);wait();
   if(frame==0){binding.BindInput(xn.get(),x);binding.BindOutput(yn.get(),y);binding.SynchronizeInputs();}
   output.fill(NAN);session.Run(run,binding);binding.SynchronizeOutputs();wait();
   for(float z:output)if(!std::isfinite(z)||std::abs(z-(v+2.0f))>1e-5f)throw std::runtime_error("incorrect/stale result at frame "+std::to_string(frame));
   std::cout<<"PASS frame="<<frame<<" first="<<output[0]<<std::endl;
  }
  binding.ClearBoundInputs();binding.ClearBoundOutputs();std::cout<<"PASS: 20 GPU-generated inputs, persistent binding, independent analytic reference"<<std::endl;return 0;
 }catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<std::endl;return 1;}
}
