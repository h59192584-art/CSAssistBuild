#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <windows.graphics.capture.interop.h>
#include <Windows.Graphics.DirectX.Direct3D11.interop.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>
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
    struct ReadbackSlot {
        winrt::com_ptr<ID3D11Texture2D> texture;
        winrt::com_ptr<ID3D11Query> query;
        bool pending = false;
        std::chrono::steady_clock::time_point capturedAt{};
    };
    static constexpr size_t SlotCount = 3;
    ReadbackSlot slots[SlotCount];
    size_t nextSlot = 0;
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
    uint64_t callbackFrames=0;
    int refreshHz=0;
    bool minIntervalSet=false;
    std::mutex mtx;
    std::vector<uint8_t> pixels;
    int pw=0,ph=0,fw=0,fh=0;
    double fps=0,ms=0,callbackWorkMs=0;
    struct TimingSample {
        std::chrono::steady_clock::time_point callback;
        int64_t compositorTicks{};
    };
    std::deque<TimingSample> timingSamples;
    std::deque<std::chrono::steady_clock::time_point> callbackSamples;
    std::deque<std::chrono::steady_clock::time_point> newFrameSamples;
    struct ConsumerSample {
        std::chrono::steady_clock::time_point when;
        bool fresh;
    };
    std::deque<ConsumerSample> consumerSamples;
    std::chrono::steady_clock::time_point latestFrameTime{};
    uint64_t latestFrameSeq=0;
    std::thread consumerThread;
    static constexpr int ConsumerHz=120;
    std::atomic<bool> diagnosticOnly{false};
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
    void ensureSlots(UINT w,UINT h,DXGI_FORMAT f) {
        if(tw==w&&th==h&&fmt==f&&slots[0].texture&&slots[0].query)return;
        // Recreate the small ROI staging ring only when ROI dimensions/format change.
        for(auto& slot:slots) {
            slot.texture=nullptr;
            slot.query=nullptr;
            slot.pending=false;
        }
        D3D11_TEXTURE2D_DESC td{};
        td.Width=w;td.Height=h;td.MipLevels=1;td.ArraySize=1;
        td.Format=f;td.SampleDesc.Count=1;
        td.Usage=D3D11_USAGE_STAGING;td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        D3D11_QUERY_DESC qd{};
        qd.Query=D3D11_QUERY_EVENT;
        for(auto& slot:slots) {
            check_hresult(dev->CreateTexture2D(&td,nullptr,slot.texture.put()));
            check_hresult(dev->CreateQuery(&qd,slot.query.put()));
        }
        tw=w;th=h;fmt=f;nextSlot=0;
    }
    void collectCompletedSlots() {
        // Poll event queries without waiting. Map only after the GPU has finished
        // the corresponding ROI copy, so the capture callback never blocks on GPU.
        for(auto& slot:slots) {
            if(!slot.pending)continue;
            BOOL complete=FALSE;
            HRESULT hr=ctx->GetData(slot.query.get(),&complete,sizeof(complete),D3D11_ASYNC_GETDATA_DONOTFLUSH);
            if(hr==S_FALSE||!complete)continue;
            check_hresult(hr);
            D3D11_MAPPED_SUBRESOURCE map{};
            check_hresult(ctx->Map(slot.texture.get(),0,D3D11_MAP_READ,0,&map));
            std::vector<uint8_t> out(static_cast<size_t>(tw)*th*4);
            for(UINT row=0;row<th;++row)
                std::memcpy(out.data()+static_cast<size_t>(row)*tw*4,
                    static_cast<const uint8_t*>(map.pData)+static_cast<size_t>(row)*map.RowPitch,
                    static_cast<size_t>(tw)*4);
            ctx->Unmap(slot.texture.get(),0);
            slot.pending=false;
            {
                std::lock_guard<std::mutex> lock(mtx);
                pixels.swap(out);pw=static_cast<int>(tw);ph=static_cast<int>(th);
                if(slot.capturedAt>=latestFrameTime) {
                    latestFrameTime=slot.capturedAt;
                    ++latestFrameSeq;
                }
            }
            // Preview is deliberately throttled. Capture and GPU copy continue
            // independently of GDI painting.
            if(wnd && (++callbackFrames % 3)==0)InvalidateRect(wnd,nullptr,FALSE);
        }
    }
    void consumerLoop() {
        // This is a scheduler/mailbox test, not YOLO inference.
        // It samples the newest completed ROI at a fixed cadence and never
        // queues old frames. If no new frame arrived, it reuses the latest
        // image and records that reuse explicitly.
        HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,0x00000002,TIMER_ALL_ACCESS);
        LARGE_INTEGER due{};
        due.QuadPart=-static_cast<LONGLONG>(10000000/ConsumerHz);
        uint64_t seenSeq=0;
        while(!stopping.load()) {
            const auto now=std::chrono::steady_clock::now();
            {
                std::lock_guard<std::mutex> lock(mtx);
                const bool fresh=(latestFrameSeq>seenSeq);
                if(fresh)seenSeq=latestFrameSeq;
                consumerSamples.push_back({now,fresh});
                while(!consumerSamples.empty() &&
                    now-consumerSamples.front().when>std::chrono::seconds(2))
                    consumerSamples.pop_front();
            }
            if(timer) {
                SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE);
                WaitForSingleObject(timer,INFINITE);
            } else {
                std::this_thread::sleep_for(std::chrono::microseconds(1000000/ConsumerHz));
            }
        }
        if(timer)CloseHandle(timer);
    }
    void frame(Direct3D11CaptureFramePool const& sender,
        winrt::Windows::Foundation::IInspectable const&) {
        if(stopping.load())return;
        const auto callbackNow=std::chrono::steady_clock::now();
        {
            std::lock_guard<std::mutex> lock(mtx);
            callbackSamples.push_back(callbackNow);
            while(!callbackSamples.empty() &&
                callbackNow-callbackSamples.front()>std::chrono::seconds(2))
                callbackSamples.pop_front();
        }
        try {
            auto f=sender.TryGetNextFrame();
            if(!f)return;
            const int64_t compositorTicks=f.SystemRelativeTime().count();
            {
                std::lock_guard<std::mutex> lock(mtx);
                newFrameSamples.push_back(callbackNow);
                while(!newFrameSamples.empty() &&
                    callbackNow-newFrameSamples.front()>std::chrono::seconds(2))
                    newFrameSamples.pop_front();
                timingSamples.push_back({callbackNow,compositorTicks});
                while(!timingSamples.empty() &&
                    callbackNow-timingSamples.front().callback>std::chrono::seconds(2))
                    timingSamples.pop_front();
                if(last.time_since_epoch().count()) {
                    double dt=std::chrono::duration<double>(callbackNow-last).count();
                    if(dt>0) {
                        double current=1.0/dt;
                        fps=fps==0?current:0.15*current+0.85*fps;
                    }
                }
                last=callbackNow;
            }

            const auto callbackWorkStart=std::chrono::steady_clock::now();
            if(diagnosticOnly.load()) {
                const double work=std::chrono::duration<double,std::milli>(
                    std::chrono::steady_clock::now()-callbackWorkStart).count();
                std::lock_guard<std::mutex> lock(mtx);
                callbackWorkMs=callbackWorkMs==0?work:0.15*work+0.85*callbackWorkMs;
                return;
            }

            // Drain completed asynchronous ROI readbacks from earlier frames.
            collectCompletedSlots();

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
            ensureSlots(w,h,d.Format);

            // Find a free staging slot. If all are busy, skip this frame rather
            // than stall the capture callback.
            size_t chosen=SlotCount;
            for(size_t n=0;n<SlotCount;++n) {
                size_t idx=(nextSlot+n)%SlotCount;
                if(!slots[idx].pending){chosen=idx;break;}
            }
            if(chosen==SlotCount)return;

            D3D11_BOX box{static_cast<UINT>(x),static_cast<UINT>(y),0,
                static_cast<UINT>(x)+w,static_cast<UINT>(y)+h,1};
            auto start=std::chrono::steady_clock::now();
            ctx->CopySubresourceRegion(slots[chosen].texture.get(),0,0,0,0,src.get(),0,&box);
            ctx->End(slots[chosen].query.get());
            slots[chosen].pending=true;
            slots[chosen].capturedAt=callbackNow;
            nextSlot=(chosen+1)%SlotCount;
            auto end=std::chrono::steady_clock::now();
            double submitMs=std::chrono::duration<double,std::milli>(end-start).count();
            {
                std::lock_guard<std::mutex> lock(mtx);
                fw=static_cast<int>(d.Width);fh=static_cast<int>(d.Height);
                ms=ms==0?submitMs:0.15*submitMs+0.85*ms;
                const double work=std::chrono::duration<double,std::milli>(
                    std::chrono::steady_clock::now()-callbackWorkStart).count();
                callbackWorkMs=callbackWorkMs==0?work:0.15*work+0.85*callbackWorkMs;
            }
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
        DEVMODEW dm{}; dm.dmSize=sizeof(dm);
        if(EnumDisplaySettingsW(monitor.name.c_str(),ENUM_CURRENT_SETTINGS,&dm))
            refreshHz=static_cast<int>(dm.dmDisplayFrequency);
        pool=Direct3D11CaptureFramePool::CreateFreeThreaded(rtdev,DirectXPixelFormat::B8G8R8A8UIntNormalized,3,sz);
        session=pool.CreateCaptureSession(item);
        session.IsCursorCaptureEnabled(false);

        // Windows 11 24H2+ exposes MinUpdateInterval. Without setting it,
        // WGC may deliver frames at roughly 60 Hz even on high-refresh displays.
        // 4 ms permits up to 250 updates/s; actual delivery remains bounded by
        // the display/compositor and the source content's update cadence.
        try {
            if(winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                L"Windows.Graphics.Capture.GraphicsCaptureSession",L"MinUpdateInterval")) {
                session.MinUpdateInterval(std::chrono::milliseconds(4));
                minIntervalSet=true;
                std::wcout<<L"WGC MinUpdateInterval set to 4 ms (250 Hz ceiling).\n";
            } else {
                std::wcout<<L"WGC MinUpdateInterval is not available on this Windows build.\n";
            }
        } catch(winrt::hresult_error const& e) {
            std::wcerr<<L"Could not set MinUpdateInterval: "<<e.message().c_str()<<L"\n";
        }

        token=pool.FrameArrived({this,&Engine::frame});
        subscribed=true;
        session.StartCapture();
        consumerThread=std::thread([this]{consumerLoop();});
    }
    void stop() {
        if(stopping.exchange(true))return;
        if(consumerThread.joinable())consumerThread.join();
        try {
            if(pool&&subscribed)pool.FrameArrived(token);
            if(session)session.Close();
            if(pool)pool.Close();
        }catch(...){}
    }
    void resize(int n){size=std::clamp(n,64,1440);}
    int roi() const{return size.load();}
    void toggleDiagnostic() { diagnosticOnly=!diagnosticOnly.load(); }
    void title() {
        int w,h,r;double m,work;
        size_t frameCount=0,callbackCount=0,consumerCount=0,freshCount=0,reuseCount=0;
        double compAvg=0,compP95=0,compMax=0,callbackMax=0,frameAge=-1;
        int compOver12=0;
        const auto now=std::chrono::steady_clock::now();
        const auto cutoff=now-std::chrono::seconds(1);
        {
            std::lock_guard<std::mutex> l(mtx);
            w=fw;h=fh;r=pw;m=ms;work=callbackWorkMs;
            for(const auto& t:callbackSamples)if(t>=cutoff)++callbackCount;
            for(const auto& t:newFrameSamples)if(t>=cutoff)++frameCount;
            for(const auto& t:consumerSamples)if(t.when>=cutoff) {
                ++consumerCount;
                if(t.fresh)++freshCount;else ++reuseCount;
            }
            if(latestFrameTime.time_since_epoch().count())
                frameAge=std::chrono::duration<double,std::milli>(now-latestFrameTime).count();

            std::vector<double> compGaps;
            for(size_t i=0;i<timingSamples.size();++i) {
                const auto& sample=timingSamples[i];
                if(i>0 && sample.callback>=cutoff) {
                    const int64_t delta=sample.compositorTicks-timingSamples[i-1].compositorTicks;
                    if(delta>0) {
                        const double gapMs=static_cast<double>(delta)/10000.0;
                        compGaps.push_back(gapMs);
                        if(gapMs>12.0)++compOver12;
                    }
                }
            }
            if(!compGaps.empty()) {
                std::sort(compGaps.begin(),compGaps.end());
                for(double v:compGaps)compAvg+=v;
                compAvg/=static_cast<double>(compGaps.size());
                compMax=compGaps.back();
                const size_t p95=std::min(compGaps.size()-1,
                    static_cast<size_t>(0.95*static_cast<double>(compGaps.size()-1)));
                compP95=compGaps[p95];
            }
            for(size_t i=1;i<callbackSamples.size();++i) {
                if(callbackSamples[i]>=cutoff) {
                    const double gap=std::chrono::duration<double,std::milli>(
                        callbackSamples[i]-callbackSamples[i-1]).count();
                    callbackMax=std::max(callbackMax,gap);
                }
            }
        }
        const bool diag=diagnosticOnly.load();
        std::wstringstream s;
        s<<L"WGC ROI | "<<w<<L"x"<<h<<L" | "<<refreshHz<<L"Hz"
         <<L" | NewFrame/s "<<frameCount
         <<L" | Callbacks/s "<<callbackCount
         <<L" | Consumer Tick/s "<<consumerCount
         <<L" | Fresh/Reuse "<<freshCount<<L"/"<<reuseCount
         <<L" | Frame Age "<<std::fixed<<std::setprecision(1)
         <<(frameAge<0?L"--":std::to_wstring(frameAge))<<L"ms"
         <<L" | Comp avg/P95/max "<<compAvg<<L"/"<<compP95<<L"/"<<compMax<<L"ms"
         <<L" | >12ms "<<compOver12
         <<L" | CB max "<<callbackMax<<L"ms"
         <<(minIntervalSet?L" | Min 4ms":L" | Min default")
         <<(diag?L" | DIAG":L" | Latest ROI mailbox")
         <<(diag?L"":std::to_wstring(m)+L"ms");
        SetWindowTextW(wnd,s.str().c_str());

        // Also emit the same live diagnostics to the console once per second,
        // so the user can copy/paste results without taking title-bar screenshots.
        static auto lastConsoleReport=std::chrono::steady_clock::time_point{};
        if(lastConsoleReport.time_since_epoch().count()==0 ||
            now-lastConsoleReport>=std::chrono::seconds(1)) {
            lastConsoleReport=now;
            std::wcout
                <<L"[WGC] "
                <<L"NewFrame/s="<<frameCount
                <<L" | Callbacks/s="<<callbackCount
                <<L" | ConsumerTick/s="<<consumerCount
                <<L" | Fresh/Reuse="<<freshCount<<L"/"<<reuseCount
                <<L" | FrameAge="<<std::fixed<<std::setprecision(2)
                <<(frameAge<0?L"--":std::to_wstring(frameAge))<<L"ms"
                <<L" | CompGap(avg/p95/max)="<<compAvg<<L"/"<<compP95<<L"/"<<compMax<<L"ms"
                <<L" | Gaps>12ms="<<compOver12
                <<L" | CallbackMax="<<callbackMax<<L"ms"
                <<L" | MinInterval="<<(minIntervalSet?L"4ms":L"default")
                <<L" | Mode="<<(diag?L"diagnostic":L"latest-frame")
                <<std::endl;
        }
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
        DrawTextW(dc,L"Latest-frame mailbox + 120Hz consumer scheduler (no YOLO yet) | 1/2/3 ROI | D diag | S save | ESC exit",-1,&label,DT_SINGLELINE);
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
            else if(p=='D')engine->toggleDiagnostic();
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