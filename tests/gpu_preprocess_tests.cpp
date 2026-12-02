#include "../src/gpu_preprocess.h"
#include <iostream>
int main(){
    try {
        winrt::com_ptr<ID3D11Device> dev;winrt::com_ptr<ID3D11DeviceContext> ctx;
        D3D_FEATURE_LEVEL requested=D3D_FEATURE_LEVEL_11_0,actual{};
        HRESULT hr=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,&requested,1,D3D11_SDK_VERSION,dev.put(),&actual,ctx.put());if(FAILED(hr)){std::cerr<<"WARP device unavailable; hardware shader test skipped\n";return 77;}
        std::mutex mu;
        for(const std::string mode:{"query","auto"})for(int side:{256,320,416,512,640}) {for(bool cache:{false,true}){GpuPreprocessor gpu(dev.get(),ctx.get(),side,2,mode,cache);for(int pass=0;pass<2;++pass)for(int id=0;id<2;++id)gpu.selfTest(mu,id);std::cout<<"mode="<<gpu.syncMode()<<" side="<<side<<" cache="<<cache<<" passed\n";}}
        std::cout<<"D3D11 WARP shader validation passed (5 sizes, 2 slots, query and auto)\n";return 0;
    }catch(winrt::hresult_error const& e){std::wcerr<<e.message().c_str()<<L"\n";return 1;}catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
