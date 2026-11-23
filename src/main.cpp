#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <windows.graphics.capture.interop.h>
#include <Windows.Graphics.DirectX.Direct3D11.interop.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <vector>
using namespace winrt;
using namespace winrt::Windows::Graphics::Capture;
using namespace winrt::Windows::Graphics::DirectX;
using namespace winrt::Windows::Graphics::DirectX::Direct3D11;
struct Monitor { HMONITOR h{}; RECT r{}; bool primary{}; std::wstring name; };
std::vector<Monitor> monitors() {
    std::vector<Monitor> m;
    EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR h,HDC,LPRECT,LPARAM l)->BOOL {
        MONITORINFOEXW i{}; i.cbSize=sizeof(i);
        if(GetMonitorInfoW(h,reinterpret_cast<LPMONITORINFO>(&i))) {
            auto* p=reinterpret_cast<std::vector<Monitor>*>(l);
            p->push_back({h,i.rcMonitor,(i.dwFlags&MONITORINFOF_PRIMARY)!=0,i.szDevice});
        }
        return TRUE;
    },reinterpret_cast<LPARAM>(&m));
    return m;
}
class Engine {
    winrt::com_ptr<ID3D11Device> dev;
    winrt::com_ptr<ID3D11DeviceContext> ctx;
    winrt::com_ptr<ID3D11Texture2D> stage;
    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice rtdev{nullptr};
    GraphicsCaptureItem item{nullptr};
    Direct3D11CaptureFramePool pool{nullptr};
    GraphicsCaptureSession session{nullptr};
    winrt::event_token token{};
    bool subscribed=false;
    HWND wnd{};
    std::atomic<int> size{416};
    int offx=0,offy=0;
    UINT tw=0,th=0;
    DXGI_FORMAT fmt=DXGI_FORMAT_UNKNOWN;
    std::mutex mtx;
    std::vector<uint8_t> pixels;
    int pw=0,ph=0,fw=0,fh=0;
    double fps=0,ms=0;
    std::chrono::steady_clock::time_point last{};
    std::atomic<bool> stopping{false};
    void setupDevice(HMONITOR target) {
        winrt::com_ptr<IDXGIAdapter1> selected;
        winrt::com_ptr<IDXGIFactory1> factory;
        check_hresult(CreateDXGIFactory1(__uuidof(IDXGIFactory1),factory.put_void()));
        for(UINT a=0;!selected;++a) {
            winrt::com_ptr<IDXGIAdapter1> adapter;
            auto hr=factory->EnumAdapters1(a,adapter.put());
            if(hr==DXGI_ERROR_NOT_FOUND)break;
            check_hresult(hr);
            for(UINT b=0;;++b) {
                winrt::com_ptr<IDXGIOutput> output;
                hr=adapter->EnumOutputs(b,output.put());
                if(hr==DXGI_ERROR_NOT_FOUND)break;
                check_hresult(hr);
                DXGI_OUTPUT_DESC d{};
                check_hresult(output->GetDesc(&d));
                if(d.Monitor==target){selected=adapter;break;}
            }
        }
        D3D_FEATURE_LEVEL fl{};
        D3D_FEATURE_LEVEL levels[]={D3D_FEATURE_LEVEL_11_1,D3D_FEATURE_LEVEL_11_0,D3D_FEATURE_LEVEL_10_1};
        auto create=[&](const D3D_FEATURE_LEVEL* lv,UINT count) {
            dev=nullptr;ctx=nullptr;
            return D3D11CreateDevice(selected?selected.get():nullptr,
                selected?D3D_DRIVER_TYPE_UNKNOWN:D3D_DRIVER_TYPE_HARDWARE,
                nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,lv,count,
                D3D11_SDK_VERSION,dev.put(),&fl,ctx.put());
        };
        HRESULT hr=create(levels,3);
        if(hr==E_INVALIDARG)hr=create(levels+1,2);
        check_hresult(hr);
        auto dxgi=dev.as<IDXGIDevice>();
        check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(),
            reinterpret_cast<::IInspectable**>(put_abi(rtdev))));
        winrt::com_ptr<IDXGIAdapter> actual;
        check_hresult(dxgi->GetAdapter(actual.put()));
        DXGI_ADAPTER_DESC d{};
        check_hresult(actual->GetDesc(&d));
        std::wcout<<L"Graphics adapter: "<<d.Description<<L"\n";
    }
    void ensure(UINT w,UINT h,DXGI_FORMAT f) {
        if(stage&&tw==w&&th==h&&fmt==f)return;
        stage=nullptr;
        D3D11_TEXTURE2D_DESC d{};
        d.Width=w;d.Height=h;d.MipLevels=1;d.ArraySize=1;
        d.Format=f;d.SampleDesc.Count=1;
        d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        check_hresult(dev->CreateTexture2D(&d,nullptr,stage.put()));
        tw=w;th=h;fmt=f;
    }
    void frame(Direct3D11CaptureFramePool const& sender,
        winrt::Windows::Foundation::IInspectable const&) {
        if(stopping.load())return;
        try {
            auto f=sender.TryGetNextFrame();
            if(!f)return;
            auto access=f.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            winrt::com_ptr<ID3D11Texture2D> src;
            check_hresult(access->GetInterface(__uuidof(ID3D11Texture2D),src.put_void()));
            D3D11_TEXTURE2D_DESC d{};
            src->GetDesc(&d);
            if(!d.Width||!d.Height||d.SampleDesc.Count!=1)return;
            UINT w=static_cast<UINT>(std::min(size.load(),static_cast<int>(d.Width)));
            UINT h=static_cast<UINT>(std::min(size.load(),static_cast<int>(d.Height)));
            int x=std::clamp((static_cast<int>(d.Width)-static_cast<int>(w))/2+offx,0,static_cast<int>(d.Width-w));
            int y=std::clamp((static_cast<int>(d.Height)-static_cast<int>(h))/2+offy,0,static_cast<int>(d.Height-h));
            ensure(w,h,d.Format);
            D3D11_BOX box{static_cast<UINT>(x),static_cast<UINT>(y),0,
                static_cast<UINT>(x)+w,static_cast<UINT>(y)+h,1};
            auto a=std::chrono::steady_clock::now();
            ctx->CopySubresourceRegion(stage.get(),0,0,0,0,src.get(),0,&box);
            D3D11_MAPPED_SUBRESOURCE map{};
            check_hresult(ctx->Map(stage.get(),0,D3D11_MAP_READ,0,&map));
            std::vector<uint8_t> out(static_cast<size_t>(w)*h*4);
            for(UINT row=0;row<h;++row)
                std::memcpy(out.data()+static_cast<size_t>(row)*w*4,
                    static_cast<const uint8_t*>(map.pData)+static_cast<size_t>(row)*map.RowPitch,w*4);
            ctx->Unmap(stage.get(),0);
            auto b=std::chrono::steady_clock::now();
            double elapsed=std::chrono::duration<double,std::milli>(b-a).count();
            std::lock_guard<std::mutex> lock(mtx);
            pixels.swap(out);pw=w;ph=h;fw=d.Width;fh=d.Height;
            ms=ms==0?elapsed:(0.1*elapsed+0.9*ms);
            if(last.time_since_epoch().count()) {
                double dt=std::chrono::duration<double>(b-last).count();
                if(dt>0) {double current=1.0/dt;fps=fps==0?current:0.1*current+0.9*fps;}
            }
            last=b;
            if(wnd)InvalidateRect(wnd,nullptr,FALSE);
        } catch(winrt::hresult_error const& e) {
            std::wcerr<<L"WGC frame error: "<<e.message().c_str()<<L"\n";
        } catch(...) {
            std::wcerr<<L"WGC frame error\n";
        }
    }
