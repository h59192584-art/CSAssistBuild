#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include "pid_udp.h"
#include "yolo_detector.h"
#include "openvino_detector.h"
#include "crosshair_detector.h"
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
#include <array>
#include <atomic>
extern std::atomic<uint64_t> inputEventOverflowTotal;
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cwctype>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <utility>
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

struct WindowCandidate {
    HWND hwnd{};
    DWORD pid{};
    std::wstring title;
    std::wstring process;
    long long area=0;
};
std::wstring lowerWide(std::wstring value) {
    std::transform(value.begin(),value.end(),value.begin(),
        [](wchar_t ch){return static_cast<wchar_t>(std::towlower(ch));});
    return value;
}
std::wstring processNameForWindow(HWND hwnd) {
    DWORD pid=0;
    GetWindowThreadProcessId(hwnd,&pid);
    if(!pid)return L"";
    HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    if(!process)return L"";
    wchar_t path[32768]{};
    DWORD chars=static_cast<DWORD>(std::size(path));
    const BOOL ok=QueryFullProcessImageNameW(process,0,path,&chars);
    CloseHandle(process);
    if(!ok)return L"";
    return std::filesystem::path(path).filename().wstring();
}
std::vector<WindowCandidate> enumerateTopLevelWindows() {
    std::vector<WindowCandidate> result;
    EnumWindows([](HWND hwnd,LPARAM param)->BOOL {
        if(!IsWindowVisible(hwnd)||IsIconic(hwnd)||GetWindow(hwnd,GW_OWNER))return TRUE;
        wchar_t title[512]{};
        if(GetWindowTextW(hwnd,title,static_cast<int>(std::size(title)))<=0)return TRUE;
        RECT rc{};
        if(!GetClientRect(hwnd,&rc))return TRUE;
        const long long width=std::max<LONG>(0,rc.right-rc.left);
        const long long height=std::max<LONG>(0,rc.bottom-rc.top);
        if(width==0||height==0)return TRUE;
        WindowCandidate candidate;
        candidate.hwnd=hwnd;
        GetWindowThreadProcessId(hwnd,&candidate.pid);
        candidate.title=title;
        candidate.process=processNameForWindow(hwnd);
        candidate.area=width*height;
        reinterpret_cast<std::vector<WindowCandidate>*>(param)->push_back(std::move(candidate));
        return TRUE;
    },reinterpret_cast<LPARAM>(&result));
    std::sort(result.begin(),result.end(),[](const auto& a,const auto& b){return a.area>b.area;});
    return result;
}
void printTopLevelWindows() {
    const auto windows=enumerateTopLevelWindows();
    std::wcout<<L"Visible top-level windows (largest first):\n";
    for(const auto& w:windows) {
        RECT rc{};GetClientRect(w.hwnd,&rc);
        std::wcout<<L"  PID="<<w.pid<<L"  "<<w.process<<L"  "
            <<(rc.right-rc.left)<<L"x"<<(rc.bottom-rc.top)
            <<L"  HWND=0x"<<std::hex<<reinterpret_cast<uintptr_t>(w.hwnd)<<std::dec
            <<L"  title=["<<w.title<<L"]"<<std::endl;
    }
}
std::string wideToUtf8(const std::wstring& value) {
    if(value.empty())return {};
    const int count=WideCharToMultiByte(CP_UTF8,0,value.data(),
        static_cast<int>(value.size()),nullptr,0,nullptr,nullptr);
    if(count<=0)return {};
    std::string result(static_cast<size_t>(count),char(0));
    WideCharToMultiByte(CP_UTF8,0,value.data(),static_cast<int>(value.size()),
        result.data(),count,nullptr,nullptr);
    return result;
}

