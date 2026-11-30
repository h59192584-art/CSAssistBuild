#include "../src/gpu_preprocess.h"
#include <iostream>
int main(){
    try {
        winrt::com_ptr<ID3D11Device> dev;winrt::com_ptr<ID3D11DeviceContext> ctx;
        D3D_FEATURE_LEVEL requested=D3D_FEATURE_LEVEL_11_0,actual{};
        HRESULT hr=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,&requested,1,D3D11_SDK_VERSION,dev.put(),&actual,ctx.put());if(FAILED(hr)){std::cerr<<"WARP device unavailable; hardware shader test skipped\n";return 77;}
        std::mutex mu;
        for(int side:{256,320,416,512,640}) {GpuPreprocessor gpu(dev.get(),ctx.get(),side,2);for(int id=0;id<2;++id)gpu.selfTest(mu,id);}
        std::cout<<"D3D11 WARP shader validation passed (3 sizes, 2 slots)\n";return 0;
    }catch(winrt::hresult_error const& e){std::wcerr<<e.message().c_str()<<L"\n";return 1;}catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