public:
    Engine(int s,int ox,int oy):size(std::clamp(s,64,1440)),offx(ox),offy(oy){}
    ~Engine(){stop();}
    void start(HWND h,Monitor const& monitor) {
        if(!GraphicsCaptureSession::IsSupported())throw std::runtime_error("Windows Graphics Capture unavailable");
        wnd=h;
        setupDevice(monitor.h);
        auto factory=get_activation_factory<GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
        check_hresult(factory->CreateForMonitor(monitor.h,guid_of<GraphicsCaptureItem>(),put_abi(item)));
        auto sz=item.Size();
        pool=Direct3D11CaptureFramePool::CreateFreeThreaded(rtdev,DirectXPixelFormat::B8G8R8A8UIntNormalized,2,sz);
        session=pool.CreateCaptureSession(item);
        session.IsCursorCaptureEnabled(false);
        token=pool.FrameArrived({this,&Engine::frame});
        subscribed=true;
        session.StartCapture();
    }
    void stop() {
        if(stopping.exchange(true))return;
        try {
            if(pool&&subscribed)pool.FrameArrived(token);
            if(session)session.Close();
            if(pool)pool.Close();
        }catch(...){}
    }
    void resize(int n){size=std::clamp(n,64,1440);}
    int roi() const{return size.load();}
    void title() {
        int w,h,r;double f,m;
        {std::lock_guard<std::mutex> l(mtx);w=fw;h=fh;r=pw;f=fps;m=ms;}
        std::wstringstream s;
        s<<L"WGC Monitor ROI | "<<w<<L"x"<<h<<L" | ROI "<<r
         <<L" | FPS "<<std::fixed<<std::setprecision(1)<<f
         <<L" | copy+readback "<<std::setprecision(2)<<m<<L" ms";
        SetWindowTextW(wnd,s.str().c_str());
    }
    void paint(HDC dc,RECT const& rc) {
        FillRect(dc,&rc,static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        std::lock_guard<std::mutex> l(mtx);
        if(pixels.empty()) {
            SetBkMode(dc,TRANSPARENT);SetTextColor(dc,RGB(255,255,255));
            RECT r=rc;DrawTextW(dc,L"Waiting for capture frame...",-1,&r,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
            return;
        }
        BITMAPINFO bi{};
        bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth=pw;bi.bmiHeader.biHeight=-ph;
        bi.bmiHeader.biPlanes=1;bi.bmiHeader.biBitCount=32;bi.bmiHeader.biCompression=BI_RGB;
        SetStretchBltMode(dc,COLORONCOLOR);
        StretchDIBits(dc,0,0,rc.right-rc.left,rc.bottom-rc.top,
            0,0,pw,ph,pixels.data(),&bi,DIB_RGB_COLORS,SRCCOPY);
        SetBkMode(dc,TRANSPARENT);SetTextColor(dc,RGB(255,255,0));
        RECT label{8,8,rc.right-8,40};
        DrawTextW(dc,L"1=256  2=320  3=416  +/- size  S=save  ESC=exit",-1,&label,DT_SINGLELINE);
    }
    bool save() {
        std::lock_guard<std::mutex> l(mtx);
        if(pixels.empty())return false;
        std::filesystem::create_directories(L"captures");
        SYSTEMTIME st{};GetLocalTime(&st);
        std::wstringstream n;
        n<<L"captures\\roi_"<<st.wYear<<st.wMonth<<st.wDay<<L"_"
         <<st.wHour<<st.wMinute<<st.wSecond<<L".bmp";
        BITMAPFILEHEADER a{};BITMAPINFOHEADER b{};
        a.bfType=0x4D42;a.bfOffBits=sizeof(a)+sizeof(b);
        a.bfSize=a.bfOffBits+static_cast<DWORD>(pixels.size());
        b.biSize=sizeof(b);b.biWidth=pw;b.biHeight=-ph;b.biPlanes=1;
        b.biBitCount=32;b.biCompression=BI_RGB;b.biSizeImage=static_cast<DWORD>(pixels.size());
        std::ofstream f(std::filesystem::path(n.str()),std::ios::binary);
        if(!f)return false;
        f.write(reinterpret_cast<char*>(&a),sizeof(a));
        f.write(reinterpret_cast<char*>(&b),sizeof(b));
        f.write(reinterpret_cast<char*>(pixels.data()),static_cast<std::streamsize>(pixels.size()));
        return f.good();
    }
};
Engine* engine=nullptr;
LRESULT CALLBACK WindowProc(HWND w,UINT m,WPARAM p,LPARAM l) {
    switch(m) {
    case WM_PAINT: {
        PAINTSTRUCT ps{};HDC dc=BeginPaint(w,&ps);
        RECT r{};GetClientRect(w,&r);
        if(engine)engine->paint(dc,r);
        EndPaint(w,&ps);return 0;
    }
    case WM_KEYDOWN:
        if(engine) {
            if(p=='1')engine->resize(256);
            else if(p=='2')engine->resize(320);
            else if(p=='3')engine->resize(416);
            else if(p==VK_OEM_PLUS||p==VK_ADD)engine->resize(engine->roi()+32);
            else if(p==VK_OEM_MINUS||p==VK_SUBTRACT)engine->resize(engine->roi()-32);
            else if(p=='S')MessageBoxW(w,engine->save()?L"Saved ROI BMP in captures folder.":L"No frame to save.",L"Capture",MB_OK);
            else if(p==VK_ESCAPE)DestroyWindow(w);
        }
        return 0;
    case WM_TIMER:if(engine)engine->title();return 0;
    case WM_DESTROY:PostQuitMessage(0);return 0;
    }
    return DefWindowProcW(w,m,p,l);
}
int wmain(int argc,wchar_t** argv) {
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        auto ms=monitors();if(ms.empty())throw std::runtime_error("No monitors detected");
        int monitor=0,roi=416,ox=0,oy=0;
        for(int i=0;i<static_cast<int>(ms.size());++i)if(ms[i].primary)monitor=i;
        bool list=false;
        for(int i=1;i<argc;++i) {
            std::wstring a=argv[i];
            if(a==L"--list-monitors")list=true;
            else if(a==L"--monitor"&&i+1<argc)monitor=std::stoi(argv[++i]);
            else if(a==L"--roi"&&i+1<argc)roi=std::stoi(argv[++i]);
            else if(a==L"--offset-x"&&i+1<argc)ox=std::stoi(argv[++i]);
            else if(a==L"--offset-y"&&i+1<argc)oy=std::stoi(argv[++i]);
            else throw std::runtime_error("Invalid command-line arguments");
        }
        for(size_t i=0;i<ms.size();++i)
            std::wcout<<i<<L": "<<ms[i].name<<L" "<<ms[i].r.right-ms[i].r.left<<L"x"
                <<ms[i].r.bottom-ms[i].r.top<<(ms[i].primary?L" [primary]":L"")<<L"\n";
        if(list)return 0;
        if(monitor<0||monitor>=static_cast<int>(ms.size()))throw std::runtime_error("Bad monitor index");
        const wchar_t* cls=L"WGCMonitorROIWindow";
        WNDCLASSW wc{};wc.lpfnWndProc=WindowProc;wc.hInstance=GetModuleHandleW(nullptr);
        wc.lpszClassName=cls;wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
        if(!RegisterClassW(&wc))throw std::runtime_error("RegisterClassW failed");
        HWND window=CreateWindowW(cls,L"WGC Monitor ROI",WS_OVERLAPPEDWINDOW|WS_VISIBLE,
            ms[monitor].r.left+20,ms[monitor].r.top+20,760,620,
            nullptr,nullptr,wc.hInstance,nullptr);
        if(!window)throw std::runtime_error("CreateWindowW failed");
        Engine e(roi,ox,oy);engine=&e;e.start(window,ms[monitor]);
        SetTimer(window,1,350,nullptr);
        MSG msg{};
        while(GetMessageW(&msg,nullptr,0,0)>0){TranslateMessage(&msg);DispatchMessageW(&msg);}
        KillTimer(window,1);e.stop();engine=nullptr;
        return 0;
    }catch(winrt::hresult_error const& e){
        MessageBoxW(nullptr,e.message().c_str(),L"WGC error",MB_OK|MB_ICONERROR);return 2;
    }catch(std::exception const& e){
        MessageBoxA(nullptr,e.what(),"WGC error",MB_OK|MB_ICONERROR);return 1;
    }
}