enum class RmbInputSource : int { RawInput=0, LowLevelHook=1 };
const char* rmbInputSourceName(RmbInputSource source) {
    switch(source) {
    case RmbInputSource::RawInput: return "RAWINPUT";
    case RmbInputSource::LowLevelHook: return "LLHOOK";
    }
    return "UNKNOWN";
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
    bool previewEnabled=true;
    int64_t previewIntervalNs=16666667; // 60 Hz default
    std::atomic<int> size{416};
    int offx=0,offy=0;
    UINT tw=0,th=0;
    DXGI_FORMAT fmt=DXGI_FORMAT_UNKNOWN;
    uint64_t callbackFrames=0;
    int refreshHz=0;
    int adapterIndex=0;
    bool minIntervalSet=false;
    std::mutex mtx;
    std::shared_ptr<const std::vector<uint8_t>> pixels;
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
    struct InferenceRunSample {
        std::chrono::steady_clock::time_point when;
        double preprocessMs;
        double inferenceMs;
        double postprocessMs;
        double dispatchWaitMs;
    };
    std::deque<ConsumerSample> consumerSamples;
    std::chrono::steady_clock::time_point latestFrameTime{};
    uint64_t latestFrameSeq=0;
    std::thread schedulerThread;
    std::vector<std::thread> inferenceThreads;
    int inferenceWorkerCount=1;
    std::atomic<uint64_t> supersededResults{0};
    std::thread readbackThread;
    std::mutex inferenceMtx;
    std::condition_variable inferenceCv;
    bool pendingInference=false;
    std::shared_ptr<const std::vector<uint8_t>> inferencePixels;
    int inferenceWidth=0,inferenceHeight=0;
    std::chrono::steady_clock::time_point inferenceCapturedAt{};
    std::chrono::steady_clock::time_point inferenceDispatchedAt{};
    std::atomic<uint64_t> inferenceFrameOverwrites{0};
    std::deque<InferenceRunSample> inferenceRunSamples;
    std::mutex gpuMtx;
    std::atomic<int64_t> lastPreviewInvalidateNs{0};
    std::deque<std::chrono::steady_clock::time_point> readbackSamples;
    double readbackAgeMs=0;
    std::atomic<uint64_t> readbackSkipped{0};
    bool readbackFailed=false;
    static constexpr int ConsumerHz=180;
    int wgcBufferCount=3;
    bool eventDispatch=true;
    std::unique_ptr<YoloDetector> detector;
    std::unique_ptr<OpenVinoDetector> ovDetector;

    // Global RMB accessibility control. Deliberately no foreground-window or
    // game-process gate: RMB works regardless of which application is active.
    std::unique_ptr<UdpPidSender> controlSender;
    std::mutex controlMtx;
    std::optional<std::pair<double,double>> latestAimPoint;
    int latestAimClass=-1;
    std::mutex targetSelectionMtx;
    int lockedTargetClass=-1;
    double lockedTargetX=0.0,lockedTargetY=0.0;
    std::chrono::steady_clock::time_point lockedTargetAt{};
    std::atomic<bool> assistHotkeyDown{false};
    std::atomic<bool> assistTargetFound{false};
    std::atomic<int> assistTargetClass{-1};
    std::atomic<double> assistErrorX{0.0},assistErrorY{0.0};
    std::atomic<uint64_t> assistUpdates{0},assistZeroPackets{0};
    std::atomic<uint64_t> assistNoTargetPackets{0},assistNoMoveSuppressed{0};
    std::atomic<uint64_t> assistStaleTargetSuppressed{0},assistSendFailures{0};
    std::atomic<double> assistPidRawX{0.0},assistPidRawY{0.0};
    std::atomic<int> assistLastDx{0},assistLastDy{0};
    std::atomic<uint64_t> assistRawMouseMessages{0},assistRawDownEvents{0},assistRawUpEvents{0};
    std::atomic<uint64_t> assistHookDownEvents{0},assistHookUpEvents{0};
    std::atomic<int> assistLastInputSource{0};
    std::atomic<bool> assistConfigured{false};
    std::atomic<uint64_t> assistCrosshairSuppressed{0};
    std::atomic<bool> crosshairEnabled{false};
    std::atomic<bool> crosshairFound{false};
    std::atomic<double> crosshairX{208.0},crosshairY{208.0},crosshairScore{0.0};
    std::atomic<int> crosshairPixels{0};
    std::atomic<double> crosshairUpdateMs{0.0};
    std::mutex crosshairMtx;
    std::unique_ptr<CrosshairTracker> crosshairTracker;
    std::chrono::steady_clock::time_point crosshairLastCapturedAt{};
    int lastPidTargetClass=-1;
    double lastPidTargetX=0.0,lastPidTargetY=0.0;
    bool hasLastPidTarget=false;

    std::chrono::steady_clock::time_point lastDetectionFrameTime{};
    std::string providerName="not initialized";
    std::string preprocessPathName="not initialized";
    std::string captureModeName="MONITOR";
    std::string captureTargetName="Primary monitor";
    std::deque<std::chrono::steady_clock::time_point> inferenceSamples;
    double preprocessAvgMs=0,inferenceAvgMs=0,postprocessAvgMs=0;
    double inferenceMaxMs=0,inferenceFrameAgeMs=0,inferenceEndAgeMs=0;
    float latestTopScore=0;
    float latestInputMean=0,latestInputMax=0,latestOutputAbsMax=0;
    std::array<float,6> latestRawRow0{};
    int latestDetectionCount=0;
    std::atomic<bool> inferenceFailed{false};
    std::string inferenceError;
    std::vector<YoloDetection> detections;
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
                if(d.Monitor==target){selected=adapter;adapterIndex=static_cast<int>(a);break;}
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
    void requestPreview() {
        if(!wnd||!previewEnabled)return;
        using clock=std::chrono::steady_clock;
        const int64_t nowNs=std::chrono::duration_cast<std::chrono::nanoseconds>(
            clock::now().time_since_epoch()).count();
        int64_t previous=lastPreviewInvalidateNs.load(std::memory_order_relaxed);
        if(nowNs-previous<previewIntervalNs)return;
        if(lastPreviewInvalidateNs.compare_exchange_strong(
            previous,nowNs,std::memory_order_relaxed))
            InvalidateRect(wnd,nullptr,FALSE);
    }

    void readbackLoop() {
        using clock=std::chrono::steady_clock;
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_ABOVE_NORMAL);
        while(!stopping.load()) {
            std::vector<uint8_t> out;
            clock::time_point capturedAt{};
            UINT completedWidth=0,completedHeight=0;
            bool gotFrame=false;
            try {
                {
                    // The D3D11 immediate context is shared by WGC submission and
                    // this polling thread. Keep all context/slot access serialized.
                    std::lock_guard<std::mutex> gpuLock(gpuMtx);
                    std::array<bool,SlotCount> ready{};
                    size_t newest=SlotCount;
                    for(size_t i=0;i<SlotCount;++i) {
                        if(!slots[i].pending)continue;
                        BOOL complete=FALSE;
                        const HRESULT hr=ctx->GetData(
                            slots[i].query.get(),&complete,sizeof(complete),
                            D3D11_ASYNC_GETDATA_DONOTFLUSH);
                        if(hr==S_OK && complete) {
                            ready[i]=true;
                            if(newest==SlotCount ||
                               slots[i].capturedAt>slots[newest].capturedAt)
                                newest=i;
                        } else if(FAILED(hr)) {
                            check_hresult(hr);
                        }
                    }
                    if(newest!=SlotCount) {
                        // Intermediate completed frames are stale by definition;
                        // keep only the newest completed ROI.
                        for(size_t i=0;i<SlotCount;++i)
                            if(ready[i] && i!=newest)slots[i].pending=false;

                        D3D11_MAPPED_SUBRESOURCE map{};
                        const HRESULT mapHr=ctx->Map(
                            slots[newest].texture.get(),0,D3D11_MAP_READ,0,&map);
                        if(FAILED(mapHr)) {
                            slots[newest].pending=false;
                            check_hresult(mapHr);
                        }
                        out.resize(static_cast<size_t>(tw)*th*4);
                        for(UINT row=0;row<th;++row)
                            std::memcpy(out.data()+static_cast<size_t>(row)*tw*4,
                                static_cast<const uint8_t*>(map.pData)+
                                    static_cast<size_t>(row)*map.RowPitch,
                                static_cast<size_t>(tw)*4);
                        ctx->Unmap(slots[newest].texture.get(),0);
                        capturedAt=slots[newest].capturedAt;
                        completedWidth=tw;completedHeight=th;
                        slots[newest].pending=false;
                        gotFrame=true;
                    }
                }

                if(gotFrame) {
                    const auto completedAt=clock::now();
                    const double age=std::chrono::duration<double,std::milli>(
                        completedAt-capturedAt).count();
                    auto frameData=std::make_shared<const std::vector<uint8_t>>(std::move(out));
                    bool published=false;
                    {
                        std::lock_guard<std::mutex> lock(mtx);
                        if(capturedAt>=latestFrameTime) {
                            pixels=frameData;
                            pw=static_cast<int>(completedWidth);
                            ph=static_cast<int>(completedHeight);
                            latestFrameTime=capturedAt;
                            ++latestFrameSeq;
                            readbackSamples.push_back(completedAt);
                            while(!readbackSamples.empty() &&
                                completedAt-readbackSamples.front()>std::chrono::seconds(2))
                                readbackSamples.pop_front();
                            if(eventDispatch) {
                                consumerSamples.push_back({completedAt,true});
                                while(!consumerSamples.empty() &&
                                    completedAt-consumerSamples.front().when>std::chrono::seconds(2))
                                    consumerSamples.pop_front();
                            }
                            readbackAgeMs=age;
                            published=true;
                        }
                    }
                    if(published) {
                        if(eventDispatch) {
                            {
                                std::lock_guard<std::mutex> lock(inferenceMtx);
                                if(pendingInference)++inferenceFrameOverwrites;
                                inferencePixels=frameData;
                                inferenceWidth=static_cast<int>(completedWidth);
                                inferenceHeight=static_cast<int>(completedHeight);
                                inferenceCapturedAt=capturedAt;
                                inferenceDispatchedAt=completedAt;
                                pendingInference=true;
                            }
                            inferenceCv.notify_one();
                        }
                        requestPreview();
                    }
                }
            } catch(winrt::hresult_error const& e) {
                {
                    std::lock_guard<std::mutex> lock(mtx);
                    readbackFailed=true;
                }
                std::wcerr<<L"[READBACK] D3D11 error: "<<e.message().c_str()<<L"\n";
                stopping=true;
                break;
            } catch(std::exception const& e) {
                {
                    std::lock_guard<std::mutex> lock(mtx);
                    readbackFailed=true;
                }
                std::cerr<<"[READBACK] error: "<<e.what()<<std::endl;
                stopping=true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    void schedulerLoop() {
        // This thread only samples the latest-frame mailbox and publishes a
        // one-slot pending frame. It never calls ONNX Runtime.
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_ABOVE_NORMAL);
        using clock=std::chrono::steady_clock;
        const auto period=std::chrono::duration_cast<clock::duration>(
            std::chrono::duration<double>(1.0/static_cast<double>(ConsumerHz)));
        HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,0x00000002,TIMER_ALL_ACCESS);
        if(!timer)timer=CreateWaitableTimerW(nullptr,FALSE,nullptr);
        uint64_t seenSeq=0;
        auto next=clock::now();
        while(!stopping.load()) {
            next+=period;
            const auto tickTime=clock::now();
            std::shared_ptr<const std::vector<uint8_t>> framePixels;
            int frameW=0,frameH=0;
            clock::time_point capturedAt{};
            bool fresh=false;
            {
                std::lock_guard<std::mutex> lock(mtx);
                fresh=(pixels && !pixels->empty() && latestFrameSeq>seenSeq);
                if(fresh) {
                    seenSeq=latestFrameSeq;
                    framePixels=pixels;
                    frameW=pw;frameH=ph;
                    capturedAt=latestFrameTime;
                }
                consumerSamples.push_back({tickTime,fresh});
                while(!consumerSamples.empty() &&
                    tickTime-consumerSamples.front().when>std::chrono::seconds(2))
                    consumerSamples.pop_front();
            }

            if(fresh) {
                {
                    std::lock_guard<std::mutex> lock(inferenceMtx);
                    // If inference is still busy, overwrite the pending frame
                    // with the newest one instead of queuing stale images.
                    if(pendingInference)++inferenceFrameOverwrites;
                    inferencePixels=framePixels;
                    inferenceWidth=frameW;
                    inferenceHeight=frameH;
                    inferenceCapturedAt=capturedAt;
                    inferenceDispatchedAt=clock::now();
                    pendingInference=true;
                }
                inferenceCv.notify_one();
            }

            const auto after=clock::now();
            if(timer && next>after) {
                const auto remain=std::chrono::duration_cast<std::chrono::nanoseconds>(next-after).count()/100;
                LARGE_INTEGER due{};
                due.QuadPart=-std::max<int64_t>(1,remain);
                if(SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE))
                    WaitForSingleObject(timer,INFINITE);
            } else if(after-next>period*3) {
                next=after;
            }
        }
        if(timer)CloseHandle(timer);
    }

    void inferenceLoop(int workerId) {
        // DirectML always uses one serialized worker.
        // OpenVINO dual-request mode creates two independent InferRequest
        // objects, each owned exclusively by one worker thread.
        // The shared latest-frame mailbox has capacity one.
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_ABOVE_NORMAL);
        using clock=std::chrono::steady_clock;
        while(!stopping.load()) {
            std::shared_ptr<const std::vector<uint8_t>> framePixels;
            int frameW=0,frameH=0;
            clock::time_point capturedAt{};
            clock::time_point dispatchedAt{};
            {
                std::unique_lock<std::mutex> lock(inferenceMtx);
                inferenceCv.wait(lock,[this] {
                    return stopping.load() || pendingInference;
                });
                if(stopping.load())break;
                framePixels=std::move(inferencePixels);
                frameW=inferenceWidth;
                frameH=inferenceHeight;
                capturedAt=inferenceCapturedAt;
                dispatchedAt=inferenceDispatchedAt;
                pendingInference=false;
            }

            if(!framePixels||framePixels->empty())continue;

            try {
                YoloRunStats stats{};
                const auto inferStart=clock::now();
                stats.frameAgeMs=static_cast<float>(
                    std::chrono::duration<double,std::milli>(inferStart-capturedAt).count());
                const double dispatchWaitMs=std::chrono::duration<double,std::milli>(
                    inferStart-dispatchedAt).count();
                auto results=ovDetector
                    ? ovDetector->infer(*framePixels,frameW,frameH,stats,workerId)
                    : detector->infer(*framePixels,frameW,frameH,stats);
                const auto done=clock::now();
                const double endAge=std::chrono::duration<double,std::milli>(
                    done-capturedAt).count();

                // Update the independent crosshair tracker only for monotonically newer frames.
                // WGC readback is BGRA; the supplied HSV tracker consumes packed BGR.
                bool crosshairReady=!crosshairEnabled.load(std::memory_order_acquire);
                bool crosshairFrameAligned=true;
                // Detector coordinates are always 416x416; WGC ROI may be 256/320/416.
                double aimOriginX=208.0,aimOriginY=208.0;
                if(crosshairEnabled.load(std::memory_order_acquire) && crosshairTracker) {
                    std::lock_guard<std::mutex> crosshairLock(crosshairMtx);
                    if(capturedAt>crosshairLastCapturedAt) {
                        const auto crosshairStart=clock::now();
                        std::vector<uint8_t> bgrPixels(static_cast<size_t>(frameW)*frameH*3);
                        const uint8_t* bgra=framePixels->data();
                        const size_t pixelCount=static_cast<size_t>(frameW)*frameH;
                        for(size_t pi=0;pi<pixelCount;++pi) {
                            bgrPixels[pi*3+0]=bgra[pi*4+0];
                            bgrPixels[pi*3+1]=bgra[pi*4+1];
                            bgrPixels[pi*3+2]=bgra[pi*4+2];
                        }
                        double cx=frameW*0.5,cy=frameH*0.5;
                        crosshairTracker->update(bgrPixels.data(),frameW,frameH,cx,cy);
                        crosshairLastCapturedAt=capturedAt;
                        const bool found=crosshairTracker->tracking() &&
                            crosshairTracker->lostFrames()<=2;
                        crosshairFound.store(found,std::memory_order_relaxed);
                        crosshairX.store(cx,std::memory_order_relaxed);
                        crosshairY.store(cy,std::memory_order_relaxed);
                        crosshairScore.store(crosshairTracker->confidence(),std::memory_order_relaxed);
                        crosshairPixels.store(crosshairTracker->pixelCount(),std::memory_order_relaxed);
                        crosshairUpdateMs.store(std::chrono::duration<double,std::milli>(
                            clock::now()-crosshairStart).count(),std::memory_order_relaxed);
                        crosshairFrameAligned=true;
                    } else if(capturedAt<crosshairLastCapturedAt) {
                        crosshairFrameAligned=false;
                    }
                    crosshairReady=crosshairFrameAligned&&crosshairFound.load(std::memory_order_relaxed);
                    if(crosshairReady) {
                        aimOriginX=crosshairX.load(std::memory_order_relaxed)*416.0/frameW;
                        aimOriginY=crosshairY.load(std::memory_order_relaxed)*416.0/frameH;
                    }
                }

                // Priority-first target selection with same-class spatial lock.
                std::optional<std::pair<double,double>> aim;
                std::optional<std::pair<double,double>> previewAim;
                int aimClass=-1;
                double aimErrorX=0.0,aimErrorY=0.0;
                float aimConfidence=-1.0f;
                int bestPriority=std::numeric_limits<int>::max();
                double bestMetric=std::numeric_limits<double>::infinity();
                if(controlSender) {
                    const auto& cfg=controlSender->settings();
                    int previousClass=-1;
                    double previousX=208.0,previousY=208.0;
                    bool lockValid=false;
                    {
                        std::lock_guard<std::mutex> lock(targetSelectionMtx);
                        lockValid=lockedTargetClass>=0 &&
                            done-lockedTargetAt<std::chrono::milliseconds(180);
                        if(lockValid) {
                            previousClass=lockedTargetClass;
                            previousX=lockedTargetX;
                            previousY=lockedTargetY;
                        }
                    }
                    for(const auto& det:results) {
                        if(det.classId==1&&!cfg.enableHead)continue;
                        if(det.classId==0&&!cfg.enableBody)continue;
                        if(det.classId!=0&&det.classId!=1)continue;
                        if(!std::isfinite(det.confidence)||det.confidence<cfg.minConfidence)continue;
                        const int priority=(det.classId==1)?cfg.headPriority:cfg.bodyPriority;
                        const double centerX=(det.x1+det.x2)*0.5;
                        const double targetY=det.y1+(det.y2-det.y1)*
                            (det.classId==1?cfg.headY:cfg.bodyY);
                        if(!std::isfinite(centerX)||!std::isfinite(targetY))continue;
                        const double dx=centerX-aimOriginX,dy=targetY-aimOriginY;
                        const bool sameLockedClass=lockValid&&det.classId==previousClass;
                        const double mx=sameLockedClass?centerX-previousX:dx;
                        const double my=sameLockedClass?targetY-previousY:dy;
                        const double metric=mx*mx+my*my;
                        const bool betterPriority=priority<bestPriority;
                        const bool betterSamePriority=priority==bestPriority&&metric<bestMetric-1e-9;
                        const bool tied=priority==bestPriority&&std::abs(metric-bestMetric)<=1e-9;
                        if(betterPriority||betterSamePriority||(tied&&det.confidence>aimConfidence)) {
                            bestPriority=priority;
                            bestMetric=metric;
                            aimConfidence=det.confidence;
                            aimClass=det.classId;
                            aimErrorX=dx;
                            aimErrorY=dy;
                            previewAim=std::make_pair(centerX,targetY);
                            aim=std::make_pair(centerX/416.0*frameW,targetY/416.0*frameH);
                        }
                    }
                }

                bool isLatest=false;
                {
                    std::lock_guard<std::mutex> lock(mtx);
                    // Preserve V1.15 latest-frame ordering and statistics.
                    isLatest=capturedAt>=lastDetectionFrameTime &&
                        (!crosshairEnabled.load(std::memory_order_acquire)||crosshairFrameAligned);
                    if(isLatest) {
                        detections=std::move(results);
                        latestAimPoint=previewAim;
                        latestAimClass=aim?aimClass:-1;
                        lastDetectionFrameTime=capturedAt;
                    } else {
                        ++supersededResults;
                    }
                    inferenceSamples.push_back(done);
                    inferenceRunSamples.push_back(
                        {done,stats.preprocessMs,stats.inferenceMs,stats.postprocessMs,dispatchWaitMs});
                    while(!inferenceSamples.empty() &&
                        done-inferenceSamples.front()>std::chrono::seconds(2))
                        inferenceSamples.pop_front();
                    while(!inferenceRunSamples.empty() &&
                        inferenceRunSamples.front().when<done-std::chrono::seconds(2))
                        inferenceRunSamples.pop_front();
                    preprocessAvgMs=preprocessAvgMs==0?stats.preprocessMs:
                        0.15*stats.preprocessMs+0.85*preprocessAvgMs;
                    inferenceAvgMs=inferenceAvgMs==0?stats.inferenceMs:
                        0.15*stats.inferenceMs+0.85*inferenceAvgMs;
                    postprocessAvgMs=postprocessAvgMs==0?stats.postprocessMs:
                        0.15*stats.postprocessMs+0.85*postprocessAvgMs;
                    inferenceMaxMs=std::max(inferenceMaxMs,stats.inferenceMs);
                    inferenceFrameAgeMs=stats.frameAgeMs;
                    if(isLatest) {
                        latestTopScore=stats.topScore;
                        latestInputMean=stats.inputMean;
                        latestInputMax=stats.inputMax;
                        latestOutputAbsMax=stats.outputAbsMax;
                        latestRawRow0=stats.rawRow0;
                        latestDetectionCount=stats.detectionCount;
                        inferenceEndAgeMs=endAge;
                    }
                }

                if(isLatest && aim && previewAim) {
                    std::lock_guard<std::mutex> lock(targetSelectionMtx);
                    lockedTargetClass=aimClass;
                    lockedTargetX=previewAim->first;
                    lockedTargetY=previewAim->second;
                    lockedTargetAt=done;
                }

                // Fail-closed output: held hotkey + fresh target + valid crosshair
                // (when enabled) + non-zero quantized movement are required.
                if(controlSender && isLatest) {
                    assistTargetFound.store(aim.has_value(),std::memory_order_relaxed);
                    assistTargetClass.store(aim?aimClass:-1,std::memory_order_relaxed);
                    assistErrorX.store(aim?aimErrorX:0.0,std::memory_order_relaxed);
                    assistErrorY.store(aim?aimErrorY:0.0,std::memory_order_relaxed);
                    std::lock_guard<std::mutex> controlLock(controlMtx);
                    const bool keyHeld=assistHotkeyDown.load(std::memory_order_acquire);
                    if(!keyHeld) {
                        controlSender->reset();
                        hasLastPidTarget=false;
                    } else if(!aim) {
                        assistNoTargetPackets.fetch_add(1,std::memory_order_relaxed);
                        controlSender->reset();
                        hasLastPidTarget=false;
                    } else if(crosshairEnabled.load(std::memory_order_acquire) && !crosshairReady) {
                        assistCrosshairSuppressed.fetch_add(1,std::memory_order_relaxed);
                        controlSender->reset();
                        hasLastPidTarget=false;
                    } else if(endAge>100.0) {
                        assistStaleTargetSuppressed.fetch_add(1,std::memory_order_relaxed);
                        controlSender->reset();
                        hasLastPidTarget=false;
                    } else {
                        const double targetX=aim->first;
                        const double targetY=aim->second;
                        const double jumpX=targetX-lastPidTargetX;
                        const double jumpY=targetY-lastPidTargetY;
                        if(!hasLastPidTarget || aimClass!=lastPidTargetClass ||
                           jumpX*jumpX+jumpY*jumpY>80.0*80.0) {
                            controlSender->reset();
                        }
                        lastPidTargetClass=aimClass;
                        lastPidTargetX=targetX;
                        lastPidTargetY=targetY;
                        hasLastPidTarget=true;
                        const double originFrameX=aimOriginX/416.0*frameW;
                        const double originFrameY=aimOriginY/416.0*frameH;
                        const auto result=controlSender->send(targetX,targetY,originFrameX,originFrameY);
                        assistPidRawX.store(controlSender->lastRawX(),std::memory_order_relaxed);
                        assistPidRawY.store(controlSender->lastRawY(),std::memory_order_relaxed);
                        assistLastDx.store(controlSender->lastDx(),std::memory_order_relaxed);
                        assistLastDy.store(controlSender->lastDy(),std::memory_order_relaxed);
                        if(result==UdpSendResult::Sent) {
                            assistUpdates.fetch_add(1,std::memory_order_relaxed);
                        } else if(result==UdpSendResult::NoMovement) {
                            assistNoMoveSuppressed.fetch_add(1,std::memory_order_relaxed);
                        } else {
                            assistSendFailures.fetch_add(1,std::memory_order_relaxed);
                            std::cerr<<"[CONTROL] UDP send failed"<<std::endl;
                        }
                    }
                }
                requestPreview();
            } catch(const std::exception& e) {
                {
                    std::lock_guard<std::mutex> lock(mtx);
                    inferenceFailed=true;
                    inferenceError=e.what();
                }
                std::cerr<<"[YOLO] inference worker "<<workerId
                         <<" stopped: "<<inferenceError<<std::endl;
                break;
            }
        }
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
            // Submit the ROI GPU copy quickly. A separate worker polls and maps
            // completed staging slots, so WGC's callback never performs CPU readback.
            size_t chosen=SlotCount;
            auto start=std::chrono::steady_clock::now();
            {
                std::lock_guard<std::mutex> gpuLock(gpuMtx);
                ensureSlots(w,h,d.Format);
                for(size_t n=0;n<SlotCount;++n) {
                    const size_t idx=(nextSlot+n)%SlotCount;
                    if(!slots[idx].pending){chosen=idx;break;}
                }
                if(chosen!=SlotCount) {
                    D3D11_BOX box{static_cast<UINT>(x),static_cast<UINT>(y),0,
                        static_cast<UINT>(x)+w,static_cast<UINT>(y)+h,1};
                    ctx->CopySubresourceRegion(
                        slots[chosen].texture.get(),0,0,0,0,src.get(),0,&box);
                    ctx->End(slots[chosen].query.get());
                    slots[chosen].pending=true;
                    slots[chosen].capturedAt=callbackNow;
                    nextSlot=(chosen+1)%SlotCount;
                    // DONOTFLUSH polling below must have submitted GPU commands.
                    // Flush is asynchronous; it does not wait for the GPU to finish.
                    ctx->Flush();
                }
            }
            if(chosen==SlotCount) {
                ++readbackSkipped;
                return;
            }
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
    Engine(int s,int ox,int oy,bool showPreview,int previewHz,int frameBuffers,bool useEventDispatch)
        :previewEnabled(showPreview),
         previewIntervalNs(1000000000LL/std::clamp(previewHz,1,240)),
         size(std::clamp(s,64,1440)),offx(ox),offy(oy),
         wgcBufferCount(std::clamp(frameBuffers,1,3)),eventDispatch(useEventDispatch){}
    ~Engine(){stop();}
    void start(HWND h,Monitor const& monitor,HWND targetWindow,bool captureWindow,
        const std::wstring& targetTitle,const std::wstring& targetProcess,
        const std::filesystem::path& modelPath,bool forceCpu,
        bool highPriorityDmlQueue,bool preferOpenVino,int ovWorkers) {
        if(!GraphicsCaptureSession::IsSupported())
            throw std::runtime_error("Windows Graphics Capture unavailable");
        wnd=h;
        setupDevice(monitor.h);
        if(preferOpenVino&&!forceCpu) {
            try {
                std::cout<<"[BACKEND] Trying OpenVINO native GPU first..."<<std::endl;
                auto native=std::make_unique<OpenVinoDetector>();
                native->initialize(modelPath,ovWorkers);
                providerName=native->provider();
                preprocessPathName=native->preprocessPath();
                ovDetector=std::move(native);
                inferenceWorkerCount=std::clamp(ovWorkers,1,2);
            } catch(const std::exception& e) {
                std::cerr<<"[BACKEND] OpenVINO GPU initialization failed: "<<e.what()<<std::endl;
                ovDetector.reset();
                throw std::runtime_error(std::string("OpenVINO GPU initialization failed. DirectML fallback is disabled to prevent an unnoticed backend switch. Select --backend directml explicitly if you want the fallback. Details: ")+e.what());
            }
        }
        if(!ovDetector) {
            inferenceWorkerCount=1; // ORT DirectML Session::Run is serialized
            detector=std::make_unique<YoloDetector>();
            detector->initialize(modelPath,adapterIndex,forceCpu,highPriorityDmlQueue);
            providerName=detector->provider();
            preprocessPathName=detector->preprocessPath();
        }
        std::cout<<"[YOLO] Model: "<<wideToUtf8(modelPath.wstring())<<std::endl;
        std::cout<<"[YOLO] Provider: "<<providerName<<std::endl;
        std::cout<<"[YOLO] Preprocess: "<<preprocessPathName<<std::endl;
        std::cout<<"[YOLO] Inference worker count: "<<inferenceWorkerCount<<std::endl;
        std::cout<<"[YOLO] Input: FP32 NCHW 1x3x416x416, output 1x300x6. Internal precision is backend-selected."<<std::endl;
        auto factory=get_activation_factory<GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
        if(captureWindow) {
            if(!targetWindow||!IsWindow(targetWindow))
                throw std::runtime_error("The selected game window no longer exists.");
            if(IsIconic(targetWindow))
                throw std::runtime_error("The game window is minimized. Restore it before window capture.");
            check_hresult(factory->CreateForWindow(
                targetWindow,guid_of<GraphicsCaptureItem>(),put_abi(item)));
            captureModeName="WINDOW";
            captureTargetName=wideToUtf8(targetProcess+L" | "+targetTitle);
            std::wcout<<L"[WGC] Capturing game window: "<<targetProcess
                <<L" | "<<targetTitle<<L"\n";
        } else {
            check_hresult(factory->CreateForMonitor(
                monitor.h,guid_of<GraphicsCaptureItem>(),put_abi(item)));
            captureModeName="MONITOR";
            captureTargetName=wideToUtf8(monitor.name);
            std::wcout<<L"[WGC] Capturing full monitor: "<<monitor.name<<L"\n";
        }
        auto sz=item.Size();
        if(sz.Width==0||sz.Height==0)
            throw std::runtime_error("WGC capture target has zero size.");
        std::wcout<<L"[WGC] Source size: "<<sz.Width<<L"x"<<sz.Height<<L"\n";
        DEVMODEW dm{}; dm.dmSize=sizeof(dm);
        if(EnumDisplaySettingsW(monitor.name.c_str(),ENUM_CURRENT_SETTINGS,&dm))
            refreshHz=static_cast<int>(dm.dmDisplayFrequency);
        std::cout<<"[PIPELINE] WGCBufferCount="<<wgcBufferCount
            <<" | DispatchMode="<<(eventDispatch?"EVENT":"POLL-180Hz")
            <<" | SharedFrameBuffer=ON"<<std::endl;
        pool=Direct3D11CaptureFramePool::CreateFreeThreaded(
            rtdev,DirectXPixelFormat::B8G8R8A8UIntNormalized,wgcBufferCount,sz);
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
        readbackThread=std::thread([this]{readbackLoop();});
        for(int id=0;id<inferenceWorkerCount;++id)
            inferenceThreads.emplace_back([this,id]{inferenceLoop(id);});
        if(!eventDispatch)
            schedulerThread=std::thread([this]{schedulerLoop();});
    }
    void stop() {
        if(stopping.exchange(true))return;
        inferenceCv.notify_all();
        if(schedulerThread.joinable())schedulerThread.join();
        for(auto& thread:inferenceThreads)
            if(thread.joinable())thread.join();
        inferenceThreads.clear();
        if(readbackThread.joinable())readbackThread.join();
        try {
            if(pool&&subscribed)pool.FrameArrived(token);
            if(session)session.Close();