#include "../src/gpu_preprocess.h"
#include <iostream>
int main(){
    try {
        winrt::com_ptr<ID3D11Device> dev;winrt::com_ptr<ID3D11DeviceContext> ctx;
        D3D_FEATURE_LEVEL requested=D3D_FEATURE_LEVEL_11_0,actual{};
        HRESULT hr=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,&requested,1,D3D11_SDK_VERSION,dev.put(),&actual,ctx.put());if(FAILED(hr)){std::cerr<<"WARP device unavailable; hardware shader test skipped\n";return 77;}
        std::mutex mu;
        for(const std::string mode:{"query","auto"})for(int side:{256,320,416,512,640}) {for(bool cache:{false,true}){GpuPreprocessor gpu(dev.get(),ctx.get(),side,2,mode,cache);for(int pass=0;pass<2;++pass)for(int id=0;id<2;++id){
            std::vector<float> first;gpu.selfTest(mu,id,&first);
            const auto expected=gpu.writeAlternateTestPattern(mu,id);
            if(first.size()!=expected.size()||gpuDiagnosticHashFloats(first)==gpuDiagnosticHashFloats(expected))throw std::runtime_error("startup patterns not distinct");
            D3D11_BUFFER_DESC bd{};gpu.buffer(id)->GetDesc(&bd);bd.Usage=D3D11_USAGE_STAGING;bd.BindFlags=0;bd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            winrt::com_ptr<ID3D11Buffer> staging;winrt::check_hresult(dev->CreateBuffer(&bd,nullptr,staging.put()));
            std::vector<float> actual(expected.size());
            {std::lock_guard<std::mutex> lk(mu);ctx->CopyResource(staging.get(),gpu.buffer(id));D3D11_MAPPED_SUBRESOURCE mapped{};winrt::check_hresult(ctx->Map(staging.get(),0,D3D11_MAP_READ,0,&mapped));std::memcpy(actual.data(),mapped.pData,actual.size()*sizeof(float));ctx->Unmap(staging.get(),0);}
            const auto match=compareGpuRemoteTensorInput(actual,expected,0);
            if(!match.valid||!match.matches)throw std::runtime_error("alternate pattern mismatch");
        }std::cout<<"mode="<<gpu.syncMode()<<" side="<<side<<" cache="<<cache<<" passed\n";}}
        for(int count:{4,8}){GpuPreprocessor gpu(dev.get(),ctx.get(),256,count,"query");for(int id=0;id<count;++id){gpu.selfTest(mu,id);for(int prev=0;prev<id;++prev)if(gpu.buffer(id)==gpu.buffer(prev))throw std::runtime_error("GPU slot buffer alias");}bool rejected=false;try{gpu.buffer(count);}catch(const std::out_of_range&){rejected=true;}if(!rejected)throw std::runtime_error("Inactive GPU slot accepted");}
        std::cout<<"D3D11 WARP shader validation passed (5 sizes; 2/4/8 slots)\n";return 0;
    }catch(winrt::hresult_error const& e){std::wcerr<<e.message().c_str()<<L"\n";return 1;}catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
