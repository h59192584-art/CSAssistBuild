#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <cstdlib>
#include <avrt.h>
#pragma comment(lib,"avrt.lib")
#include "pid_udp.h"
#include "observation_gap.h"
#include "trajectory_puzzle.h"
#include "yolo_detector.h"
#include "openvino_detector.h"
#include "gpu_preprocess.h"
#include "async_wake_channels.h"
#include <d3d11_4.h>
#include "crosshair_detector.h"
#include "runtime_config.h"
#include <d3d11.h>
#include <dxgi1_5.h>
#include "capture_geometry.h"
#include <windows.graphics.capture.interop.h>
#include <Windows.Graphics.DirectX.Direct3D11.interop.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <algorithm>
#include <array>
#include <atomic>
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
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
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
// Fatal reasons are written next to the perf logs so a stopped session can be
// diagnosed without reproducing it: Host\logs\core_error_*.txt
void writeCoreErrorLog(const std::string& text) {
    try {
        std::filesystem::create_directories("logs");
        SYSTEMTIME st{};
        GetLocalTime(&st);
        wchar_t name[96]{};
        swprintf_s(name,L"logs\\core_error_%04d%02d%02d_%02d%02d%02d.txt",
            st.wYear,st.wMonth,st.wDay,st.wHour,st.wMinute,st.wSecond);
        std::ofstream file(std::filesystem::path(name),std::ios::app);
        if(file)file<<text<<std::endl;
    } catch(...) {}
}
// Native crashes (0xC0000005 / 0xC0000409) cannot be caught by try/catch. This
// filter records the faulting module so the next crash names the culprit
// instead of leaving only an exit code behind.
LONG WINAPI CrashLogger(EXCEPTION_POINTERS* info) {
    try {
        char line[512]{};
        const DWORD code=info&&info->ExceptionRecord?info->ExceptionRecord->ExceptionCode:0;
        const void* address=info&&info->ExceptionRecord?info->ExceptionRecord->ExceptionAddress:nullptr;
        char modulePath[MAX_PATH]{};
        HMODULE module=nullptr;
        if(address&&GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCSTR>(address),&module)&&module)
            GetModuleFileNameA(module,modulePath,MAX_PATH);
        sprintf_s(line,"CRASH code=0x%08lX address=%p module=%s",
            static_cast<unsigned long>(code),address,modulePath[0]?modulePath:"unknown");
        writeCoreErrorLog(line);
    } catch(...) {}
    return EXCEPTION_EXECUTE_HANDLER;
}

DWORD processIntegrityRid(HANDLE process) {
    HANDLE token=nullptr;
    if(!OpenProcessToken(process,TOKEN_QUERY,&token))return 0xFFFFFFFFu;
    DWORD needed=0;
    GetTokenInformation(token,TokenIntegrityLevel,nullptr,0,&needed);
    if(needed==0) {
        CloseHandle(token);
        return 0xFFFFFFFFu;
    }
    std::vector<BYTE> buffer(needed);
    DWORD rid=0xFFFFFFFFu;
    if(GetTokenInformation(token,TokenIntegrityLevel,buffer.data(),needed,&needed)) {
        const auto* label=reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buffer.data());
        if(label->Label.Sid) {
            const PUCHAR count=GetSidSubAuthorityCount(label->Label.Sid);
            if(count&&*count) {
                const PDWORD sub=GetSidSubAuthority(label->Label.Sid,static_cast<DWORD>(*count-1));
                if(sub)rid=*sub;
            }
        }
    }
    CloseHandle(token);
    return rid;
}
DWORD processIntegrityRidByPid(DWORD pid) {
    if(!pid)return 0xFFFFFFFFu;
    if(pid==GetCurrentProcessId())return processIntegrityRid(GetCurrentProcess());
    HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    if(!process)return 0xFFFFFFFFu;
    const DWORD rid=processIntegrityRid(process);
    CloseHandle(process);
    return rid;
}
const char* integrityLevelName(DWORD rid) {
    if(rid==0xFFFFFFFFu)return "UNKNOWN";
    if(rid>=SECURITY_MANDATORY_SYSTEM_RID)return "SYSTEM";
    if(rid>=SECURITY_MANDATORY_HIGH_RID)return "HIGH";
    if(rid>=SECURITY_MANDATORY_MEDIUM_RID)return "MEDIUM";
    if(rid>=SECURITY_MANDATORY_LOW_RID)return "LOW";
    return "UNTRUSTED";
}

enum class RmbInputSource : int { RawInput=0, LowLevelHook=1, AsyncPoll=2 };
const char* rmbInputSourceName(RmbInputSource source) {
    switch(source) {
    case RmbInputSource::RawInput: return "RAWINPUT";
    case RmbInputSource::LowLevelHook: return "LLHOOK";
    case RmbInputSource::AsyncPoll: return "ASYNC_POLL";
    }
    return "UNKNOWN";
}
const wchar_t* detectionClassName(int classId) {
    static const wchar_t* names[]={L"BODY",L"HEAD",L"TEAMMATE",L"AI",L"TOOL",L"DOWN",L"FYB"};
    return classId>=0&&classId<7?names[classId]:L"UNKNOWN";
}

// WGC SystemRelativeTime is a QPC timestamp in 100 ns units. Map it onto
// steady_clock using a paired QPC/steady sample so frame age includes the
// compositor-to-FrameArrived delivery interval, not just callback execution.
std::chrono::steady_clock::time_point qpc100nsToSteady(int64_t ticks) {
    using clock=std::chrono::steady_clock;
    const auto steadyNow=clock::now();
    if(ticks<=0)return steadyNow;
    static const long double frequency=[] {
        LARGE_INTEGER f{};
        return QueryPerformanceFrequency(&f)&&f.QuadPart>0
            ?static_cast<long double>(f.QuadPart):0.0L;
    }();
    LARGE_INTEGER qpcNow{};
    if(frequency<=0.0L||!QueryPerformanceCounter(&qpcNow))return steadyNow;
    const long double frameQpc=static_cast<long double>(ticks)*frequency/10000000.0L;
    const long double deltaSeconds=(static_cast<long double>(qpcNow.QuadPart)-frameQpc)/frequency;
    if(!std::isfinite(static_cast<double>(deltaSeconds))||
       deltaSeconds< -0.005L||deltaSeconds>1.0L)return steadyNow;
    const auto age=std::chrono::duration_cast<clock::duration>(
        std::chrono::duration<long double>(std::max(0.0L,deltaSeconds)));
    return steadyNow-age;
}

// AIM-RADIUS / TRIGGER: features added on top of v10.
std::atomic<int> aimRadiusPx{0};                       // 0 = unlimited, 416-space pixels
std::atomic<int> triggerHotkeyVk{0};
std::atomic<int> triggerHotkeyMods{0};
std::atomic<bool> triggerArmed{false};                 // hold-to-arm hotkey state
std::atomic<bool> triggerFeatureEnabled{false};
std::atomic<double> triggerZoneRatio{0.35};
std::atomic<int> triggerDelayMs{30},triggerHoldMs{40},triggerCooldownMs{120};
std::atomic<uint64_t> triggerFireCount{0};
static bool envFlagA(const char* name) {
    char value[8]{};
    const DWORD length=GetEnvironmentVariableA(name,value,8);
    return length==1&&value[0]=='1';
}

bool perfLogEnabled=false; // --perf-log: opt-in PERF file writer, off by default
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
    int wgcSourceW=0,wgcSourceH=0;
    bool wgcDirtyRegions=false;
    bool wgcBorderDisabled=false;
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
    int wgcMinUpdateMs=4;
    std::mutex mtx;
    std::shared_ptr<const std::vector<uint8_t>> pixels;
    int pw=0,ph=0,fw=0,fh=0;
    // Remote inference and CPU-only preview/reticle consumers have separate mailboxes.
    int cpuSidecarW=0,cpuSidecarH=0;
    std::chrono::steady_clock::time_point cpuSidecarCapturedAt{};
    std::atomic<int64_t> lastGpuPreviewCopyNs{0};
    double fps=0,ms=0,callbackWorkMs=0;
    struct TimingSample {
        std::chrono::steady_clock::time_point callback;
        int64_t compositorTicks{};
    };
    std::deque<TimingSample> timingSamples;
    std::deque<std::chrono::steady_clock::time_point> callbackSamples;
    std::deque<std::chrono::steady_clock::time_point> newFrameSamples;
    std::deque<std::pair<std::chrono::steady_clock::time_point,double>> wgcCallbackLagSamples;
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
        double resultAgeMs;
        double gpuMutexWaitMs=-1,gpuSyncWaitMs=-1,callbackWakeMs=-1,callbackLockMs=-1,submitCallMs=-1;
        double captureLockMs=-1,captureFlushMs=-1,gpuSubmitMs=-1,gpuShaderMs=-1,ovProfileSumMs=-1,ovProfileNodes=-1,ovProfileReadMs=-1;
    };
    std::deque<ConsumerSample> consumerSamples;
    std::chrono::steady_clock::time_point latestFrameTime{};
    uint64_t latestFrameSeq=0;
    std::thread schedulerThread;
    std::vector<std::thread> inferenceThreads;
    int inferenceWorkerCount=1;
    std::atomic<uint64_t> supersededResults{0};
    std::thread readbackThread;
    std::thread desktopCaptureThread;
    std::string captureBackend="WGC";
    winrt::com_ptr<IDXGIOutputDuplication> duplication;
    std::string gpuSyncPreference="auto";
    bool preferDxgiOutput1=true;
    std::atomic<bool> usingDxgiOutput1{false};
    std::atomic<double> gpuSyncWaitLastMs{-1.0},gpuBridgeCopyBindLastMs{-1.0};
    std::atomic<double> gpuBridgeAcquireEnqueueMs{-1.0},gpuBridgeCopyEnqueueMs{-1.0},gpuBridgeReleaseEnqueueMs{-1.0},gpuBridgeWaitMs{-1.0},gpuBridgeBindMs{-1.0};
    std::atomic<uint64_t> gpuBridgeCopies{0},gpuBridgeFailures{0};
    std::atomic<uint64_t> gpuSrvCreates{0};
    bool readbackWakeMode=false;
    std::mutex readbackWakeMtx;
    std::condition_variable readbackWakeCv;
    uint64_t readbackWakeGeneration=0;
    std::mutex inferenceMtx;
    AsyncWakeChannels asyncWake;
    bool splitAsyncWake=true,asyncAboveNormal=false;
    bool reuseGpuState=true,gpuTimestampProfile=false,ovOpProfile=false;
    bool remoteCallback=false,persistentGpuBinding=false;
    // PERF(#2): bind the preprocess UAV buffer directly as the OpenVINO input;
    // skips the per-frame D3D11->OpenCL bridge copy and its blocking event wait.
    bool gpuDirectRemote=false;
    std::atomic<uint64_t> gpuPrepStarted{0},gpuPrepFinished{0},gpuInferStarted{0},gpuInferReturned{0};
    std::atomic<int> asyncDispatchPriority{THREAD_PRIORITY_ERROR_RETURN},asyncCompletionPriority{THREAD_PRIORITY_ERROR_RETURN};
    std::condition_variable& completionWaitCv() noexcept {return asyncWake.completionWait(splitAsyncWake);}
    void wakeAsyncDispatch(){asyncWake.notifyDispatch(splitAsyncWake);}
    void wakeAsyncCompletion(){asyncWake.notifyCompletion(splitAsyncWake);}
    void wakeAllInference(){asyncWake.notifyAll();}
    bool pendingInference=false;
    std::shared_ptr<const std::vector<uint8_t>> inferencePixels;
    using Clock=std::chrono::steady_clock;
    struct GpuFrame {winrt::com_ptr<ID3D11Texture2D> texture;winrt::com_ptr<ID3D11ShaderResourceView> view;UINT width=0,height=0;double captureLockMs=-1,captureFlushMs=-1;};
    std::vector<std::shared_ptr<GpuFrame>> gpuFramePool;
    std::shared_ptr<GpuFrame> inferenceGpuFrame;
    std::unique_ptr<GpuPreprocessor> gpuPreprocessor;
    std::atomic<bool> gpuPathEnabled{false};
    bool gpuRemoteDiagnostics=false;
    int gpuDiagEvery=120;
    std::atomic<uint64_t> gpuDiagDispatchCount{0},gpuDiagInputSamples{0},gpuDiagRemoteInputSamples{0},gpuDiagRemoteInputMismatchSamples{0},gpuDiagOutputSamples{0},gpuDiagOutputMismatchSamples{0};
    std::atomic<uint64_t> gpuDiagLastSourceHash{0},gpuDiagSourceHashChanges{0};
    std::atomic<uint64_t> lastOutputHash{0},outputHashChanges{0};
    std::atomic<uint64_t> gpuFrames{0},gpuPoolDrops{0},gpuCompleted{0};
    bool callbackPipeline=false;
    struct AsyncJob {
        bool busy=false,submitted=false,complete=false;
        std::shared_ptr<const std::vector<uint8_t>> pixels;
        std::shared_ptr<GpuFrame> gpu;
        std::vector<uint8_t> diagnosticBgra;
        std::vector<float> diagnosticGpuTensor;
        int width=0,height=0;
        Clock::time_point captured{},dispatched{},completed{};
        YoloRunStats stats{};
        double dispatchWait=0;
        double gpuMutexWait=-1,gpuSyncWait=-1,callbackLockWait=-1,submitCall=-1,gpuSubmit=-1,gpuShader=-1;
        std::exception_ptr error;
    };
    std::array<AsyncJob,2> asyncJobs{};
    std::thread completionThread;
    std::mutex resultMtx;
    std::atomic<uint64_t> callbackCompleted{0};
    int inferenceWidth=0,inferenceHeight=0;
    std::chrono::steady_clock::time_point inferenceCapturedAt{};
    std::chrono::steady_clock::time_point inferenceDispatchedAt{};
    std::atomic<uint64_t> inferenceFrameOverwrites{0};
    std::atomic<uint64_t> inferenceRateSkipped{0};
    std::atomic<int> idleInferenceFps{180},activeInferenceFps{180},currentInferenceCapFps{180};
    std::mutex inferenceRateMtx;
    FrameRateGate rateGate;
    ResourceGovernor resourceGovernor;
    std::atomic<int> observedGpuLoad{-1};
    std::atomic<bool> governorFresh{false};
    std::deque<InferenceRunSample> inferenceRunSamples;
    std::mutex gpuMtx;
    std::atomic<bool> fatalWorkerFailure{false};
    std::atomic<int64_t> lastPreviewInvalidateNs{0};
    std::deque<std::chrono::steady_clock::time_point> readbackSamples;
    double readbackAgeMs=0;
    std::atomic<uint64_t> readbackSkipped{0};
    std::atomic<bool> readbackFailed{false};
    std::atomic<int> appliedConfigRevision{0};
    int benchmarkFps=0;
    std::vector<InferenceRunSample> reportSamples;
    bool reportOverflow=false;
    static constexpr int ConsumerHz=180;
    bool sampleClockLogged=false;
    int wgcBufferCount=3;
    bool eventDispatch=true;
    std::unique_ptr<YoloDetector> detector;
    std::unique_ptr<OpenVinoDetector> ovDetector;

    // Global RMB accessibility control. Deliberately no foreground-window or
    // game-process gate: RMB works regardless of which application is active.
    std::unique_ptr<UdpPidSender> controlSender;
    std::mutex controlMtx;
    std::thread puzzleThread;
    std::atomic<bool> puzzleRunning{false};
    std::atomic<uint64_t> puzzleStarts{0},puzzleStops{0},puzzlePointIndex{0},puzzlePointCount{0};
    std::atomic<uint64_t> puzzleSnapshotRevision{0},puzzleReloads{0},puzzleReloadErrors{0};
    void puzzleLoop(PuzzleTrajectory data,std::filesystem::path snapshotPath,std::wstring requiredProcess) {
        using Clock=std::chrono::steady_clock;
        PuzzlePlayback player(std::move(data));
        puzzlePointCount.store(player.count());
        puzzleSnapshotRevision.store(player.revision());
        const auto origin=Clock::now();
        HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
        if(!timer)timer=CreateWaitableTimerW(nullptr,FALSE,nullptr);
        HWND lastForeground=nullptr;
        bool foregroundAllowed=false,previousBoth=false;
        while(!stopping.load(std::memory_order_acquire)){
            const bool both=(GetAsyncKeyState(VK_LBUTTON)&0x8000)&&(GetAsyncKeyState(VK_RBUTTON)&0x8000);
            const bool chordRising=both&&!previousBoth;
            HWND fg=GetForegroundWindow();
            if(fg!=lastForeground||chordRising){
                lastForeground=fg;
                foregroundAllowed=fg&&lowerWide(processNameForWindow(fg))==requiredProcess;
            }
            // Read the atomically replaced snapshot at each new chord edge.
            // A running trajectory remains immutable and is never interrupted.
            if(chordRising&&foregroundAllowed){
                try {
                    auto latest=loadPuzzleTrajectory(snapshotPath);
                    if(latest.revision!=player.revision()&&player.replaceData(std::move(latest))){
                        puzzleSnapshotRevision.store(player.revision(),std::memory_order_relaxed);
                        puzzlePointCount.store(player.count(),std::memory_order_relaxed);
                        puzzleReloads.fetch_add(1,std::memory_order_relaxed);
                        std::cout<<"[PUZZLE] Loaded saved snapshot #"<<player.revision()<<" for this chord."<<std::endl;
                    }
                } catch(const std::exception& ex) {
                    puzzleReloadErrors.fetch_add(1,std::memory_order_relaxed);
                    std::cerr<<"[PUZZLE] Snapshot reload rejected; retaining last valid snapshot: "<<ex.what()<<std::endl;
                }
            }
            previousBoth=both;
            const bool allowed=foregroundAllowed&&!(GetAsyncKeyState(VK_ESCAPE)&0x8000)&&!controlSender->outputFailed();
            const double nowMs=std::chrono::duration<double,std::milli>(Clock::now()-origin).count();
            const bool was=player.active();
            if(player.updateChord(both,allowed,nowMs)){
                controlSender->setPuzzleArmed(true);
                puzzleStarts.fetch_add(1);
                puzzlePointIndex.store(0);
            }
            if(!both||!allowed){
                controlSender->setPuzzleArmed(false);
                if(was)puzzleStops.fetch_add(1);
            }
            PuzzleStep step;
            // Do not wait on the inference worker. Only the single existing
            // serial writer owns the device, and the two pending sources are
            // independently invalidated.
            while(player.nextDue(nowMs,step)){
                if(stopping.load()||!(GetAsyncKeyState(VK_LBUTTON)&0x8000)||
                    !(GetAsyncKeyState(VK_RBUTTON)&0x8000)||
                    (GetAsyncKeyState(VK_ESCAPE)&0x8000)||GetForegroundWindow()!=lastForeground||
                    !controlSender->sendPuzzleMove(step.x,step.y)){
                    player.cancel();controlSender->setPuzzleArmed(false);
                    puzzleStops.fetch_add(1);break;
                }
                puzzlePointIndex.store(player.index());
            }
            puzzleRunning.store(player.active());
            if(timer){LARGE_INTEGER due;due.QuadPart=-10000;
                if(SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE))WaitForSingleObject(timer,5);
                else std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }else std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        controlSender->setPuzzleArmed(false);
        puzzleRunning.store(false);
        if(timer)CloseHandle(timer);
    }
    std::optional<std::pair<double,double>> latestAimPoint;
    std::optional<std::pair<double,double>> latestPredictedAimPoint;
    int latestAimClass=-1;
    std::mutex targetSelectionMtx;
    std::mutex motionMtx;
    TargetMotionPredictor motionPredictor;
    int higherStreakClass=-1,higherStreakCount=0;
    int lockedTargetClass=-1;
    int pendingLockClass=-1,pendingLockCount=0;
    double lockedTargetVx=0.0,lockedTargetVy=0.0; // 416-space px per ms
    // Velocity is sampled over a >=16 ms baseline, not between adjacent frames:
    // frame generation (XeSS FG etc.) inserts interpolated frames whose
    // per-frame deltas alternate, which made the predictor sway.
    double lockVelRefX=0.0,lockVelRefY=0.0;
    std::chrono::steady_clock::time_point lockVelRefAt{};
    double lockedTargetX=0.0,lockedTargetY=0.0;
    std::chrono::steady_clock::time_point lockedTargetAt{};
    std::atomic<bool> assistHotkeyDown{false};
    std::atomic<bool> assistHotkeyResetPending{false};
    std::atomic<uint64_t> assistHotkeyDownAtMs{0};
    std::atomic<bool> assistFirstOutputPending{false};
    std::atomic<double> assistHotkeyToFirstOutputMs{-1.0};
    // Coherent per-result report. The short-lived report mutex never guards I/O.
    struct ControlReport {
        bool found=false;
        int classId=-1,dx=0,dy=0;
        double errorX=0,errorY=0,rawX=0,rawY=0,enqueueMs=0;
        double pendingX=0,pendingY=0,futureX=0,futureY=0,leadX=0,leadY=0,velocityX=0,velocityY=0,horizon=0;
        bool brakeX=false,brakeY=false;
    };
    std::mutex observationMtx;
    ObservationGap selectedObservationGap; // guarded by observationMtx; diagnostics only
    ControlReport observationReport;
    Clock::time_point lastControlCapturedAt{};
    bool haveControlCapture=false; // guarded by controlMtx
    std::atomic<uint64_t> assistUpdates{0},assistZeroPackets{0};
    std::atomic<uint64_t> assistNoTargetPackets{0},assistNoMoveSuppressed{0};
    std::atomic<uint64_t> assistStaleTargetSuppressed{0},assistSendFailures{0};
    std::atomic<double> assistPidRawX{0.0},assistPidRawY{0.0};
    std::atomic<double> assistPredictedLeadX{0.0},assistPredictedLeadY{0.0};
    std::atomic<double> assistTargetVelocityX{0.0},assistTargetVelocityY{0.0};
    std::atomic<double> assistPredictionHorizonMs{0.0},assistControlEnqueueMs{0.0};
    std::atomic<double> assistPredictionInnovationPx{0.0},assistPredictionRobustWeight{1.0};
    std::atomic<double> assistOutputDispatchLatencyMs{0.0};
    std::atomic<double> assistPredictionFrameAgeHorizonMs{0.0},assistPredictionOutputDelayHorizonMs{0.0};
    std::atomic<double> assistPredictionConfiguredLatencyMs{-1.0};
    std::atomic<int> assistV3MaxStep{0};
    SoftwareLatencyWindow softwareLatency; // guarded by mtx
    std::atomic<double> assistMotionAccelerationX{0.0},assistMotionAccelerationY{0.0};
    std::atomic<double> assistMotionConfidence{0.0};
    std::atomic<double> assistV3PendingX{0},assistV3PendingY{0},assistV3FutureX{0},assistV3FutureY{0};
    std::atomic<bool> assistV3BrakeX{false},assistV3BrakeY{false};
    std::atomic<bool> assistMotionReversalX{false},assistMotionReversalY{false};
    std::atomic<double> assistPidAdaptiveAlphaX{0.0},assistPidAdaptiveAlphaY{0.0};
    std::atomic<double> assistPidEffectiveDX{0.0},assistPidEffectiveDY{0.0};
    std::atomic<bool> assistPidStableX{false},assistPidStableY{false};
    std::atomic<bool> assistPidDLimitedX{false},assistPidDLimitedY{false};
    std::atomic<uint64_t> assistPidReversalCount{0};
    std::atomic<int> assistLastDx{0},assistLastDy{0};
    std::atomic<uint64_t> assistRawMouseMessages{0},assistRawDownEvents{0},assistRawUpEvents{0};
    std::atomic<uint64_t> assistHookDownEvents{0},assistHookUpEvents{0};
    std::atomic<uint64_t> assistPollDownEvents{0},assistPollUpEvents{0};
    std::atomic<uint64_t> assistRawInputForegroundMessages{0},assistRawInputBackgroundMessages{0};
    std::atomic<uint64_t> assistRawInputReadErrors{0};
    std::atomic<uint64_t> assistRawButtonDownObserved{0},assistRawButtonUpObserved{0};
    std::atomic<uint64_t> assistHookButtonDownObserved{0},assistHookButtonUpObserved{0};
    std::atomic<uint64_t> assistPollSamples{0};
    std::atomic<int> assistPollState{-1};
    std::atomic<uint64_t> assistRawRightDownPackets{0},assistRawRightUpPackets{0};
    std::atomic<uint32_t> assistRawButtonFlagsOr{0},assistRawLastButtonFlags{0};
    std::atomic<uintptr_t> assistRawLastDevice{0};
    std::atomic<int> assistLastInputSource{0};
    std::atomic<bool> assistConfigured{false};
    std::atomic<uint64_t> assistCrosshairSuppressed{0};
    std::atomic<bool> crosshairEnabled{false};
    std::atomic<bool> crosshairFound{false};
    std::atomic<double> crosshairX{208.0},crosshairY{208.0},crosshairScore{0.0};
    std::atomic<int> crosshairPixels{0};
    std::atomic<double> crosshairUpdateMs{0.0};
    std::atomic<uint64_t> crosshairProcessedFrames{0},crosshairQueueOverwrites{0},crosshairCenterFallbacks{0};
    std::atomic<bool> crosshairOriginUsingReticle{false};
    std::atomic<bool> crosshairConfigured{false};
    std::atomic<int> crosshairSampleH{0},crosshairSampleS{0},crosshairSampleV{0};
    std::mutex crosshairMtx;
    std::unique_ptr<CrosshairTracker> crosshairTracker;
    std::filesystem::path crosshairConfigPath;
    std::chrono::steady_clock::time_point crosshairLastCapturedAt{};
    struct CrosshairSnapshot {
        std::chrono::steady_clock::time_point capturedAt{};
        bool configured=false,found=false;
        double x=0.0,y=0.0,score=0.0;
        int pixels=0,hue=0,saturation=0,value=0;
        int frameW=0,frameH=0;
    };
    std::thread crosshairThread;
    std::mutex crosshairQueueMtx;
    std::condition_variable crosshairCv;
    bool crosshairPending=false;
    std::shared_ptr<const std::vector<uint8_t>> crosshairQueuedPixels;
    int crosshairQueuedWidth=0,crosshairQueuedHeight=0;
    std::chrono::steady_clock::time_point crosshairQueuedAt{};
    std::mutex crosshairSnapshotMtx;
    std::deque<CrosshairSnapshot> crosshairSnapshots;
    std::mutex settingsMtx;
    PidSettings runtimePidSettings;
    std::atomic<uint32_t> runtimeClassEnabledMask{0x03};
    std::array<std::atomic<int>,7> classHotkeyVirtualKeys{};
    std::array<std::atomic<int>,7> classHotkeyModifiers{};
    std::atomic<int> crosshairSampleHotkeyVk{0x77};
    std::atomic<int> crosshairSampleHotkeyModifiers{0};
    std::atomic<uint64_t> classHotkeyToggleCount{0};
    std::thread runtimeConfigThread;
    std::filesystem::path runtimeConfigPath;
    CrosshairSettings runtimeCrosshairSettings{};
    RuntimeClassHotkey runtimeDeviceOutputHotkey{};
    std::atomic<int> modelInputSize{416};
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
    std::array<float,6> latestRawRow0{},latestBestCandidate{};
    int latestDetectionCount=0;
    int latestFiniteScoreRows=0,latestAboveThresholdRows=0;
    int latestValidClassRows=0,latestValidBoxRows=0,latestBestCandidateIndex=-1;
    uint64_t latestOutputHash=0;
    int latestOutputNonFiniteValues=0,latestScoreNonZeroRows=0;
    float latestScoreMin=0.0f,latestScoreMax=0.0f;
    GpuInputDiagnostics latestGpuInputDiagnostics{};
    GpuOutputDiagnostics latestGpuOutputDiagnostics{};
    std::atomic<bool> inferenceFailed{false};
    std::string inferenceError;
    std::vector<YoloDetection> detections;
    std::atomic<bool> diagnosticOnly{false};
    std::chrono::steady_clock::time_point last{};
    std::atomic<bool> stopping{false};
    PidSettings runtimeSettingsSnapshot() {
        std::lock_guard<std::mutex> lock(settingsMtx);
        return runtimePidSettings;
    }
    void configureClassHotkeys(const RuntimeSettingsFile& settings) {
        uint32_t mask=0;
        for(size_t i=0;i<settings.pid.classes.size();++i) {
            if(settings.pid.classes[i].enabled)mask|=(1u<<i);
            classHotkeyVirtualKeys[i].store(settings.classHotkeys[i].virtualKey,std::memory_order_release);
            classHotkeyModifiers[i].store(settings.classHotkeys[i].modifiers,std::memory_order_release);
        }
        runtimeClassEnabledMask.store(mask,std::memory_order_release);
        crosshairSampleHotkeyVk.store(settings.crosshairSampleHotkey.virtualKey,std::memory_order_release);
        crosshairSampleHotkeyModifiers.store(settings.crosshairSampleHotkey.modifiers,std::memory_order_release);
    }
    void clearControlOutputTelemetry() noexcept {
        assistLastDx.store(0,std::memory_order_relaxed);
        assistLastDy.store(0,std::memory_order_relaxed);
        assistPidRawX.store(0.0,std::memory_order_relaxed);
        assistPidRawY.store(0.0,std::memory_order_relaxed);
        assistControlEnqueueMs.store(0.0,std::memory_order_relaxed);
        assistPredictedLeadX.store(0.0);assistPredictedLeadY.store(0.0);
        assistTargetVelocityX.store(0.0);assistTargetVelocityY.store(0.0);
        assistPredictionHorizonMs.store(0.0);assistMotionConfidence.store(0.0);
        assistV3PendingX.store(0.0);assistV3PendingY.store(0.0);
        assistV3FutureX.store(0.0);assistV3FutureY.store(0.0);
        assistV3BrakeX.store(false);assistV3BrakeY.store(false);
        assistPidAdaptiveAlphaX.store(0.0);assistPidAdaptiveAlphaY.store(0.0);
        assistPidEffectiveDX.store(0.0);assistPidEffectiveDY.store(0.0);
        assistPidStableX.store(false);assistPidStableY.store(false);
        assistPidDLimitedX.store(false);assistPidDLimitedY.store(false);
    }
    void publishControlReport(bool fresh,bool found,int cls,double ex,double ey,Clock::time_point capturedAt) {
        std::lock_guard<std::mutex> reportLock(observationMtx);
        if(!fresh) {
            selectedObservationGap.clear();
            observationReport={};
            return;
        }
        if(!selectedObservationGap.record(found,capturedAt,Clock::now()))return;
        ControlReport out;
        out.found=found;out.classId=found?cls:-1;
        out.errorX=found?ex:0.0;out.errorY=found?ey:0.0;
        out.dx=assistLastDx.load();out.dy=assistLastDy.load();
        out.rawX=assistPidRawX.load();out.rawY=assistPidRawY.load();out.enqueueMs=assistControlEnqueueMs.load();
        out.pendingX=assistV3PendingX.load();out.pendingY=assistV3PendingY.load();
        out.futureX=assistV3FutureX.load();out.futureY=assistV3FutureY.load();
        out.leadX=assistPredictedLeadX.load();out.leadY=assistPredictedLeadY.load();
        out.velocityX=assistTargetVelocityX.load();out.velocityY=assistTargetVelocityY.load();
        out.horizon=assistPredictionHorizonMs.load();
        out.brakeX=assistV3BrakeX.load();out.brakeY=assistV3BrakeY.load();
        observationReport=out;
    }
    void setCrosshairEnabled(bool enabled) {
        {
            std::lock_guard<std::mutex> lock(crosshairMtx);
            if(crosshairTracker)crosshairTracker->setEnabled(enabled);
            crosshairLastCapturedAt={};
        }
        crosshairEnabled.store(enabled,std::memory_order_release);
        {
            std::lock_guard<std::mutex> motionLock(motionMtx);
            motionPredictor.reset();
        }
        {
            std::lock_guard<std::mutex> controlLock(controlMtx);
            if(controlSender)controlSender->reset();
            hasLastPidTarget=false;
            clearControlOutputTelemetry();
            std::lock_guard<std::mutex> reportLock(observationMtx);
            selectedObservationGap.clear();observationReport={};
        }
        {
            std::lock_guard<std::mutex> queueLock(crosshairQueueMtx);
            crosshairPending=false;
            crosshairQueuedPixels.reset();
        }
        {
            std::lock_guard<std::mutex> snapshotLock(crosshairSnapshotMtx);
            crosshairSnapshots.clear();
        }
        crosshairFound.store(false,std::memory_order_relaxed);
        crosshairOriginUsingReticle.store(false,std::memory_order_relaxed);
        crosshairScore.store(0.0,std::memory_order_relaxed);
        crosshairPixels.store(0,std::memory_order_relaxed);
        std::cout<<"[CROSSHAIR] Live setting: "<<(enabled?"ON":"OFF")
                 <<(enabled?"; use configured hotkey for 1.5s calibration":"; ROI center is used")<<std::endl;
    }
    void runtimeConfigLoop() {
        using namespace std::chrono_literals;
        std::filesystem::file_time_type lastWrite{};
        bool haveLast=false;
        while(!stopping.load(std::memory_order_acquire)) {
            try {
                if(std::filesystem::exists(runtimeConfigPath)) {
                    const auto current=std::filesystem::last_write_time(runtimeConfigPath);
                    if(!haveLast||current!=lastWrite) {
                        RuntimeSettingsFile base;
                        base.pid=runtimeSettingsSnapshot();
                        base.roi=roi();
                        base.crosshairEnabled=crosshairEnabled.load(std::memory_order_acquire);
                        base.crosshairSampleHotkey={crosshairSampleHotkeyVk.load(std::memory_order_acquire),crosshairSampleHotkeyModifiers.load(std::memory_order_acquire)};
                        base.deviceOutputHotkey=runtimeDeviceOutputHotkey;
                        base.triggerEnabled=triggerFeatureEnabled.load(std::memory_order_acquire);
        base.triggerZonePct=triggerZoneRatio.load(std::memory_order_acquire)*100.0;
        base.triggerDelayMs=triggerDelayMs.load(std::memory_order_acquire);
        base.triggerHoldMs=triggerHoldMs.load(std::memory_order_acquire);
        base.triggerCooldownMs=triggerCooldownMs.load(std::memory_order_acquire);
        base.triggerHotkey=RuntimeClassHotkey{triggerHotkeyVk.load(std::memory_order_acquire),
            triggerHotkeyMods.load(std::memory_order_acquire)};
        base.aimRadiusPx=aimRadiusPx.load(std::memory_order_acquire);
        base.idleInferenceFps=idleInferenceFps.load(std::memory_order_acquire);
                        base.activeInferenceFps=activeInferenceFps.load(std::memory_order_acquire);
                        {std::lock_guard<std::mutex> lock(inferenceRateMtx);base.resource=resourceGovernor.settings();}
                        {
                            std::lock_guard<std::mutex> crosshairLock(crosshairMtx);
                            base.crosshair=runtimeCrosshairSettings;
                        }
                        RuntimeSettingsFile next;
                        std::string error;
                        if(loadRuntimeSettingsIni(runtimeConfigPath,base,next,error)) {
                            {
                                std::lock_guard<std::mutex> lock(settingsMtx);
                                runtimePidSettings=next.pid;
                            }
                            configureClassHotkeys(next);
                            applyTriggerSettings(next);
                            idleInferenceFps.store(next.idleInferenceFps,std::memory_order_release);
                            activeInferenceFps.store(next.activeInferenceFps,std::memory_order_release);
                            {std::lock_guard<std::mutex> lock(inferenceRateMtx);resourceGovernor.configure(next.resource); }
                            {
                                std::lock_guard<std::mutex> crosshairLock(crosshairMtx);
                                runtimeCrosshairSettings=next.crosshair;
                                if(crosshairTracker) {
                                    crosshairTracker->setSettings(next.crosshair);
                                    crosshairConfigured.store(crosshairTracker->configured(),std::memory_order_relaxed);
                                }
                            }
                            {
                                std::lock_guard<std::mutex> motionLock(motionMtx);
                                motionPredictor.reset();
                            }
                            {
                                std::lock_guard<std::mutex> targetLock(targetSelectionMtx);
                                lockedTargetClass=-1;lockedTargetAt={};
                            }
                            if(next.roi!=roi())resize(next.roi);
                            if(next.crosshairEnabled!=crosshairEnabled.load(std::memory_order_acquire))
                                setCrosshairEnabled(next.crosshairEnabled);
                            appliedConfigRevision.store(next.revision,std::memory_order_release);
                            std::cout<<"[CONFIG] Live settings applied | revision="<<next.revision<<" | ROI="<<roi()
                                     <<" | prediction="<<(next.pid.predictionEnabled?"ON":"OFF")
                                     <<" | crosshair="<<(next.crosshairEnabled?"ON":"OFF")
                                     <<" | inference FPS idle/active="<<next.idleInferenceFps<<"/"<<next.activeInferenceFps
                                     <<" | crosshair mode="<<next.crosshair.colorMode<<std::endl;
                        } else {
                            std::cerr<<"[CONFIG] Live update rejected; previous settings kept: "<<error<<std::endl;
                        }
                        lastWrite=current;haveLast=true;
                    }
                }
            } catch(const std::exception& e) {
                std::cerr<<"[CONFIG] Watcher error: "<<e.what()<<std::endl;
            }
            // Desktop telemetry is PID-bound and monotonic; absent or stale samples fall back.
            {
                std::ifstream f(runtimeConfigPath.parent_path()/L"gpu_load.dat");
                unsigned long pid=0;uint64_t stamp=0;int load=-1;
                const uint64_t now=GetTickCount64();
                std::lock_guard<std::mutex> lock(inferenceRateMtx);
                if(f>>pid>>stamp>>load && pid==GetCurrentProcessId())
                    resourceGovernor.sample(load,stamp,now,activeInferenceFps.load());
                observedGpuLoad.store(resourceGovernor.load(now));
                governorFresh.store(resourceGovernor.fresh(now));
            }
            std::this_thread::sleep_for(150ms);
        }
    }
    void startRuntimeConfigWatcher(const std::filesystem::path& path) {
        runtimeConfigPath=path;
        if(runtimeConfigThread.joinable())return;
        runtimeConfigThread=std::thread([this]{runtimeConfigLoop();});
        std::cout<<"[CONFIG] Live parameter watcher active: "<<runtimeConfigPath.string()<<std::endl;
    }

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
        // PERF(WGC #1): OPT-IN. Capping the DXGI present queue at one frame trips
        // driver bugs in some Intel UMD builds (observed 0xC0000005 inside
        // igd10umt64xe.dll), so the stock 3.1.12 behaviour is kept by default.
        // Enable with CSASSIST_WGC_MAX_LATENCY=1 for a controlled A/B.
        {
            char latencyFlag[8]{};
            const DWORD latencyLength=GetEnvironmentVariableA("CSASSIST_WGC_MAX_LATENCY",latencyFlag,8);
            if(latencyLength==1&&latencyFlag[0]=='1') {
                if(auto device1=dev.try_as<IDXGIDevice1>()) {
                    const HRESULT latencyHr=device1->SetMaximumFrameLatency(1);
                    std::cout<<"[WGC] SetMaximumFrameLatency(1)="<<(SUCCEEDED(latencyHr)?"ok":"unavailable")<<std::endl;
                }
            }
        }
        auto dxgi=dev.as<IDXGIDevice>();
        if(captureBackend=="WGC")check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(),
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

    void enqueueCrosshairFrame(const std::shared_ptr<const std::vector<uint8_t>>& frame,
        int width,int height,std::chrono::steady_clock::time_point capturedAt) {
        if(!crosshairEnabled.load(std::memory_order_acquire)||!frame||frame->empty())return;
        {
            std::lock_guard<std::mutex> lock(crosshairQueueMtx);
            if(crosshairPending&&crosshairQueuedAt>capturedAt)return;
            if(crosshairPending)crosshairQueueOverwrites.fetch_add(1,std::memory_order_relaxed);
            crosshairQueuedPixels=frame;
            crosshairQueuedWidth=width;
            crosshairQueuedHeight=height;
            crosshairQueuedAt=capturedAt;
            crosshairPending=true;
        }
        crosshairCv.notify_one();
    }

    // Crosshair work is deliberately isolated from YOLO inference. The queue
    // has capacity one and always keeps the newest available capture frame.
    void crosshairLoop() {
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_NORMAL);
        while(!stopping.load(std::memory_order_acquire)) {
            std::shared_ptr<const std::vector<uint8_t>> frame;
            int width=0,height=0;
            std::chrono::steady_clock::time_point capturedAt{};
            {
                std::unique_lock<std::mutex> lock(crosshairQueueMtx);
                crosshairCv.wait(lock,[this]{return stopping.load(std::memory_order_acquire)||crosshairPending;});
                if(stopping.load(std::memory_order_acquire))break;
                frame=std::move(crosshairQueuedPixels);
                width=crosshairQueuedWidth;height=crosshairQueuedHeight;
                capturedAt=crosshairQueuedAt;
                crosshairPending=false;
            }
            if(!crosshairEnabled.load(std::memory_order_acquire)||!frame||frame->empty()||width<=0||height<=0)continue;
            CrosshairSnapshot snapshot;
            snapshot.capturedAt=capturedAt;
            snapshot.frameW=width;snapshot.frameH=height;
            {
                std::lock_guard<std::mutex> lock(crosshairMtx);
                if(!crosshairTracker||capturedAt<=crosshairLastCapturedAt)continue;
                const auto started=std::chrono::steady_clock::now();
                double x=width*0.5,y=height*0.5;
                crosshairTracker->updateBgra(frame->data(),width,height,x,y);
                snapshot.configured=crosshairTracker->configured();
                snapshot.found=crosshairTracker->tracking()&&crosshairTracker->lostFrames()<=2;
                snapshot.x=x;snapshot.y=y;
                snapshot.score=crosshairTracker->confidence();
                snapshot.pixels=crosshairTracker->pixelCount();
                snapshot.hue=crosshairTracker->sampleHue();
                snapshot.saturation=crosshairTracker->sampleSaturation();
                snapshot.value=crosshairTracker->sampleValue();
                crosshairLastCapturedAt=capturedAt;
                crosshairUpdateMs.store(std::chrono::duration<double,std::milli>(
                    std::chrono::steady_clock::now()-started).count(),std::memory_order_relaxed);
            }
            crosshairConfigured.store(snapshot.configured,std::memory_order_relaxed);
            crosshairFound.store(snapshot.found,std::memory_order_relaxed);
            crosshairX.store(snapshot.x,std::memory_order_relaxed);
            crosshairY.store(snapshot.y,std::memory_order_relaxed);
            crosshairScore.store(snapshot.score,std::memory_order_relaxed);
            crosshairPixels.store(snapshot.pixels,std::memory_order_relaxed);
            crosshairSampleH.store(snapshot.hue,std::memory_order_relaxed);
            crosshairSampleS.store(snapshot.saturation,std::memory_order_relaxed);
            crosshairSampleV.store(snapshot.value,std::memory_order_relaxed);
            {
                std::lock_guard<std::mutex> lock(crosshairSnapshotMtx);
                crosshairSnapshots.push_back(snapshot);
                while(crosshairSnapshots.size()>12)crosshairSnapshots.pop_front();
            }
            crosshairProcessedFrames.fetch_add(1,std::memory_order_relaxed);
        }
    }

    // Use only a reticle observation from this frame or an earlier nearby frame.
    // If no reticle is visible/configured/fresh, ROI center remains a valid origin.
    bool crosshairOriginForFrame(std::chrono::steady_clock::time_point capturedAt,
        int frameW,int frameH,double& originX,double& originY) {
        originX=208.0;originY=208.0;
        if(!crosshairEnabled.load(std::memory_order_acquire)||frameW<=0||frameH<=0)return false;
        CrosshairSnapshot snapshot;
        bool haveSnapshot=false;
        {
            std::lock_guard<std::mutex> lock(crosshairSnapshotMtx);
            for(auto it=crosshairSnapshots.rbegin();it!=crosshairSnapshots.rend();++it) {
                if(it->capturedAt<=capturedAt) {snapshot=*it;haveSnapshot=true;break;}
            }
        }
        if(!haveSnapshot||!snapshot.found||capturedAt-snapshot.capturedAt>std::chrono::milliseconds(50))return false;
        if(gpuPathEnabled.load(std::memory_order_acquire)&&(snapshot.frameW!=frameW||snapshot.frameH!=frameH))return false;
        originX=snapshot.x*416.0/static_cast<double>(frameW);
        originY=snapshot.y*416.0/static_cast<double>(frameH);
        return true;
    }

    // Set the shared predicate under each waiter mutex before notifying.
    // This also wakes workers when no new desktop frames are arriving.
    void requestWorkerStop() {
        stopping.store(true,std::memory_order_release);
        if(controlSender)controlSender->shutdownPhysicalMask();
        {std::lock_guard<std::mutex> lock(inferenceMtx);}
        wakeAllInference();
        crosshairCv.notify_all();
        {std::lock_guard<std::mutex> lock(readbackWakeMtx);}
        readbackWakeCv.notify_all();
    }
    void publishCpuFrame(std::vector<uint8_t> out, UINT completedWidth, UINT completedHeight, Clock::time_point capturedAt) {
        using clock=Clock;
        if(stopping.load())return;
        const auto completedAt=clock::now();
        const double age=std::chrono::duration<double,std::milli>(
            completedAt-capturedAt).count();
        auto frameData=std::make_shared<const std::vector<uint8_t>>(std::move(out));
        bool published=false;
        // A sidecar must never replace the GPU inference mailbox or schedule host inference.
        if(gpuPathEnabled.load(std::memory_order_acquire)) {
            {
                std::lock_guard<std::mutex> lock(mtx);
                if(capturedAt>=cpuSidecarCapturedAt) {
                    pixels=frameData;
                    cpuSidecarW=static_cast<int>(completedWidth);
                    cpuSidecarH=static_cast<int>(completedHeight);
                    cpuSidecarCapturedAt=capturedAt;
                    readbackSamples.push_back(completedAt);
                    while(!readbackSamples.empty()&&completedAt-readbackSamples.front()>std::chrono::seconds(2))readbackSamples.pop_front();
                    readbackAgeMs=age;published=true;
                }
            }
            if(published) {
                enqueueCrosshairFrame(frameData,static_cast<int>(completedWidth),static_cast<int>(completedHeight),capturedAt);
                requestPreview();
            }
            return;
        }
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
            enqueueCrosshairFrame(frameData,static_cast<int>(completedWidth),
                static_cast<int>(completedHeight),capturedAt);
            if(eventDispatch)
                enqueueInferenceFrame(frameData,static_cast<int>(completedWidth),
                    static_cast<int>(completedHeight),capturedAt,completedAt);
            requestPreview();
        }
    }
    void readbackLoop() {
        using clock=std::chrono::steady_clock;
        const bool wakeQueries=readbackWakeMode||gpuPathEnabled.load(std::memory_order_acquire);
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_ABOVE_NORMAL);
        while(!stopping.load()) {
            uint64_t wakeGeneration=0;
            if(wakeQueries) {
                std::lock_guard<std::mutex> lock(readbackWakeMtx);
                wakeGeneration=readbackWakeGeneration;
            }
            bool hasPendingCopy=false;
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

                        // Allocate before Map so an allocation exception cannot leave a mapped resource.
                        out.resize(static_cast<size_t>(tw)*th*4);
                        D3D11_MAPPED_SUBRESOURCE map{};
                        const HRESULT mapHr=ctx->Map(
                            slots[newest].texture.get(),0,D3D11_MAP_READ,0,&map);
                        if(FAILED(mapHr)) {
                            slots[newest].pending=false;
                            check_hresult(mapHr);
                        }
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
                    if(wakeQueries)
                        for(const auto& slot:slots)hasPendingCopy=hasPendingCopy||slot.pending;
                }

                if(gotFrame) {
                    publishCpuFrame(std::move(out),completedWidth,completedHeight,capturedAt);
                }
            } catch(winrt::hresult_error const& e) {
                {
                    std::lock_guard<std::mutex> lock(mtx);
                    readbackFailed=true;
                }
                std::wcerr<<L"[READBACK] D3D11 error: "<<e.message().c_str()<<L"\n";
                fatalWorkerFailure.store(true,std::memory_order_release);
                requestWorkerStop();
                break;
            } catch(std::exception const& e) {
                {
                    std::lock_guard<std::mutex> lock(mtx);
                    readbackFailed=true;
                }
                std::cerr<<"[READBACK] error: "<<e.what()<<std::endl;
                fatalWorkerFailure.store(true,std::memory_order_release);
                requestWorkerStop();
                break;
            }
            if(wakeQueries) {
                // Wake-driven path for optional CPU sidecar or explicit readback experiment. Sleep until a new submission;
                // pending copies still use nonblocking GetData checks. Windows
                // may round the timeout; do not assume a 250 us wake guarantee.
                std::unique_lock<std::mutex> lock(readbackWakeMtx);
                const auto timeout=hasPendingCopy?std::chrono::microseconds(250):std::chrono::microseconds(20000);
                readbackWakeCv.wait_for(lock,timeout,[&]{
                    return stopping.load()||readbackWakeGeneration!=wakeGeneration;
                });
            } else std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    bool allowInferenceDispatch() {
        using clock=std::chrono::steady_clock;
        const bool active=assistHotkeyDown.load(std::memory_order_acquire);
        const int requested=std::clamp(active?activeInferenceFps.load(std::memory_order_acquire):
            idleInferenceFps.load(std::memory_order_acquire),1,180);
        std::lock_guard<std::mutex> lock(inferenceRateMtx);
        const int cap=benchmarkFps>0?benchmarkFps:resourceGovernor.effectiveCap(requested,GetTickCount64());
        // The default maximum means the legacy unpaced mailbox in this A/B branch.
        // Explicit lower caps, adaptive control and read-only benchmark caps still apply.
        if(benchmarkFps==0 && requested==180 && !resourceGovernor.settings().enabled) {
            currentInferenceCapFps.store(0,std::memory_order_relaxed);
            return true;
        }
        currentInferenceCapFps.store(cap,std::memory_order_relaxed);
        if(!rateGate.allow(clock::now(),cap,active)){inferenceRateSkipped.fetch_add(1,std::memory_order_relaxed);return false;}
        return true;
    }
    void enqueueInferenceFrame(const std::shared_ptr<const std::vector<uint8_t>>& frame,
        int width,int height,std::chrono::steady_clock::time_point capturedAt,
        std::chrono::steady_clock::time_point dispatchedAt) {
        if(!frame||frame->empty()||!allowInferenceDispatch())return;
        {
            std::lock_guard<std::mutex> lock(inferenceMtx);
            if(pendingInference&&inferenceCapturedAt>capturedAt)return;
            if(pendingInference)++inferenceFrameOverwrites;
            inferenceGpuFrame.reset();
            inferencePixels=frame;
            inferenceWidth=width;
            inferenceHeight=height;
            inferenceCapturedAt=capturedAt;
            inferenceDispatchedAt=dispatchedAt;
            pendingInference=true;
        }
        if(callbackPipeline)wakeAsyncDispatch();else asyncWake.dispatch.notify_one();
    }

    void schedulerLoop() {
        // This thread only samples the latest-frame mailbox and publishes a
        // one-slot pending frame. It never calls ONNX Runtime.
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_ABOVE_NORMAL);
        using clock=std::chrono::steady_clock;
        // SAMPLE-CLOCK: emulate the fixed cadence of a capture card. The GPU
        // presentation stream (especially with frame generation) has jittery
        // timestamps; sampling on our own clock and stamping observations on that
        // clock gives V3 a uniform time base. Opt-in via CSASSIST_CAPTURE_CLOCK=Hz.
        int clockHz=0;
        {
            char value[16]{};
            const DWORD length=GetEnvironmentVariableA("CSASSIST_CAPTURE_CLOCK",value,16);
            if(length>0&&length<16)clockHz=std::clamp(std::atoi(value),30,400);
        }
        const int sampleHz=clockHz>0?clockHz:ConsumerHz;
        const auto period=std::chrono::duration_cast<clock::duration>(
            std::chrono::duration<double>(1.0/static_cast<double>(sampleHz)));
        if(clockHz>0&&!sampleClockLogged) {
            sampleClockLogged=true;
            std::cout<<"[CLOCK] fixed sample clock "<<clockHz<<" Hz"<<std::endl;
        }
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

            if(fresh&&clockHz>0) {
            // The frame was presented somewhere in the last tick period; half a
            // period is the average age. This removes the WGC timestamp jitter.
            capturedAt=tickTime-std::chrono::duration_cast<clock::duration>(period/2);
        }
        if(fresh)enqueueInferenceFrame(framePixels,frameW,frameH,capturedAt,clock::now());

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

    void publishResult(std::vector<YoloDetection> results,const YoloRunStats& stats,
        const std::shared_ptr<const std::vector<uint8_t>>& framePixels,int frameW,int frameH,
        Clock::time_point capturedAt,Clock::time_point done,double dispatchWaitMs,
        double gpuMutexWaitMs=-1,double gpuSyncWaitMs=-1,double callbackWakeMs=-1,double callbackLockMs=-1,double submitCallMs=-1,
        double captureLockMs=-1,double captureFlushMs=-1,double gpuSubmitMs=-1,double gpuShaderMs=-1) {
        using clock=Clock;
        std::lock_guard<std::mutex> publishLock(resultMtx);
        if(stopping.load(std::memory_order_acquire))return;
        if(stats.outputHash){
            const uint64_t previous=lastOutputHash.exchange(stats.outputHash,std::memory_order_relaxed);
            if(previous&&previous!=stats.outputHash)outputHashChanges.fetch_add(1,std::memory_order_relaxed);
        }
        done=clock::now();
                const double endAge=std::chrono::duration<double,std::milli>(
                    done-capturedAt).count();
                const PidSettings cfg=runtimeSettingsSnapshot();

                // Read a recent reticle observation produced by the independent worker.
                // Missing/stale reticle observations intentionally fall back to ROI center.
                double aimOriginX=208.0,aimOriginY=208.0;
                const bool reticleFound=crosshairOriginForFrame(capturedAt,frameW,frameH,aimOriginX,aimOriginY);
                crosshairOriginUsingReticle.store(crosshairEnabled.load(std::memory_order_acquire)&&reticleFound,
                    std::memory_order_relaxed);
                if(crosshairEnabled.load(std::memory_order_acquire)&&!reticleFound)
                    crosshairCenterFallbacks.fetch_add(1,std::memory_order_relaxed);

                // Priority-first target selection with same-class spatial lock.
                std::optional<std::pair<double,double>> aim;
                std::optional<std::pair<double,double>> previewAim;
                int aimClass=-1;
                bool aimFromMemory=false;
                bool sameClassContinuation=false;
                double aimErrorX=0.0,aimErrorY=0.0;
    double aimBoxW=0.0,aimBoxH=0.0;
                float aimConfidence=-1.0f;
                int bestPriority=std::numeric_limits<int>::max();
                double bestMetric=std::numeric_limits<double>::infinity();
                const uint32_t activeClassMask=runtimeClassEnabledMask.load(std::memory_order_acquire);
                if(controlSender) {
                    int previousClass=-1;
                    double previousX=208.0,previousY=208.0;
                    bool lockValid=false;
                    {
                        std::lock_guard<std::mutex> lock(targetSelectionMtx);
                        // LOCK: a selected class stays selected for 300 ms (measured in
                        // capture time, so a slow frame cannot shorten the window).
                        const long long lockAgeMs=lockedTargetClass>=0?
                            std::chrono::duration_cast<std::chrono::milliseconds>(
                                capturedAt-lockedTargetAt).count():
                            std::numeric_limits<long long>::max();
                        lockValid=lockedTargetClass>=0&&lockAgeMs<300;
                        if(lockValid) {
                            previousClass=lockedTargetClass;
                            previousX=lockedTargetX;
                            previousY=lockedTargetY;
                        }
                    }
                    // TRACK: association distance is measured to the predicted
                    // position (last point + velocity x time), not the stale point.
                    double predictedX=previousX,predictedY=previousY;
                    if(lockValid) {
                        const double ageMs=static_cast<double>(
                            std::chrono::duration_cast<std::chrono::milliseconds>(
                                capturedAt-lockedTargetAt).count());
                        const double spanMs=std::clamp(ageMs,0.0,60.0);
                        predictedX+=lockedTargetVx*spanMs;
                        predictedY+=lockedTargetVy*spanMs;
                    }
                    auto consider=[&](const YoloDetection& det) {
                        if(det.classId<0||det.classId>=static_cast<int>(cfg.classes.size()))return;
                        const auto& classCfg=cfg.classes[static_cast<size_t>(det.classId)];
                        if((activeClassMask&(1u<<det.classId))==0)return;
                        // HYSTERESIS: acquiring needs the normal threshold; keeping
                        // the already locked class accepts ~0.07 lower confidence, so a
                        // far small head does not drop the lock for one weak frame.
                        float confFloor=std::max(cfg.minConfidence,classCfg.minConfidence);
                        if(lockValid&&det.classId==previousClass)
                            confFloor=std::max(0.12f,confFloor-0.07f);
                        if(!std::isfinite(det.confidence)||det.confidence<confFloor)return;
                        const int priority=classCfg.priority;
                        const double boxW=det.x2-det.x1,boxH=det.y2-det.y1;
                        const double centerX=det.x1+boxW*classCfg.xRatio;
                        const double targetY=det.y1+boxH*classCfg.yRatio;
                        if(!std::isfinite(centerX)||!std::isfinite(targetY))return;
                        const double dx=centerX-aimOriginX,dy=targetY-aimOriginY;
                        const bool sameLockedClass=lockValid&&det.classId==previousClass;
                        // While locked, ALL candidates are scored by distance to the
                        // locked point: a head that takes over from a body must be the
                        // head of THIS enemy, not whichever head is nearest the reticle.
                        const double mx=lockValid?centerX-previousX:dx;
                        const double my=lockValid?targetY-previousY:dy;
                        const double metric=mx*mx+my*my;
                        // Identity gate: while locked, a same-class box that jumped more
                        // than 90 px away is a different enemy, not our target.
                        if(sameLockedClass&&metric>90.0*90.0)return;
                        // AIM-RADIUS: measured from the reticle itself, not from the
                        // previous lock point (the old code mixed the two distances).
                        const int radiusLimit=aimRadiusPx.load(std::memory_order_relaxed);
                        if(radiusLimit>0&&
                           assistHotkeyDown.load(std::memory_order_relaxed)&&
                           dx*dx+dy*dy>static_cast<double>(radiusLimit)*radiusLimit)return;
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
                            aimBoxW=boxW;
                            aimBoxH=boxH;
                            previewAim=std::make_pair(centerX,targetY);
                            aim=std::make_pair(centerX/416.0*frameW,targetY/416.0*frameH);
                        }
                    };
                    // LOCK(1): the locked class outranks the priority numbers, so one
                    // missing head frame cannot hand the aim to the body and back.
                    if(lockValid) {
                        const int lockedPriority=(previousClass>=0&&
                            previousClass<static_cast<int>(cfg.classes.size()))?
                            cfg.classes[static_cast<size_t>(previousClass)].priority:
                            std::numeric_limits<int>::max();
                        // First the locked class alone: a one-frame head dropout must
                        // not move the aim to the body and back.
                        for(const auto& det:results)
                            if(det.classId==previousClass)consider(det);
                        // A class that OUTRANKS the locked one (HEAD over BODY) may
                        // take over, but only after it has been continuously eligible
                        // for 2 frames. Accepting it at once made a single flickering
                        // head frame hop the aim between head and body (jitter).
                        bool higherSeen=false;
                        int higherClass=-1;
                        for(const auto& det:results) {
                            if(det.classId<0||
                               det.classId>=static_cast<int>(cfg.classes.size()))continue;
                            if(det.classId==previousClass)continue;
                            const auto& classCfg=cfg.classes[static_cast<size_t>(det.classId)];
                            if(classCfg.priority>=lockedPriority)continue;
                            if((activeClassMask&(1u<<det.classId))==0)continue;
                            if(!std::isfinite(det.confidence)||
                               det.confidence<std::max(cfg.minConfidence,classCfg.minConfidence))
                                continue;
                            const double boxW=det.x2-det.x1,boxH=det.y2-det.y1;
                            const double cx=det.x1+boxW*classCfg.xRatio;
                            const double cy=det.y1+boxH*classCfg.yRatio;
                            if(!std::isfinite(cx)||!std::isfinite(cy))continue;
                            const int radiusLimit=aimRadiusPx.load(std::memory_order_relaxed);
                            if(radiusLimit>0&&assistHotkeyDown.load(std::memory_order_relaxed)) {
                                const double ddx=cx-aimOriginX,ddy=cy-aimOriginY;
                                if(ddx*ddx+ddy*ddy>
                                   static_cast<double>(radiusLimit)*radiusLimit)continue;
                            }
                            higherSeen=true;
                            higherClass=det.classId;
                            break;
                        }
                        if(higherSeen&&higherClass==higherStreakClass)
                            ++higherStreakCount;
                        else {
                            higherStreakClass=higherClass;
                            higherStreakCount=higherSeen?1:0;
                        }
                        if(higherSeen&&higherStreakCount>=2) {
                            for(const auto& det:results)
                                if(det.classId==higherClass)consider(det);
                        }
                    } else {
                        higherStreakClass=-1;
                        higherStreakCount=0;
                    }
                    if(!aim) {
                        const long long memoryAgeMs=lockedTargetClass>=0?
                            std::chrono::duration_cast<std::chrono::milliseconds>(
                                capturedAt-lockedTargetAt).count():
                            std::numeric_limits<long long>::max();
                        if(lockValid&&memoryAgeMs<80) {
                            // LOCK(2): short memory: keep pulling to the extrapolated
                            // point for 80 ms instead of jumping to another class.
                            // Displacement is clamped so one bad velocity sample cannot
                            // drag the aim across the screen. The box size is unknown,
                            // so the auto-trigger zone stays closed.
                            const double spanMs=std::clamp(
                                static_cast<double>(memoryAgeMs),0.0,80.0);
                            double memX=previousX+lockedTargetVx*spanMs;
                            double memY=previousY+lockedTargetVy*spanMs;
                            const double offX=memX-previousX,offY=memY-previousY;
                            const double offLen=std::sqrt(offX*offX+offY*offY);
                            if(offLen>60.0) {
                                memX=previousX+offX*60.0/offLen;
                                memY=previousY+offY*60.0/offLen;
                            }
                            aimErrorX=memX-aimOriginX;
                            aimErrorY=memY-aimOriginY;
                            aimClass=previousClass;
                            aimConfidence=0.0f;
                            aimBoxW=0.0;
                            aimBoxH=0.0;
                            previewAim=std::make_pair(memX,memY);
                            aim=std::make_pair(memX/416.0*frameW,memY/416.0*frameH);
                            aimFromMemory=true;
                        } else {
                            for(const auto& det:results)consider(det);
                        }
                    }
                    sameClassContinuation=lockValid&&aim&&previousClass>=0&&
                        aimClass==previousClass;
                }
                bool isLatest=false;
                {
                    std::lock_guard<std::mutex> lock(mtx);
                    // Preserve V1.15 latest-frame ordering and statistics.
                    isLatest=capturedAt>=lastDetectionFrameTime;
                    if(isLatest) {
                        const auto observedAt=Clock::now();
                        if(capturedAt>lastDetectionFrameTime)softwareLatency.observe(
                            std::chrono::duration<double,std::milli>(observedAt-capturedAt).count(),observedAt);
                        detections=std::move(results);
                        latestAimPoint=previewAim;
                        latestAimClass=aim?aimClass:-1;
                        lastDetectionFrameTime=capturedAt;
                    } else {
                        ++supersededResults;
                    }
                    inferenceSamples.push_back(done);
                    inferenceRunSamples.push_back(
                        {done,stats.preprocessMs,stats.inferenceMs,stats.postprocessMs,dispatchWaitMs,endAge,gpuMutexWaitMs,gpuSyncWaitMs,callbackWakeMs,callbackLockMs,submitCallMs,captureLockMs,captureFlushMs,gpuSubmitMs,gpuShaderMs,stats.ovProfileSumMs,stats.ovProfileNodes,stats.ovProfileReadMs});
                    if(reportSamples.size()<4096)reportSamples.push_back(inferenceRunSamples.back());else reportOverflow=true;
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
                        latestBestCandidate=stats.bestCandidate;
                        latestBestCandidateIndex=stats.bestCandidateIndex;
                        latestOutputHash=stats.outputHash;
                        latestOutputNonFiniteValues=stats.outputNonFiniteValues;
                        latestScoreNonZeroRows=stats.scoreNonZeroRows;
                        latestScoreMin=stats.scoreMin;latestScoreMax=stats.scoreMax;
                        if(stats.gpuInput.valid||!stats.gpuInput.error.empty())latestGpuInputDiagnostics=stats.gpuInput;
                        if(stats.gpuOutput.valid||!stats.gpuOutput.error.empty())latestGpuOutputDiagnostics=stats.gpuOutput;
                        latestFiniteScoreRows=stats.finiteScoreRows;
                        latestAboveThresholdRows=stats.aboveThresholdRows;
                        latestValidClassRows=stats.validClassRows;
                        latestValidBoxRows=stats.validBoxRows;
                        latestDetectionCount=stats.detectionCount;
                        inferenceEndAgeMs=endAge;
                    }
                }

                // V2.1.0: the original V3 controller owns prediction and control.
                // The selected measurement is never pre-predicted by the legacy observer.
                if(isLatest){
                    std::lock_guard<std::mutex> lock(mtx);latestPredictedAimPoint.reset();
                }

                if(isLatest && aim && previewAim && !aimFromMemory) {
                    std::lock_guard<std::mutex> lock(targetSelectionMtx);
                    // ACQ: a new class must be picked twice in a row before it owns
                    // the lock; one noisy frame cannot steal the target.
                    if(aimClass!=lockedTargetClass) {
                        if(pendingLockClass==aimClass)++pendingLockCount;
                        else {pendingLockClass=aimClass;pendingLockCount=1;}
                    } else {
                        pendingLockClass=aimClass;pendingLockCount=2;
                    }
                    if(pendingLockCount>=2) {
                        if(lockedTargetClass==aimClass) {
                            const auto refAt=lockVelRefAt.time_since_epoch().count()!=0?
                                lockVelRefAt:lockedTargetAt;
                            const double dtMs=static_cast<double>(
                                std::chrono::duration_cast<std::chrono::milliseconds>(
                                    capturedAt-refAt).count());
                            if(dtMs>=16.0) {
                                double vx=(previewAim->first-lockVelRefX)/dtMs;
                                double vy=(previewAim->second-lockVelRefY)/dtMs;
                                // clamp to a plausible 416-space speed (<= 5 px/ms)
                                const double speed=std::sqrt(vx*vx+vy*vy);
                                if(speed>5.0) {vx*=5.0/speed;vy*=5.0/speed;}
                                lockedTargetVx=lockedTargetVx==0.0?vx:
                                    0.5*lockedTargetVx+0.5*vx;
                                lockedTargetVy=lockedTargetVy==0.0?vy:
                                    0.5*lockedTargetVy+0.5*vy;
                                lockVelRefX=previewAim->first;
                                lockVelRefY=previewAim->second;
                                lockVelRefAt=capturedAt;
                            }
                        } else {
                            lockedTargetVx=0.0;
                            lockedTargetVy=0.0;
                            lockVelRefX=previewAim->first;
                            lockVelRefY=previewAim->second;
                            lockVelRefAt=capturedAt;
                        }
                        lockedTargetClass=aimClass;
                        lockedTargetX=previewAim->first;
                        lockedTargetY=previewAim->second;
                        lockedTargetAt=capturedAt;
                    }
                }

                // Fail-closed output: held hotkey + fresh target + non-zero quantized movement are required.
                // Crosshair tracking is optional; missing observations use ROI center.
                if(controlSender && isLatest && !stopping.load(std::memory_order_acquire)) {
                    std::lock_guard<std::mutex> controlLock(controlMtx);
                    const auto observationNow=Clock::now();
                    // Reject duplicate/backwards completions under the same lock as
                    // output processing; a late worker cannot overwrite a newer report.
                    if(haveControlCapture&&capturedAt<=lastControlCapturedAt) {
                        std::lock_guard<std::mutex> reportLock(observationMtx);
                        selectedObservationGap.noteRejected();
                        return;
                    }
                    if(capturedAt<=observationNow) {
                        lastControlCapturedAt=capturedAt;haveControlCapture=true;
                    }
                    controlSender->updateSettings(cfg);
                    const auto isObservationFresh=[&] {
                        const double age=std::chrono::duration<double,std::milli>(Clock::now()-capturedAt).count();
                        return std::isfinite(age)&&age>=0.0&&age<=100.0;
                    };
                    bool observationFresh=isObservationFresh();
                    clearControlOutputTelemetry();
                    const auto resetOutput=[&] {
                        // Only the transition away from a used controller needs reset.
                        // The already-cleared idle state has no queued PID contribution.
                        if(hasLastPidTarget)controlSender->reset();
                        hasLastPidTarget=false;
                        clearControlOutputTelemetry();
                    };
                    if(assistHotkeyResetPending.exchange(false,std::memory_order_acq_rel))resetOutput();
                    observationFresh=isObservationFresh();
                    controlSender->publishPhysicalObservation(observationFresh&&aim.has_value(),capturedAt);
                    const bool keyHeld=assistHotkeyDown.load(std::memory_order_acquire);
                    if(!keyHeld) {
                        resetOutput();
                    } else if(!aim) {
                        assistNoTargetPackets.fetch_add(1,std::memory_order_relaxed);
                        resetOutput();
                    } else if(!observationFresh) {
                        assistStaleTargetSuppressed.fetch_add(1,std::memory_order_relaxed);
                        resetOutput();
                    } else {
                        const double targetX=aim->first;
                        const double targetY=aim->second;
                        const double jumpX=targetX-lastPidTargetX;
                        const double jumpY=targetY-lastPidTargetY;
                const double jumpSq=jumpX*jumpX+jumpY*jumpY;
                // A moderate jump while still on the same locked target is recoil
                // or a fast strafe, not a new target: keep the controller state.
                const bool toleratedJump=sameClassContinuation&&
                    jumpSq<=200.0*200.0;
                if(!hasLastPidTarget || aimClass!=lastPidTargetClass ||
                   (!toleratedJump&&jumpSq>80.0*80.0)) {
                            controlSender->reset();
                        }
                        lastPidTargetClass=aimClass;
                        lastPidTargetX=targetX;
                        lastPidTargetY=targetY;
                        hasLastPidTarget=true;
                        // TRIGGER: only while the dedicated hotkey is held, and only
                        // when the reticle sits inside the configured box zone.
                        if(triggerArmed.load(std::memory_order_relaxed)&&
                           triggerFeatureEnabled.load(std::memory_order_relaxed)) {
                            const double zone=triggerZoneRatio.load(std::memory_order_relaxed);
                            const double halfW=aimBoxW*zone*0.5,halfH=aimBoxH*zone*0.5;
                            if(std::abs(aimErrorX)<=halfW&&std::abs(aimErrorY)<=halfH) {
                                controlSender->requestTrigger(observationNow);
                                triggerFireCount.fetch_add(1,std::memory_order_relaxed);
                            } else {
                                controlSender->cancelTrigger();
                            }
                        } else {
                            controlSender->cancelTrigger();
                        }
                        // A release may arrive while this frame is being prepared.
                        // Recheck the atomic gate immediately before enqueueing output.
                        observationFresh=isObservationFresh();
                        if(stopping.load(std::memory_order_acquire)||!assistHotkeyDown.load(std::memory_order_acquire)||
                           assistHotkeyResetPending.load(std::memory_order_acquire)||!observationFresh) {
                            if(!observationFresh)assistStaleTargetSuppressed.fetch_add(1,std::memory_order_relaxed);
                            resetOutput();
                            // Do not erase a concurrently published hotkey edge.
                        } else {
                            const double originFrameX=aimOriginX/416.0*frameW;
                            const double originFrameY=aimOriginY/416.0*frameH;
                            const double scaleX=static_cast<double>(frameW)/416.0;
                            const double scaleY=static_cast<double>(frameH)/416.0;
                            const auto controlStarted=Clock::now();
                            controlSender->setModelInputSize(modelInputSize.load(std::memory_order_relaxed));
                            const auto result=controlSender->send(targetX,targetY,originFrameX,originFrameY,capturedAt);
                            const auto& vx=controlSender->v3DiagX();const auto& vy=controlSender->v3DiagY();
                            assistPredictedLeadX.store(vx.predict_px/scaleX);assistPredictedLeadY.store(vy.predict_px/scaleY);
                            assistTargetVelocityX.store(vx.velocity/scaleX);assistTargetVelocityY.store(vy.velocity/scaleY);
                            const double effectiveV3LatencyMs=controlSender->v3EffectiveLatencyMs();
                            assistPredictionHorizonMs.store((cfg.v3.ffX||cfg.v3.ffY)?effectiveV3LatencyMs+cfg.v3.predictMs:0.0);
                            assistPredictionConfiguredLatencyMs.store(effectiveV3LatencyMs);
                            assistV3MaxStep.store(static_cast<int>(std::lround(controlSender->v3MaxStepLimit())));
                            assistV3PendingX.store(vx.pending_px);assistV3PendingY.store(vy.pending_px);
                            assistV3FutureX.store(vx.future_error);assistV3FutureY.store(vy.future_error);
                            assistV3BrakeX.store(vx.brake_clamped);assistV3BrakeY.store(vy.brake_clamped);
                            if(vx.valid||vy.valid){std::lock_guard<std::mutex> lock(mtx);
                                latestPredictedAimPoint=std::make_pair(previewAim->first+vx.predict_px/scaleX,previewAim->second+vy.predict_px/scaleY);}
                            assistControlEnqueueMs.store(std::chrono::duration<double,std::milli>(
                                Clock::now()-controlStarted).count(),std::memory_order_relaxed);
                            assistPidRawX.store(controlSender->lastRawX(),std::memory_order_relaxed);
                            assistPidRawY.store(controlSender->lastRawY(),std::memory_order_relaxed);
                            assistPidAdaptiveAlphaX.store(controlSender->lastAdaptiveAlphaX(),std::memory_order_relaxed);
                            assistPidAdaptiveAlphaY.store(controlSender->lastAdaptiveAlphaY(),std::memory_order_relaxed);
                            assistPidEffectiveDX.store(controlSender->lastEffectiveDTermX(),std::memory_order_relaxed);
                            assistPidEffectiveDY.store(controlSender->lastEffectiveDTermY(),std::memory_order_relaxed);
                            assistPidStableX.store(controlSender->lastStableTrackingX(),std::memory_order_relaxed);
                            assistPidStableY.store(controlSender->lastStableTrackingY(),std::memory_order_relaxed);
                            assistPidDLimitedX.store(controlSender->lastDTermLimitedX(),std::memory_order_relaxed);
                            assistPidDLimitedY.store(controlSender->lastDTermLimitedY(),std::memory_order_relaxed);
                            assistPidReversalCount.store(controlSender->pidReversalCount(),std::memory_order_relaxed);
                            assistLastDx.store(controlSender->lastDx(),std::memory_order_relaxed);
                            assistLastDy.store(controlSender->lastDy(),std::memory_order_relaxed);
                            if(result==UdpSendResult::Sent) {
                                assistUpdates.fetch_add(1,std::memory_order_relaxed);
                                if(assistFirstOutputPending.exchange(false,std::memory_order_acq_rel)) {
                                    const uint64_t downAt=assistHotkeyDownAtMs.load(std::memory_order_acquire);
                                    const uint64_t now=GetTickCount64();
                                    if(now>=downAt)assistHotkeyToFirstOutputMs.store(
                                        static_cast<double>(now-downAt),std::memory_order_relaxed);
                                }
                            } else if(result==UdpSendResult::NoMovement) {
                                assistNoMoveSuppressed.fetch_add(1,std::memory_order_relaxed);
                            } else {
                                assistSendFailures.fetch_add(1,std::memory_order_relaxed);
                                std::cerr<<"[OUTPUT] UDP/MAKCU send failed"<<std::endl;
                            }
                        }
                    }
                    publishControlReport(observationFresh&&isObservationFresh(),aim.has_value(),aimClass,aimErrorX,aimErrorY,capturedAt);
                }
                requestPreview();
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
                asyncWake.dispatch.wait(lock,[this] {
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
                publishResult(std::move(results),stats,framePixels,frameW,frameH,capturedAt,done,dispatchWaitMs);
            } catch(const std::exception& e) {
                {
                    std::lock_guard<std::mutex> lock(mtx);
                    inferenceFailed=true;
                    inferenceError=e.what();
                }
                std::cerr<<"[ERROR] Inference worker "<<workerId<<" failed: "<<e.what()<<std::endl;
                fatalWorkerFailure.store(true,std::memory_order_release);
                requestWorkerStop();
                break;
            }
        }
    }

    bool enqueueGpuFrame(ID3D11Texture2D* src,UINT w,UINT h,int x,int y,Clock::time_point captured) {
        if(stopping.load()||!allowInferenceDispatch())return true;
        std::shared_ptr<GpuFrame> out;
        const auto captureLockStart=Clock::now();
        {
            std::lock_guard<std::mutex> lock(gpuMtx);
            const double captureLock=std::chrono::duration<double,std::milli>(Clock::now()-captureLockStart).count();
            for(auto& f:gpuFramePool)if(f.use_count()==1){out=f;break;}
            if(!out&&gpuFramePool.size()<4){out=std::make_shared<GpuFrame>();gpuFramePool.push_back(out);}
            if(!out){++gpuPoolDrops;return true;}
            if(!out->texture||out->width!=w||out->height!=h){
                auto texture=gpuPreprocessor->makeTexture(w,h);auto view=gpuPreprocessor->makeView(texture.get());
                out->view=std::move(view);out->texture=std::move(texture);out->width=w;out->height=h;++gpuSrvCreates;
            }
            D3D11_BOX box{static_cast<UINT>(x),static_cast<UINT>(y),0,static_cast<UINT>(x)+w,static_cast<UINT>(y)+h,1};
            ctx->CopySubresourceRegion(out->texture.get(),0,0,0,0,src,0,&box);
            // Submit while the WGC frame is still alive; same immediate context orders the shader after this crop.
            const auto flushStart=Clock::now();ctx->Flush();
            out->captureLockMs=captureLock;out->captureFlushMs=std::chrono::duration<double,std::milli>(Clock::now()-flushStart).count();
        }
        const auto now=Clock::now();
        {
            std::lock_guard<std::mutex> lock(inferenceMtx);
            if(stopping.load())return true;
            if(pendingInference&&inferenceCapturedAt>captured)return true;
            if(pendingInference)++inferenceFrameOverwrites;
            inferencePixels.reset();inferenceGpuFrame=std::move(out);
            inferenceWidth=static_cast<int>(w);inferenceHeight=static_cast<int>(h);
            inferenceCapturedAt=captured;inferenceDispatchedAt=now;pendingInference=true;
        }
        {std::lock_guard<std::mutex> lock(mtx);
            if(captured>=latestFrameTime){latestFrameTime=captured;++latestFrameSeq;pw=static_cast<int>(w);ph=static_cast<int>(h);}
            consumerSamples.push_back({now,true});while(!consumerSamples.empty()&&now-consumerSamples.front().when>std::chrono::seconds(2))consumerSamples.pop_front();}
        ++gpuFrames;wakeAsyncDispatch();return true;
    }
    int freeAsyncSlot() const {
        for(int i=0;i<inferenceWorkerCount;++i)if(!asyncJobs[i].busy)return i;
        return -1;
    }
    int completedAsyncSlot() const {
        int best=-1;
        for(int i=0;i<inferenceWorkerCount;++i)if(asyncJobs[i].busy&&asyncJobs[i].submitted&&asyncJobs[i].complete && (best<0||asyncJobs[i].completed<asyncJobs[best].completed))best=i;
        return best;
    }
    void asyncFailure(const char* stage,const std::exception& e) {
        writeCoreErrorLog(std::string("async ")+stage+": "+e.what());
        {std::lock_guard<std::mutex> lock(mtx);inferenceFailed=true;inferenceError=e.what();}
        std::cerr<<"[ERROR] Async "<<stage<<": "<<e.what()<<std::endl;
        fatalWorkerFailure.store(true,std::memory_order_release);requestWorkerStop();
    }
    // Exactly one dispatcher. GPU completion callbacks only publish a fixed-slot
    // record; they do not run PID, decode, GUI, or capture operations.
    void asyncDispatchLoop() {
        if(asyncAboveNormal&&!SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_ABOVE_NORMAL))std::cerr<<"[SCHED] Dispatcher priority request failed"<<std::endl;
        asyncDispatchPriority.store(GetThreadPriority(GetCurrentThread()));
        while(!stopping.load()) {
            int id=-1;
            {
                std::unique_lock<std::mutex> lock(inferenceMtx);
                asyncWake.dispatch.wait(lock,[&]{return stopping.load()||(pendingInference&&freeAsyncSlot()>=0);});
                if(stopping.load())break;
                id=freeAsyncSlot();auto& job=asyncJobs[id];job=AsyncJob{};job.busy=true;
                job.pixels=std::move(inferencePixels);job.gpu=std::move(inferenceGpuFrame);
                job.width=inferenceWidth;job.height=inferenceHeight;job.captured=inferenceCapturedAt;job.dispatched=inferenceDispatchedAt;pendingInference=false;
            }
            try {
                auto& job=asyncJobs[id];const auto now=Clock::now();
                job.stats.frameAgeMs=static_cast<float>(std::chrono::duration<double,std::milli>(now-job.captured).count());
                job.dispatchWait=std::chrono::duration<double,std::milli>(now-job.dispatched).count();
                if(job.gpu){
                    ++gpuPrepStarted;
                    const double wait=gpuPreprocessor->run(job.gpu->texture.get(),job.gpu->width,job.gpu->height,id,gpuMtx,job.gpu->view.get(),&job.gpuMutexWait,&job.gpuSubmit,&job.gpuShader);
                    job.gpuSyncWait=wait;
                    gpuSyncWaitLastMs.store(wait,std::memory_order_relaxed);
                    ++gpuPrepFinished;
                    if(gpuRemoteDiagnostics){
                        const uint64_t sequence=gpuDiagDispatchCount.fetch_add(1,std::memory_order_relaxed)+1;
                        if(sequence%static_cast<uint64_t>(gpuDiagEvery)==0){
                            try{
                                gpuPreprocessor->diagnose(job.gpu->texture.get(),job.gpu->width,job.gpu->height,
                                    id,gpuMtx,job.diagnosticBgra,job.stats.gpuInput,&job.diagnosticGpuTensor);
                                if(job.stats.gpuInput.valid){
                                    gpuDiagInputSamples.fetch_add(1,std::memory_order_relaxed);
                                    const uint64_t previous=gpuDiagLastSourceHash.exchange(
                                        job.stats.gpuInput.sourceHash,std::memory_order_relaxed);
                                    if(previous&&previous!=job.stats.gpuInput.sourceHash)
                                        gpuDiagSourceHashChanges.fetch_add(1,std::memory_order_relaxed);
                                }
                            }catch(const std::exception& e){
                                job.stats.gpuInput.error=e.what();
                                std::cerr<<"[GPU-DIAG] Input readback failed: "<<e.what()<<std::endl;
                            }
                        }
                    }
                    const auto bridgeStart=Clock::now();
                    OpenVinoDetector::BridgeTimings bridgeTiming;
                    try {
                        if(gpuDirectRemote) {
                            try {
                                ovDetector->prepareRemoteDirect(id,now,job.stats);
                            } catch(const std::exception& directError) {
                                // Self-healing: never stop a session because the direct
                                // binding is unsupported by this driver. Demote to the
                                // bridge copy path and continue with the same frame.
                                gpuDirectRemote=false;
                                ovDetector->disableDirectRemote();
                                writeCoreErrorLog(std::string("direct remote demoted to bridge: ")+directError.what());
                                std::cerr<<"[GPU-INPUT] Direct RemoteTensor failed at runtime; "
                                         <<"switching to the bridge copy path. Reason: "
                                         <<directError.what()<<std::endl;
                                ovDetector->prepareRemote(id,now,job.stats,&bridgeTiming);
                            }
                        } else {
                            ovDetector->prepareRemote(id,now,job.stats,&bridgeTiming);
                        }
                    }
                    catch(...){++gpuBridgeFailures;throw;}
                    gpuBridgeCopyBindLastMs.store(std::chrono::duration<double,std::milli>(Clock::now()-bridgeStart).count(),std::memory_order_relaxed);
                    gpuBridgeAcquireEnqueueMs.store(bridgeTiming.acquireEnqueueMs,std::memory_order_relaxed);
                    gpuBridgeCopyEnqueueMs.store(bridgeTiming.copyEnqueueMs,std::memory_order_relaxed);
                    gpuBridgeReleaseEnqueueMs.store(bridgeTiming.releaseEnqueueMs,std::memory_order_relaxed);
                    gpuBridgeWaitMs.store(bridgeTiming.waitMs,std::memory_order_relaxed);
                    gpuBridgeBindMs.store(bridgeTiming.bindMs,std::memory_order_relaxed);
                    ++gpuBridgeCopies;
                    if(gpuRemoteDiagnostics&&!job.diagnosticGpuTensor.empty()) {
                        try {
                            double readbackMs=-1.0;
                            const auto remoteValues=ovDetector->copyRemoteInput(
                                id,gpuPreprocessor->buffer(id),&readbackMs);
                            job.stats.gpuInput.remoteTensor=compareGpuRemoteTensorInput(
                                remoteValues,job.diagnosticGpuTensor,readbackMs);
                            if(job.stats.gpuInput.remoteTensor.valid&&job.stats.gpuInput.remoteTensor.matches) {
                                gpuDiagRemoteInputSamples.fetch_add(1,std::memory_order_relaxed);
                            } else {
                                gpuDiagRemoteInputMismatchSamples.fetch_add(1,std::memory_order_relaxed);
                                const auto& check=job.stats.gpuInput.remoteTensor;
                                std::cerr<<"[GPU-DIAG] RemoteTensor input mismatch: "<<check.error
                                         <<" | max_abs_diff="<<check.maxAbsDiff
                                         <<" | mean_abs_diff="<<check.meanAbsDiff
                                         <<" | remote_hash="<<std::hex<<check.remoteHash
                                         <<" | source_hash="<<check.sourceHash<<std::dec<<std::endl;
                                throw std::runtime_error("RemoteTensor input validation failed; refusing to infer from unverified GPU input: "+check.error);
                            }
                        } catch(const std::exception& e) {
                            if(job.stats.gpuInput.remoteTensor.error.empty())
                                gpuDiagRemoteInputMismatchSamples.fetch_add(1,std::memory_order_relaxed);
                            job.stats.gpuInput.remoteTensor.error=e.what();
                            std::cerr<<"[GPU-DIAG] OpenVINO RemoteTensor validation failed; stopping diagnostic inference: "<<e.what()<<std::endl;
                            throw;
                        }
                    }
                }
                else if(job.pixels&&!job.pixels->empty())ovDetector->prepareCpu(*job.pixels,job.width,job.height,job.stats,id);
                else throw std::runtime_error("Empty asynchronous frame");
                const auto submitStart=Clock::now();
                if(job.gpu&&!remoteCallback){
                    // Use the same RemoteTensor but do not depend on driver callback delivery.
                    ++gpuInferStarted;
                    ovDetector->runBoundRemote(id);
                    ++gpuInferReturned;
                    const auto finished=Clock::now();
                    {std::lock_guard<std::mutex> lock(inferenceMtx);auto& j=asyncJobs[id];j.submitCall=-1;j.completed=finished;j.complete=true;j.submitted=true;}
                    wakeAsyncCompletion();
                    continue;
                }
                if(job.gpu)++gpuInferStarted;
                ovDetector->submit(id,[this,id](std::exception_ptr error){
                    const auto entered=Clock::now();
                    {std::lock_guard<std::mutex> lock(inferenceMtx);auto& j=asyncJobs[id];if(j.gpu)++gpuInferReturned;j.error=error;j.completed=Clock::now();j.callbackLockWait=std::chrono::duration<double,std::milli>(j.completed-entered).count();j.complete=true;}
                    wakeAsyncCompletion();
                });
                const double callMs=std::chrono::duration<double,std::milli>(Clock::now()-submitStart).count();
                {std::lock_guard<std::mutex> lock(inferenceMtx);asyncJobs[id].submitCall=callMs;asyncJobs[id].submitted=true;}
                wakeAsyncCompletion();
            } catch(...) {
                std::string message="Unknown async dispatch failure";
                try{throw;}catch(winrt::hresult_error const& e){message=wideToUtf8(e.message().c_str());}catch(const std::exception& e){message=e.what();}catch(...){}
                // A failed start has no outstanding request by contract; defensively drain before releasing its slot.
                try{ovDetector->wait(id);}catch(...){}
                {std::lock_guard<std::mutex> lock(inferenceMtx);asyncJobs[id]=AsyncJob{};}
                wakeAllInference();std::runtime_error e(message);asyncFailure("dispatch",e);break;
            }
        }
        wakeAllInference();
    }
    void asyncCompletionLoop() {
        if(asyncAboveNormal&&!SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_ABOVE_NORMAL))std::cerr<<"[SCHED] Completion priority request failed"<<std::endl;
        asyncCompletionPriority.store(GetThreadPriority(GetCurrentThread()));
        for(;;){
            int id=-1;
            {
                std::unique_lock<std::mutex> lock(inferenceMtx);
                completionWaitCv().wait(lock,[&]{return completedAsyncSlot()>=0||(stopping.load()&&std::none_of(asyncJobs.begin(),asyncJobs.end(),[](const auto& j){return j.busy;}));});
                id=completedAsyncSlot();if(id<0)break;
            }
            try {
                const auto completionAwake=Clock::now();
                // The callback already signaled completion; wait here only drains the callback itself.
                auto& job=asyncJobs[id];
                if(!job.gpu||remoteCallback)ovDetector->wait(id);
                if(job.error)std::rethrow_exception(job.error);
                const double callbackWake=std::chrono::duration<double,std::milli>(completionAwake-job.completed).count();
                std::vector<float> remoteOutput;
                if(job.gpu&&!job.diagnosticBgra.empty()){
                    try{remoteOutput=ovDetector->copyOutput(id);}
                    catch(const std::exception& e){job.stats.gpuOutput.error=e.what();}
                }
                auto results=ovDetector->decode(id,job.stats,job.completed);
                if(!job.gpu||remoteCallback)++callbackCompleted;
                if(job.gpu){
                    ovDetector->completeRemoteFrame(id);++gpuCompleted;
                    if(!job.diagnosticBgra.empty()&&!remoteOutput.empty()){
                        try{
                            YoloRunStats hostStats;
                            (void)ovDetector->infer(job.diagnosticBgra,job.width,job.height,hostStats,id);
                            const auto hostOutput=ovDetector->copyOutput(id);
                            job.stats.gpuOutput=compareGpuRemoteAndHostOutputs(remoteOutput,hostOutput);
                            job.stats.gpuOutput.remoteTopScore=job.stats.topScore;
                            job.stats.gpuOutput.hostTopScore=hostStats.topScore;
                            job.stats.gpuOutput.remoteDetections=job.stats.detectionCount;
                            job.stats.gpuOutput.hostDetections=hostStats.detectionCount;
                            job.stats.gpuOutput.hostInferenceMs=hostStats.inferenceMs;
                            if(job.stats.gpuOutput.valid&&job.stats.gpuOutput.matches)
                                gpuDiagOutputSamples.fetch_add(1,std::memory_order_relaxed);
                            else if(job.stats.gpuOutput.valid)
                                gpuDiagOutputMismatchSamples.fetch_add(1,std::memory_order_relaxed);
                        }catch(const std::exception& e){
                            job.stats.gpuOutput.error=e.what();
                            std::cerr<<"[GPU-DIAG] Host comparison failed: "<<e.what()<<std::endl;
                        }
                    }
                }
                publishResult(std::move(results),job.stats,job.pixels,job.width,job.height,job.captured,Clock::now(),job.dispatchWait,job.gpuMutexWait,job.gpuSyncWait,callbackWake,job.callbackLockWait,job.submitCall,
                    job.gpu?job.gpu->captureLockMs:-1,job.gpu?job.gpu->captureFlushMs:-1,job.gpuSubmit,job.gpuShader);
            }catch(const std::exception& e){asyncFailure("completion",e);}catch(...){std::runtime_error e("Unknown callback exception");asyncFailure("completion",e);}
            {std::lock_guard<std::mutex> lock(inferenceMtx);asyncJobs[id]=AsyncJob{};}
            wakeAsyncDispatch();
        }
    }

    bool needsGpuCpuSidecar() const noexcept {
        return previewEnabled||crosshairEnabled.load(std::memory_order_acquire);
    }
    bool shouldCopyGpuCpuSidecar() noexcept {
        if(crosshairEnabled.load(std::memory_order_acquire))return true;
        if(!previewEnabled)return false;
        const int64_t nowNs=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
        int64_t last=lastGpuPreviewCopyNs.load(std::memory_order_relaxed);
        return (last==0||nowNs-last>=previewIntervalNs)&&lastGpuPreviewCopyNs.compare_exchange_strong(last,nowNs,std::memory_order_relaxed);
    }
    void submitDesktopTexture(ID3D11Texture2D* src, Clock::time_point capturedAt, Clock::time_point callbackWorkStart) {
        D3D11_TEXTURE2D_DESC d{};
        src->GetDesc(&d);
        if(!d.Width||!d.Height||d.SampleDesc.Count!=1)return;

        const auto region=captureRegion(static_cast<int>(d.Width),static_cast<int>(d.Height),size.load(),offx,offy);
        const UINT w=static_cast<UINT>(region.width),h=static_cast<UINT>(region.height);
        const int x=region.x,y=region.y;
        // GPU inference stays on device. Preview and CPU reticle tracking can
        // independently request a staging copy; they never feed inference.
        if(gpuPathEnabled.load(std::memory_order_acquire)) {
            if(d.Format!=DXGI_FORMAT_B8G8R8A8_UNORM)throw std::runtime_error("Remote capture requires BGRA8 UNORM");
            const auto start=Clock::now();
            enqueueGpuFrame(src,w,h,x,y,capturedAt);
            const auto end=Clock::now();
            {
                std::lock_guard<std::mutex> lock(mtx);
                fw=static_cast<int>(d.Width);fh=static_cast<int>(d.Height);
                const double submitMs=std::chrono::duration<double,std::milli>(end-start).count();
                ms=ms==0?submitMs:0.15*submitMs+0.85*ms;
                const double work=std::chrono::duration<double,std::milli>(end-callbackWorkStart).count();
                callbackWorkMs=callbackWorkMs==0?work:0.15*work+0.85*callbackWorkMs;
            }
            if(!shouldCopyGpuCpuSidecar())return;
            // CPU consumers only. The GPU inference dispatch above is independent.
        }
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
                    slots[chosen].texture.get(),0,0,0,0,src,0,&box);
                ctx->End(slots[chosen].query.get());
                slots[chosen].pending=true;
                slots[chosen].capturedAt=capturedAt;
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
        if(readbackWakeMode||gpuPathEnabled.load(std::memory_order_acquire)) {
            {std::lock_guard<std::mutex> lock(readbackWakeMtx);++readbackWakeGeneration;}
            readbackWakeCv.notify_one();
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
    }
    void recordDesktopFrame(Clock::time_point capturedAt, Clock::time_point receivedAt) {
        std::lock_guard<std::mutex> lock(mtx);
        callbackSamples.push_back(receivedAt);
        newFrameSamples.push_back(capturedAt);
        while(!callbackSamples.empty()&&receivedAt-callbackSamples.front()>std::chrono::seconds(2))callbackSamples.pop_front();
        while(!newFrameSamples.empty()&&receivedAt-newFrameSamples.front()>std::chrono::seconds(2))newFrameSamples.pop_front();
        if(captureBackend=="DXGI") {
            wgcCallbackLagSamples.push_back({receivedAt,std::max(0.0,std::chrono::duration<double,std::milli>(receivedAt-capturedAt).count())});
            while(!wgcCallbackLagSamples.empty()&&receivedAt-wgcCallbackLagSamples.front().first>std::chrono::seconds(2))wgcCallbackLagSamples.pop_front();
        }
        if(last.time_since_epoch().count()) {
            const double dt=std::chrono::duration<double>(receivedAt-last).count();
            if(dt>0)fps=fps==0?1.0/dt:0.15/dt+0.85*fps;
        }
        last=receivedAt;
    }
    void setupDuplication(HMONITOR monitor) {
        duplication=nullptr;
        usingDxgiOutput1.store(false,std::memory_order_relaxed);
        winrt::com_ptr<IDXGIAdapter> adapter;
        check_hresult(dev.as<IDXGIDevice>()->GetAdapter(adapter.put()));
        for(UINT i=0;;++i) {
            winrt::com_ptr<IDXGIOutput> output;
            const HRESULT hr=adapter->EnumOutputs(i,output.put());
            if(hr==DXGI_ERROR_NOT_FOUND)break;
            check_hresult(hr);
            DXGI_OUTPUT_DESC desc{};
            check_hresult(output->GetDesc(&desc));
            if(desc.Monitor!=monitor)continue;
            if(desc.Rotation!=DXGI_MODE_ROTATION_IDENTITY&&desc.Rotation!=DXGI_MODE_ROTATION_UNSPECIFIED)
                throw std::runtime_error("DXGI rotated display is not supported; select WGC or GDI.");
            // Keep the existing BGRA8 format contract in both modes.
            if(preferDxgiOutput1) {
                auto output5=output.try_as<IDXGIOutput5>();
                if(output5){
                    const DXGI_FORMAT formats[]={DXGI_FORMAT_B8G8R8A8_UNORM};
                    const HRESULT modern=output5->DuplicateOutput1(dev.get(),0,1,formats,duplication.put());
                    if(SUCCEEDED(modern)){usingDxgiOutput1.store(true,std::memory_order_relaxed);return;}
                    duplication=nullptr;
                    std::cout<<"[DXGI] DuplicateOutput1 unavailable, trying legacy BGRA8 path; HRESULT="<<std::hex<<modern<<std::dec<<std::endl;
                }
            }
            auto output1=output.as<IDXGIOutput1>();
            check_hresult(output1->DuplicateOutput(dev.get(),duplication.put()));
            return;
        }
        throw std::runtime_error("DXGI output not found on capture adapter.");
    }
    void dxgiCaptureLoop(HMONITOR monitor) {
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            struct ApartmentGuard { ~ApartmentGuard(){winrt::uninit_apartment();} } apartment;
            while(!stopping.load()) {
                DXGI_OUTDUPL_FRAME_INFO info{};
                winrt::com_ptr<IDXGIResource> resource;
                const HRESULT hr=duplication->AcquireNextFrame(50,&info,resource.put());
                if(hr==DXGI_ERROR_WAIT_TIMEOUT)continue;
                if(hr==DXGI_ERROR_ACCESS_LOST) {
                    // Desktop switches/mode changes invalidate the duplication object.
                    duplication=nullptr;
                    bool recovered=false;
                    for(int attempt=0;attempt<20&&!stopping.load();++attempt) {
                        try {setupDuplication(monitor);recovered=true;break;}
                        catch(...) {std::this_thread::sleep_for(std::chrono::milliseconds(100));}
                    }
                    if(stopping.load())break;
                    if(!recovered)throw std::runtime_error("DXGI duplication lost; restart after display/session change.");
                    continue;
                }
                check_hresult(hr);
                struct FrameGuard { IDXGIOutputDuplication* d; ~FrameGuard(){d->ReleaseFrame();} } guard{duplication.get()};
                // Ignore pointer-only updates: no new desktop image was presented.
                if(!info.LastPresentTime.QuadPart||!resource)continue;
                LARGE_INTEGER frequency{};
                QueryPerformanceFrequency(&frequency);
                const auto receivedAt=Clock::now();
                const auto ticks=frequency.QuadPart>0?static_cast<int64_t>(static_cast<long double>(info.LastPresentTime.QuadPart)*10000000.0L/frequency.QuadPart):0;
                const auto capturedAt=qpc100nsToSteady(ticks);
                recordDesktopFrame(capturedAt,receivedAt);
                if(!diagnosticOnly.load()) {
                    auto texture=resource.as<ID3D11Texture2D>();
                    submitDesktopTexture(texture.get(),capturedAt,receivedAt);
                }
            }
        } catch(winrt::hresult_error const& e) {
            std::wcerr<<L"[DXGI] "<<e.message().c_str()<<L"\n";
            fatalWorkerFailure.store(true);requestWorkerStop();
        } catch(std::exception const& e) {
            std::cerr<<"[DXGI] "<<e.what()<<std::endl;
            fatalWorkerFailure.store(true);requestWorkerStop();
        }
    }
    void gdiCaptureLoop(HMONITOR monitor) {
        // One persistent screen DC and reusable top-down BGRA DIB. Only ROI is copied.
        struct GdiResources {
            HDC screen=nullptr,mem=nullptr;
            HBITMAP bitmap=nullptr;
            HGDIOBJ old=nullptr;
            void* bits=nullptr;
            int w=0,h=0;
            HANDLE timer=nullptr;
            void resetBitmap(){if(bitmap){SelectObject(mem,old);DeleteObject(bitmap);bitmap=nullptr;old=nullptr;bits=nullptr;}}
            ~GdiResources(){resetBitmap();if(mem)DeleteDC(mem);if(screen)ReleaseDC(nullptr,screen);if(timer)CloseHandle(timer);}
        } g;
        try {
            g.screen=GetDC(nullptr);
            if(!g.screen)throw std::runtime_error("GetDC failed");
            g.mem=CreateCompatibleDC(g.screen);
            if(!g.mem)throw std::runtime_error("CreateCompatibleDC failed");
            g.timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
            if(!g.timer)g.timer=CreateWaitableTimerW(nullptr,FALSE,nullptr);
            const auto period=std::chrono::milliseconds(wgcMinUpdateMs);
            while(!stopping.load()) {
                const auto began=Clock::now();
                MONITORINFO mi{};mi.cbSize=sizeof(mi);
                if(!GetMonitorInfoW(monitor,&mi))throw std::runtime_error("GDI monitor removed; restart capture.");
                const int sw=mi.rcMonitor.right-mi.rcMonitor.left,sh=mi.rcMonitor.bottom-mi.rcMonitor.top;
                const auto roi=captureRegion(sw,sh,size.load(),offx,offy);
                if(roi.width<=0||roi.height<=0)throw std::runtime_error("GDI source has zero size");
                if(!g.bitmap||g.w!=roi.width||g.h!=roi.height) {
                    g.resetBitmap();
                    BITMAPINFO bi{};bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
                    bi.bmiHeader.biWidth=roi.width;bi.bmiHeader.biHeight=-roi.height;
                    bi.bmiHeader.biPlanes=1;bi.bmiHeader.biBitCount=32;bi.bmiHeader.biCompression=BI_RGB;
                    g.bitmap=CreateDIBSection(g.screen,&bi,DIB_RGB_COLORS,&g.bits,nullptr,0);
                    if(!g.bitmap||!g.bits){if(g.bitmap)DeleteObject(g.bitmap);g.bitmap=nullptr;throw std::runtime_error("CreateDIBSection failed");}
                    g.old=SelectObject(g.mem,g.bitmap);
                    if(!g.old||g.old==HGDI_ERROR){DeleteObject(g.bitmap);g.bitmap=nullptr;throw std::runtime_error("SelectObject failed");}
                    g.w=roi.width;g.h=roi.height;
                }
                if(!BitBlt(g.mem,0,0,g.w,g.h,g.screen,mi.rcMonitor.left+roi.x,mi.rcMonitor.top+roi.y,SRCCOPY|CAPTUREBLT))
                    throw std::runtime_error("GDI BitBlt failed; desktop may be unavailable.");
                if(!GdiFlush())throw std::runtime_error("GdiFlush failed");
                const auto received=Clock::now();
                recordDesktopFrame(began,received);
                if(!diagnosticOnly.load()) {
                    const auto bytes=static_cast<size_t>(g.w)*g.h*4;
                    const auto* data=static_cast<const uint8_t*>(g.bits);
                    std::vector<uint8_t> out(data,data+bytes);
                    // BI_RGB leaves the alpha byte undefined. Normalize it for consumers.
                    for(size_t i=3;i<bytes;i+=4)out[i]=255;
                    const double elapsed=std::chrono::duration<double,std::milli>(Clock::now()-began).count();
                    {std::lock_guard<std::mutex> lock(mtx);fw=sw;fh=sh;ms=ms==0?elapsed:0.15*elapsed+0.85*ms;callbackWorkMs=ms;}
                    publishCpuFrame(std::move(out),static_cast<UINT>(g.w),static_cast<UINT>(g.h),began);
                }
                const auto left=std::chrono::duration_cast<std::chrono::nanoseconds>(began+period-Clock::now());
                if(left.count()>0) {
                    LARGE_INTEGER due{};due.QuadPart=-std::max<int64_t>(1,left.count()/100);
                    if(g.timer&&SetWaitableTimer(g.timer,&due,0,nullptr,nullptr,FALSE))WaitForSingleObject(g.timer,50);
                    else std::this_thread::sleep_for(left);
                }
            }
        } catch(std::exception const& e) {
            std::cerr<<"[GDI] "<<e.what()<<std::endl;
            fatalWorkerFailure.store(true);requestWorkerStop();
        }
    }
    void frame(Direct3D11CaptureFramePool const& sender,
        winrt::Windows::Foundation::IInspectable const&) {
        if(stopping.load())return;
        // PERF(WGC #2): this callback runs on a WGC-owned thread that starts at
        // normal priority. Register it with MMCSS "Games" once per thread so the
        // whole capture path (frame fetch + ROI submit) is scheduled ahead of
        // background work instead of competing with it.
        static thread_local bool mmcssReady=false;
        if(!mmcssReady) {
            mmcssReady=true;
            DWORD mmcssTask=0;
            HANDLE mmcss=AvSetMmThreadCharacteristicsW(L"Games",&mmcssTask);
            if(mmcss)AvSetMmThreadPriority(mmcss,AVRT_PRIORITY_HIGH);
        }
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
            // WGC frame pool must be recreated when the source size changes
            // (resolution / display-mode change). Drop the stale-sized frame.
            try {
                const auto cs=f.ContentSize();
                if(static_cast<int>(cs.Width)!=wgcSourceW||
                   static_cast<int>(cs.Height)!=wgcSourceH) {
                    wgcSourceW=static_cast<int>(cs.Width);
                    wgcSourceH=static_cast<int>(cs.Height);
                    try {
                        pool.Recreate(rtdev,DirectXPixelFormat::B8G8R8A8UIntNormalized,
                            wgcBufferCount,cs);
                        std::wcout<<L"[WGC] Frame pool recreated for "
                            <<cs.Width<<L"x"<<cs.Height<<L"\n";
                    } catch(winrt::hresult_error const& e) {
                        std::wcerr<<L"WGC pool recreate failed: "<<e.message().c_str()<<L"\n";
                    }
                    return;
                }
            } catch(winrt::hresult_error const&) {}
            const int64_t compositorTicks=f.SystemRelativeTime().count();
            const auto capturedAt=qpc100nsToSteady(compositorTicks);
            const double callbackLagMs=std::max(0.0,
                std::chrono::duration<double,std::milli>(callbackNow-capturedAt).count());
            {
                std::lock_guard<std::mutex> lock(mtx);
                newFrameSamples.push_back(capturedAt);
                while(!newFrameSamples.empty() &&
                    callbackNow-newFrameSamples.front()>std::chrono::seconds(2))
                    newFrameSamples.pop_front();
                wgcCallbackLagSamples.push_back({callbackNow,callbackLagMs});
                while(!wgcCallbackLagSamples.empty() &&
                    callbackNow-wgcCallbackLagSamples.front().first>std::chrono::seconds(2))
                    wgcCallbackLagSamples.pop_front();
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
            bool roiDirty=true;
            if(wgcDirtyRegions) {
                try {
                    const auto regions=f.DirtyRegions();
                    const auto region=captureRegion(wgcSourceW,wgcSourceH,
                        size.load(std::memory_order_relaxed),offx,offy);
                    bool any=false;
                    for(const auto& r:regions) {
                        if(r.X<region.x+region.width&&r.X+r.Width>region.x&&
                           r.Y<region.y+region.height&&r.Y+r.Height>region.y) {
                            any=true;break;
                        }
                    }
                    roiDirty=any;
                } catch(winrt::hresult_error const&) { roiDirty=true; }
            }
            if(roiDirty) submitDesktopTexture(src.get(),capturedAt,callbackWorkStart);
        } catch(winrt::hresult_error const& e) {
            std::wcerr<<L"WGC frame error: "<<e.message().c_str()<<L"\n";
            if(gpuPathEnabled.load()){fatalWorkerFailure.store(true);requestWorkerStop();}
        } catch(...) {
            std::wcerr<<L"WGC frame error\n";
            if(gpuPathEnabled.load()){fatalWorkerFailure.store(true);requestWorkerStop();}
        }
    }

public:
    void startPuzzle(PuzzleTrajectory data,const std::filesystem::path& snapshotPath,const std::wstring& process) {
        if(!controlSender||!controlSender->isDirectMakcu()||process.empty()||snapshotPath.empty())
            throw std::runtime_error("Trajectory requires MAKCU, snapshot path and a specified foreground process");
        if(puzzleThread.joinable())throw std::runtime_error("Trajectory worker already started");
        puzzleSnapshotRevision.store(data.revision,std::memory_order_relaxed);
        puzzleThread=std::thread([this,data=std::move(data),snapshotPath,process]() mutable {
            try { puzzleLoop(std::move(data),snapshotPath,lowerWide(process)); }
            catch(...) {controlSender->setPuzzleArmed(false);puzzleRunning.store(false);std::cerr<<"[PUZZLE] Worker failed; trajectory disabled"<<std::endl;}
        });
    }
    void setBenchmarkFps(int fps){benchmarkFps=fps;}
    void setReadbackWakeMode(bool enabled){readbackWakeMode=enabled;}
    void setGpuCaptureOptions(const std::string& sync,bool modernDxgi){gpuSyncPreference=sync;preferDxgiOutput1=modernDxgi;}
    void setAsyncScheduling(bool split,bool aboveNormal){splitAsyncWake=split;asyncAboveNormal=aboveNormal;}
    void setGpuDiagnostics(bool reuse,bool timestamp,bool profile){reuseGpuState=reuse;gpuTimestampProfile=timestamp;ovOpProfile=profile;}
    void setRemoteExecution(bool callback){remoteCallback=callback;}
    void setPersistentGpuBinding(bool enabled){persistentGpuBinding=enabled;}
    void setDirectGpuRemote(bool enabled){gpuDirectRemote=enabled;}
    void setGpuRemoteDiagnostics(bool enabled,int every){gpuRemoteDiagnostics=enabled;gpuDiagEvery=std::clamp(every,1,100000);}
    void activateRuntimeConfigWatcher(const std::filesystem::path& path) {
        startRuntimeConfigWatcher(path);
    }
    Engine(int s,int ox,int oy,bool showPreview,int previewHz,int frameBuffers,
           bool useEventDispatch,int minIntervalMs)
        :previewEnabled(showPreview),
         previewIntervalNs(1000000000LL/std::clamp(previewHz,1,240)),
         size(std::clamp(s,64,1440)),offx(ox),offy(oy),
         wgcMinUpdateMs(std::clamp(minIntervalMs,1,16)),
         wgcBufferCount(std::clamp(frameBuffers,1,3)),eventDispatch(useEventDispatch){}
    ~Engine(){stop();}
    void start(HWND h,Monitor const& monitor,HWND targetWindow,bool captureWindow,const std::wstring& captureMode,
        const std::wstring& targetTitle,const std::wstring& targetProcess,
        const std::filesystem::path& modelPath,bool forceCpu,
        bool highPriorityDmlQueue,bool preferOpenVino,int ovWorkers,
        int expectedModelSize,const std::string& ovQueuePriority,const std::string& ovQueueThrottle,bool ovAsync,bool ovRemote,bool ovInt8,const std::string& ovInputPrecision,bool ovNativeInput) {
        captureBackend=captureMode==L"dxgi"?"DXGI":captureMode==L"gdi"?"GDI":"WGC";
        if(captureBackend=="WGC"&&!GraphicsCaptureSession::IsSupported()) {
            if(captureWindow)
                throw std::runtime_error("Windows Graphics Capture unavailable for window capture");
            std::cerr<<"[CAPTURE] WGC unavailable on this system; trying DXGI Desktop Duplication."<<std::endl;
            captureBackend="DXGI";
        }
        wnd=h;
        setupDevice(monitor.h);
        if(ovRemote){
            auto protection=ctx.try_as<ID3D11Multithread>();
            if(protection){protection->SetMultithreadProtected(TRUE);std::cout<<"[GPU-INPUT] D3D11 multithread protection="<<(protection->GetMultithreadProtected()?1:0)<<std::endl;}
            else std::cout<<"[GPU-INPUT] D3D11 multithread protection unavailable"<<std::endl;
        }
        if(preferOpenVino&&!forceCpu) {
            try {
                std::cout<<"[BACKEND] Trying OpenVINO native GPU first..."<<std::endl;
                auto native=std::make_unique<OpenVinoDetector>();
                // The legacy host input path is the default; GPU input is explicit.
                callbackPipeline=ovAsync;
                bool remoteContextReady=ovRemote;
                try {
                    native->initialize(modelPath,ovWorkers,ovQueuePriority,ovQueueThrottle,callbackPipeline,
                        remoteContextReady?dev.get():nullptr,ovInt8,ovInputPrecision,ovNativeInput,reuseGpuState,ovOpProfile);
                } catch(const std::exception& remoteContextError) {
                    if(!ovRemote)throw;
                    remoteContextReady=false;
                    std::cerr<<"[GPU-INPUT] D3D11 shared context initialization failed; retrying OpenVINO GPU HOST input. Reason: "
                             <<remoteContextError.what()<<std::endl;
                    native=std::make_unique<OpenVinoDetector>();
                    native->initialize(modelPath,ovWorkers,ovQueuePriority,ovQueueThrottle,callbackPipeline,
                        nullptr,ovInt8,ovInputPrecision,ovNativeInput,reuseGpuState,ovOpProfile);
                }
                providerName=native->provider();
                preprocessPathName=native->preprocessPath();
                modelInputSize.store(native->inputSize(),std::memory_order_relaxed);
                ovDetector=std::move(native);
                inferenceWorkerCount=std::clamp(ovWorkers,1,2);
                if(ovRemote&&remoteContextReady) {
                    try {
                        // Compatibility mode defaults to the original Query synchronization; explicit Fence remains available.
                        const std::string sync=(!remoteCallback&&gpuSyncPreference=="auto")?"query":gpuSyncPreference;
                        gpuPreprocessor=std::make_unique<GpuPreprocessor>(dev.get(),ctx.get(),ovDetector->inputSize(),inferenceWorkerCount,sync,reuseGpuState,gpuTimestampProfile);
                        gpuFramePool.reserve(4);
                        ovDetector->setPersistentBridgeBinding(persistentGpuBinding);
                        for(int id=0;id<inferenceWorkerCount;++id) {
                            std::vector<float> expectedInput;
                            gpuPreprocessor->selfTest(gpuMtx,id,&expectedInput);
                            std::vector<float> firstOutput,secondOutput;
                            const auto firstHash=ovDetector->bindRemote(id,gpuPreprocessor->buffer(id),expectedInput,persistentGpuBinding?&firstOutput:nullptr);
                            const auto alternate=gpuPreprocessor->writeAlternateTestPattern(gpuMtx,id);
                            const auto secondHash=ovDetector->validateRemoteInput(id,alternate,persistentGpuBinding?&secondOutput:nullptr);
                            if(firstHash==secondHash)throw std::runtime_error("GPU bridge startup output unchanged across independent patterns");
                            std::cout<<"[GPU-INPUT] Two-pattern freshness test passed for slot "<<id<<std::endl;
                            if(gpuDirectRemote) {
                                // Fail-closed: the direct binding must reproduce the host
                                // reference output. The acquire/release ownership differs
                                // between GPU plugin builds, so try EXPLICIT then PLUGIN,
                                // and fall back to the bridge copy path if both fail.
                                ovDetector->enableDirectRemote();
                                bool directReady=false;
                                for(int acquireMode=0;acquireMode<2&&!directReady;++acquireMode) {
                                    ovDetector->setDirectAcquireMode(acquireMode==0);
                                    try {
                                        ovDetector->validateDirectRemote(id,alternate);
                                        directReady=true;
                                    } catch(const std::exception& directError) {
                                        std::cerr<<"[GPU-INPUT] Direct RemoteTensor acquire="
                                                 <<(acquireMode==0?"EXPLICIT":"PLUGIN")
                                                 <<" failed: "<<directError.what()<<std::endl;
                                    }
                                }
                                if(!directReady) {
                                    gpuDirectRemote=false;
                                    ovDetector->disableDirectRemote();
                                    std::cerr<<"[GPU-INPUT] Direct RemoteTensor rejected; "
                                             <<"continuing with the bridge copy path."<<std::endl;
                                } else {
                                    std::cout<<"[GPU-INPUT] Direct RemoteTensor acquire="
                                             <<ovDetector->directAcquireMode()<<std::endl;
                                }
                            }
                            if(persistentGpuBinding){
                                const auto distinct=compareGpuRemoteAndHostOutputs(firstOutput,secondOutput);
                                if(!distinct.valid||distinct.matches)throw std::runtime_error("Persistent binding test requires distinguishable reference outputs");
                                for(int pass=0;pass<8;++pass){
                                    const bool second=(pass%2)!=0;
                                    (void)gpuPreprocessor->writeAlternateTestPattern(gpuMtx,id,second);
                                    ovDetector->validatePersistentFrame(id,second?secondOutput:firstOutput,remoteCallback);
                                }
                                std::cout<<"[GPU-INPUT] Persistent binding consecutive A/B test passed for slot "<<id<<std::endl;
                            }
                        }
                        preprocessPathName=gpuDirectRemote?"D3D11_DIRECT_REMOTETENSOR_FP32":"D3D11_OPENCL_GPU_BRIDGE_FP32";
                        std::cout<<"[GPU-INPUT] Bridge binding="<<ovDetector->bridgeBindingMode()<<std::endl;
                        std::cout<<"[GPU-INPUT] Bridge sync="<<ovDetector->bridgeSyncMode()<<" | separate in-order OpenCL queue per request"<<std::endl;
                        std::cout<<"[GPU-INPUT] Sync="<<gpuPreprocessor->syncMode()<<" | RemoteExecution="<<(remoteCallback?"CALLBACK":"SYNC")<<" | persistent per-texture SRV"<<std::endl;
                        gpuPathEnabled.store(true,std::memory_order_release);
                        std::cout<<"[GPU-INPUT] Ready: D3D11 RemoteTensor input passed buffer identity, data readback and same-input inference validation"<<std::endl;
                    } catch(const std::exception& remoteError) {
                        // Never leave a partially bound request or silently feed an
                        // unverified RemoteTensor. Keep OpenVINO GPU inference alive
                        // through its known-good host tensor input path instead.
                        for(int id=0;id<inferenceWorkerCount;++id) {
                            try{ovDetector->releaseRemoteBinding(id);}catch(...){}
                        }
                        gpuPreprocessor.reset();
                        gpuFramePool.clear();
                        gpuPathEnabled.store(false,std::memory_order_release);
                        preprocessPathName="OPENVINO_GPU_HOST_INPUT_REMOTE_REJECTED";
                        std::cerr<<"[GPU-INPUT] RemoteTensor path rejected; falling back to OpenVINO GPU host input. Reason: "
                                 <<remoteError.what()<<std::endl;
                    }
                } else if(ovRemote) {
                    preprocessPathName="OPENVINO_GPU_HOST_INPUT_REMOTE_CONTEXT_UNAVAILABLE";
                }
            } catch(const std::exception& e) {
                std::cerr<<"[BACKEND] OpenVINO GPU initialization failed: "<<e.what()<<std::endl;
                ovDetector.reset();
                throw std::runtime_error(std::string("OpenVINO GPU initialization failed. DirectML fallback is disabled to prevent an unnoticed backend switch. Select --backend directml explicitly if you want the fallback. Details: ")+e.what());
            }
        }
        if(!ovDetector) {
            if(ovInt8||modelPath.extension()==L".xml")throw std::runtime_error("OpenVINO INT8/IR requires OpenVINO backend");
            callbackPipeline=false;
            inferenceWorkerCount=1; // ORT DirectML Session::Run is serialized
            detector=std::make_unique<YoloDetector>();
            detector->initialize(modelPath,adapterIndex,forceCpu,highPriorityDmlQueue);
            providerName=detector->provider();
            preprocessPathName=detector->preprocessPath();
            modelInputSize.store(detector->inputSize(),std::memory_order_relaxed);
        }
        const int actualModelSize=modelInputSize.load(std::memory_order_relaxed);
        if(actualModelSize!=256&&actualModelSize!=320&&actualModelSize!=416&&actualModelSize!=512&&actualModelSize!=640)
            throw std::runtime_error("Supported fixed model sizes: 256, 320, 416, 512, 640.");
        if(expectedModelSize!=0&&actualModelSize!=expectedModelSize)
            throw std::runtime_error("Selected model size does not match the ONNX input shape. Select the matching 256/320/416/512/640 profile.");
        std::cout<<"[YOLO] Model: "<<wideToUtf8(modelPath.wstring())<<std::endl;
        std::cout<<"[YOLO] Provider: "<<providerName<<std::endl;
        std::cout<<"[YOLO] Preprocess: "<<preprocessPathName<<std::endl;
        std::cout<<"[YOLO] Inference worker count: "<<inferenceWorkerCount<<std::endl;
        std::cout<<"[YOLO] Input: "<<(ovDetector?ovDetector->inputPrecisionName():"FP32")<<" NCHW 1x3x"<<modelInputSize.load()<<"x"<<modelInputSize.load()
                 <<", output 1xNx6. Detection coordinates normalized to 416x416."<<std::endl;
        DEVMODEW dm{}; dm.dmSize=sizeof(dm);
        if(EnumDisplaySettingsW(monitor.name.c_str(),ENUM_CURRENT_SETTINGS,&dm))
            refreshHz=static_cast<int>(dm.dmDisplayFrequency);
        bool wgcReady=false;
        if(captureBackend=="WGC") {
            try {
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
            wgcSourceW=static_cast<int>(sz.Width);
            wgcSourceH=static_cast<int>(sz.Height);
            std::wcout<<L"[WGC] Source size: "<<sz.Width<<L"x"<<sz.Height<<L"\n";
            std::cout<<"[PIPELINE] WGCBufferCount="<<wgcBufferCount
                <<" | DispatchMode="<<(eventDispatch?"EVENT":"POLL-180Hz")
                <<" | WGCMinUpdateIntervalMs="<<(captureBackend=="WGC"?wgcMinUpdateMs:0)
                <<" | GDIPollIntervalMs="<<(captureBackend=="GDI"?wgcMinUpdateMs:0)
                <<" | SharedFrameBuffer=ON"<<std::endl;
            pool=Direct3D11CaptureFramePool::CreateFreeThreaded(
                rtdev,DirectXPixelFormat::B8G8R8A8UIntNormalized,wgcBufferCount,sz);
            session=pool.CreateCaptureSession(item);
            session.IsCursorCaptureEnabled(false);
            // Win11 22H2+: hide the yellow capture border around the source.
            try {
                if(winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                    L"Windows.Graphics.Capture.GraphicsCaptureSession",L"IsBorderRequired")) {
                    session.IsBorderRequired(false);
                    wgcBorderDisabled=true;
                    std::cout<<"[WGC] Capture border disabled (IsBorderRequired=false)."<<std::endl;
                }
            } catch(winrt::hresult_error const& e) {
                std::wcerr<<L"Could not disable WGC border: "<<e.message().c_str()<<L"\n";
            }
            // Win11 24H2+: report dirty regions (whole frame still rendered) so
            // an unchanged ROI can skip the GPU copy and inference entirely.
            try {
                // Opt-in (CSASSIST_WGC_DIRTY=1): skipping ROI-unchanged frames can
                // starve the inference cadence when the API reports sparse regions.
                if(envFlagA("CSASSIST_WGC_DIRTY")&&
                   winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                    L"Windows.Graphics.Capture.GraphicsCaptureSession",L"DirtyRegionMode")) {
                    session.DirtyRegionMode(GraphicsCaptureDirtyRegionMode::ReportOnly);
                    wgcDirtyRegions=true;
                    std::cout<<"[WGC] Dirty region reporting enabled (ReportOnly, opt-in)."<<std::endl;
                }
            } catch(winrt::hresult_error const& e) {
                wgcDirtyRegions=false;
                std::wcerr<<L"Could not enable WGC dirty regions: "<<e.message().c_str()<<L"\n";
            }

            // Windows 11 24H2+ exposes MinUpdateInterval. Without setting it,
            // WGC may deliver frames at roughly 60 Hz even on high-refresh displays.
            // 4 ms permits up to 250 updates/s; actual delivery remains bounded by
            // the display/compositor and the source content's update cadence.
            try {
                if(winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                    L"Windows.Graphics.Capture.GraphicsCaptureSession",L"MinUpdateInterval")) {
                    session.MinUpdateInterval(std::chrono::milliseconds(wgcMinUpdateMs));
                    minIntervalSet=true;
                    std::wcout<<L"WGC MinUpdateInterval set to "<<wgcMinUpdateMs
                        <<L" ms (ceiling only; actual cadence is compositor/content limited).\n";
                } else {
                    std::wcout<<L"WGC MinUpdateInterval is not available on this Windows build.\n";
                }
            } catch(winrt::hresult_error const& e) {
                std::wcerr<<L"Could not set MinUpdateInterval: "<<e.message().c_str()<<L"\n";
            }

            token=pool.FrameArrived({this,&Engine::frame});
            subscribed=true;
            session.StartCapture();
            wgcReady=true;
            } catch(const winrt::hresult_error& e) {
                std::cerr<<"[CAPTURE] WGC initialization failed: "
                    <<winrt::to_string(e.message())<<std::endl;
            } catch(const std::exception& e) {
                std::cerr<<"[CAPTURE] WGC initialization failed: "<<e.what()<<std::endl;
            } catch(...) {
                std::cerr<<"[CAPTURE] WGC initialization failed: unknown error"<<std::endl;
            }
            if(!wgcReady) {
                if(subscribed) { try { pool.FrameArrived(token); } catch(...) {} subscribed=false; }
                try { if(session) session.Close(); } catch(...) {}
                session=nullptr; pool=nullptr; item=nullptr;
                if(captureWindow) {
                    std::cerr<<"[CAPTURE] Window capture cannot fall back to DXGI/GDI; keeping WGC error."<<std::endl;
                    throw std::runtime_error("Windows Graphics Capture initialization failed");
                }
                std::cerr<<"[CAPTURE] Falling back to DXGI Desktop Duplication."<<std::endl;
                captureBackend="DXGI";
            }
        }
        if(captureBackend=="DXGI") {
            captureModeName="MONITOR";
            captureTargetName=wideToUtf8(monitor.name);
            try {
                setupDuplication(monitor.h);
            } catch(const std::exception& e) {
                std::cerr<<"[CAPTURE] DXGI duplication failed: "<<e.what()
                    <<" ; falling back to GDI."<<std::endl;
                duplication=nullptr;
                captureBackend="GDI";
            } catch(...) {
                std::cerr<<"[CAPTURE] DXGI duplication failed; falling back to GDI."<<std::endl;
                duplication=nullptr;
                captureBackend="GDI";
            }
        }
        if(captureBackend=="GDI") {
            captureModeName="MONITOR";
            captureTargetName=wideToUtf8(monitor.name);
        }
        if(captureBackend!="WGC") {
            std::cout<<"[CAPTURE] Backend="<<captureBackend<<" | Target="<<captureTargetName
                <<" | PollIntervalMs="<<(captureBackend=="GDI"?wgcMinUpdateMs:0)<<std::endl;
        }
        if(captureBackend!="GDI")readbackThread=std::thread([this]{readbackLoop();});
        if(captureBackend=="DXGI")desktopCaptureThread=std::thread([this,m=monitor.h]{dxgiCaptureLoop(m);});
        if(captureBackend=="GDI")desktopCaptureThread=std::thread([this,m=monitor.h]{gdiCaptureLoop(m);});
        crosshairThread=std::thread([this]{crosshairLoop();});
        if(callbackPipeline){
            completionThread=std::thread([this]{asyncCompletionLoop();});
            inferenceThreads.emplace_back([this]{asyncDispatchLoop();});
        }else for(int id=0;id<inferenceWorkerCount;++id)
            inferenceThreads.emplace_back([this,id]{inferenceLoop(id);});
        if(!eventDispatch)
            schedulerThread=std::thread([this]{schedulerLoop();});
    }
    void stop() {
        requestWorkerStop();
        // Wake a trajectory producer blocked by queue backpressure before joining it.
        if(controlSender&&controlSender->isDirectMakcu())controlSender->setPuzzleArmed(false);
        if(puzzleThread.joinable())puzzleThread.join();
        if(runtimeConfigThread.joinable())runtimeConfigThread.join();
        wakeAllInference();
        if(schedulerThread.joinable())schedulerThread.join();
        for(auto& thread:inferenceThreads)
            if(thread.joinable())thread.join();
        inferenceThreads.clear();
        if(completionThread.joinable())completionThread.join();
        if(desktopCaptureThread.joinable())desktopCaptureThread.join();
        duplication=nullptr;
        if(readbackThread.joinable())readbackThread.join();
        if(crosshairThread.joinable())crosshairThread.join();
        try {
            if(pool&&subscribed)pool.FrameArrived(token);
            if(session)session.Close();
            if(pool)pool.Close();
        }catch(...){}
    }
    bool failed() const noexcept {return fatalWorkerFailure.load(std::memory_order_acquire);}
    void resize(int n){size=std::clamp(n,64,1440);}
    int roi() const{return size.load();}
    void toggleDiagnostic() { diagnosticOnly=!diagnosticOnly.load(); }
    void configureUdp(const std::string& ip,int port,const PidSettings& settings) {
        {
            std::lock_guard<std::mutex> lock(settingsMtx);
            runtimePidSettings=settings;
        }
        controlSender=std::make_unique<UdpPidSender>(ip,port,settings);
            controlSender->configureTrigger(triggerFeatureEnabled.load(),
                triggerZoneRatio.load(),triggerDelayMs.load(),triggerHoldMs.load(),
                triggerCooldownMs.load());
        assistConfigured.store(true,std::memory_order_relaxed);
        std::cout<<"[CONTROL] UDP configured: GLOBAL HOTKEY | destination="<<ip<<":"<<port
                 <<" | max-step="<<(settings.maxMove>0?std::to_string(settings.maxMove):"UNLIMITED")
                 <<" | Kp="<<settings.kpX<<","<<settings.kpY
                 <<" | deadzone="<<settings.deadzone<<" | smooth="<<settings.smooth
                 <<" | classes=7 | prediction="<<(settings.predictionEnabled?"ON":"OFF")<<std::endl;
    }
    void configureMakcu(const std::string& comPort,uint32_t baud,const PidSettings& settings,unsigned pidRateHz=100,bool maskEnabled=false) {
        {
            std::lock_guard<std::mutex> lock(settingsMtx);
            runtimePidSettings=settings;
        }
        controlSender=std::make_unique<UdpPidSender>(comPort,baud,settings,pidRateHz,maskEnabled);
            controlSender->configureTrigger(triggerFeatureEnabled.load(),
                triggerZoneRatio.load(),triggerDelayMs.load(),triggerHoldMs.load(),
                triggerCooldownMs.load());
        assistConfigured.store(true,std::memory_order_relaxed);
        std::cout<<"[OUTPUT] MAKCU direct serial connected"
                 <<" | COM="<<comPort
                 <<" | baud="<<controlSender->makcuBaud()
                 <<" | host-rate-cap-hz="<<controlSender->makcuPidRateHz()
                 <<" | firmware=identity verified"
                 <<" | PID shared with UDP backend"
                 <<" | serial worker=ON"<<std::endl;
    }
    // SAVE/APPLY path: the desktop writes [trigger] into runtime_params.ini, the
    // watcher reloads it and this pushes the values into the running session, so
    // no restart is needed for zone/delay/hold/cooldown/hotkey/radius changes.
    void applyTriggerSettings(const RuntimeSettingsFile& settings) {
        aimRadiusPx.store(settings.aimRadiusPx,std::memory_order_release);
        triggerZoneRatio.store(settings.triggerZonePct/100.0,std::memory_order_release);
        triggerDelayMs.store(settings.triggerDelayMs,std::memory_order_release);
        triggerHoldMs.store(settings.triggerHoldMs,std::memory_order_release);
        triggerCooldownMs.store(settings.triggerCooldownMs,std::memory_order_release);
        triggerHotkeyVk.store(settings.triggerHotkey.virtualKey,std::memory_order_release);
        triggerHotkeyMods.store(settings.triggerHotkey.modifiers,std::memory_order_release);
        const bool wasEnabled=triggerFeatureEnabled.exchange(
            settings.triggerEnabled,std::memory_order_acq_rel);
        if(controlSender)
            controlSender->configureTrigger(settings.triggerEnabled,settings.triggerZonePct/100.0,
                settings.triggerDelayMs,settings.triggerHoldMs,settings.triggerCooldownMs);
        if(wasEnabled!=settings.triggerEnabled) {
            if(!settings.triggerEnabled) {
                triggerArmed.store(false,std::memory_order_release);
                if(controlSender)controlSender->cancelTrigger();
            }
            std::cout<<"[TRIGGER] auto-trigger "<<(settings.triggerEnabled?"enabled":"disabled")
                     <<" (live) | zone="<<settings.triggerZonePct<<"% | delay="
                     <<settings.triggerDelayMs<<"ms hold="<<settings.triggerHoldMs
                     <<"ms cooldown="<<settings.triggerCooldownMs<<"ms"<<std::endl;
        }
    }
    void configureRuntimeDefaults(const RuntimeSettingsFile& settings) {
        {std::lock_guard<std::mutex> lock(settingsMtx);runtimePidSettings=settings.pid;}
        configureClassHotkeys(settings);
        applyTriggerSettings(settings);
        idleInferenceFps.store(settings.idleInferenceFps,std::memory_order_release);
        activeInferenceFps.store(settings.activeInferenceFps,std::memory_order_release);
        runtimeCrosshairSettings=settings.crosshair;
        runtimeDeviceOutputHotkey=settings.deviceOutputHotkey;
        resourceGovernor.configure(settings.resource);
    }
    void configureCrosshair(const std::filesystem::path& configPath,bool enabled) {
        crosshairConfigPath=configPath;
        crosshairTracker=std::make_unique<CrosshairTracker>();
        crosshairTracker->initialize(configPath);
        crosshairTracker->setSettings(runtimeCrosshairSettings);
        crosshairTracker->setEnabled(enabled);
        crosshairEnabled.store(enabled,std::memory_order_release);
        crosshairConfigured.store(crosshairTracker->configured(),std::memory_order_relaxed);
        std::cout<<"[CROSSHAIR] "<<(enabled?"Enabled":"Disabled")
                 <<" | calibration="<<(crosshairTracker->configured()?"loaded":"not configured")
                 <<" | configured hotkey samples the reticle color for 1.5s; red=center, cyan=detected reticle."<<std::endl;
    }
    void noteRawInputDelivery(UINT inputCode) {
        if(inputCode==RIM_INPUT)assistRawInputForegroundMessages.fetch_add(1,std::memory_order_relaxed);
        else if(inputCode==RIM_INPUTSINK)assistRawInputBackgroundMessages.fetch_add(1,std::memory_order_relaxed);
    }
    void noteRawInputReadError() {
        assistRawInputReadErrors.fetch_add(1,std::memory_order_relaxed);
    }
    void noteRawMouseMessage(){
        assistRawMouseMessages.fetch_add(1,std::memory_order_relaxed);
    }
    void noteRawMouseButtonEdge(bool down) {
        if(down)assistRawButtonDownObserved.fetch_add(1,std::memory_order_relaxed);
        else assistRawButtonUpObserved.fetch_add(1,std::memory_order_relaxed);
    }
    void noteRawMouseFlags(USHORT flags,HANDLE device) {
        assistRawLastButtonFlags.store(flags,std::memory_order_relaxed);
        assistRawButtonFlagsOr.fetch_or(static_cast<uint32_t>(flags),std::memory_order_relaxed);
        assistRawLastDevice.store(reinterpret_cast<uintptr_t>(device),std::memory_order_relaxed);
        if(flags&RI_MOUSE_RIGHT_BUTTON_DOWN)assistRawRightDownPackets.fetch_add(1,std::memory_order_relaxed);
        if(flags&RI_MOUSE_RIGHT_BUTTON_UP)assistRawRightUpPackets.fetch_add(1,std::memory_order_relaxed);
    }
    void noteAsyncPollSample(bool down) {
        assistPollSamples.fetch_add(1,std::memory_order_relaxed);
        assistPollState.store(down?1:0,std::memory_order_relaxed);
    }
    void noteAsyncPollEdge(bool down) {
        if(down)assistPollDownEvents.fetch_add(1,std::memory_order_relaxed);
        else assistPollUpEvents.fetch_add(1,std::memory_order_relaxed);
    }
    void noteHookMouseButtonEdge(bool down) {
        if(down)assistHookButtonDownObserved.fetch_add(1,std::memory_order_relaxed);
        else assistHookButtonUpObserved.fetch_add(1,std::memory_order_relaxed);
    }
    int crosshairSampleHotkeyVirtualKey() const { return crosshairSampleHotkeyVk.load(std::memory_order_acquire); }
    int crosshairSampleHotkeyModifierMask() const { return crosshairSampleHotkeyModifiers.load(std::memory_order_acquire); }
    void requestCrosshairSample() {
        std::lock_guard<std::mutex> lock(crosshairMtx);
        if(crosshairTracker)crosshairTracker->requestSample();
    }
    bool assistHotkeyIsHeld() const {
        return assistHotkeyDown.load(std::memory_order_acquire);
    }
    bool hasClassHotkeys() const {
        for(const auto& key:classHotkeyVirtualKeys)
            if(key.load(std::memory_order_acquire)!=0)return true;
        return false;
    }
    int classHotkeyVirtualKey(size_t index) const {
        return index<classHotkeyVirtualKeys.size()?classHotkeyVirtualKeys[index].load(std::memory_order_acquire):0;
    }
    int classHotkeyModifierMask(size_t index) const {
        return index<classHotkeyModifiers.size()?classHotkeyModifiers[index].load(std::memory_order_acquire):0;
    }
    bool toggleClassForHotkey(int vk,int modifiers) {
        if(vk<=0)return false;
        for(size_t i=0;i<classHotkeyVirtualKeys.size();++i) {
            if(classHotkeyVirtualKeys[i].load(std::memory_order_acquire)==vk&&
               classHotkeyModifiers[i].load(std::memory_order_acquire)==modifiers) {
                runtimeClassEnabledMask.fetch_xor(1u<<i,std::memory_order_acq_rel);
                classHotkeyToggleCount.fetch_add(1,std::memory_order_relaxed);
                // The desktop turns these lines into a distinct tone and an overlay
                // label, so a toggle is identifiable while the game is focused.
                const bool classOn=
                    (runtimeClassEnabledMask.load(std::memory_order_acquire)&(1u<<i))!=0;
                std::cout<<"[TOGGLE] class"<<i<<"="<<(classOn?1:0)<<std::endl;
                return true;
            }
        }
        return false;
    }
    uint32_t classEnabledMask() const {
        return runtimeClassEnabledMask.load(std::memory_order_acquire);
    }
    uint64_t classHotkeyToggleCountValue() const {
        return classHotkeyToggleCount.load(std::memory_order_relaxed);
    }
    // Lock-free hotkey state publication. Safe to call from WH_MOUSE_LL /
    // WH_KEYBOARD_LL callbacks: no mutex, logging, waits or serial I/O here.
    void setRmbHeldFast(bool held,RmbInputSource source) {
        const bool previous=assistHotkeyDown.exchange(held,std::memory_order_acq_rel);
        if(previous==held)return;
        assistLastInputSource.store(static_cast<int>(source)+1,std::memory_order_relaxed);
        if(held) {
            if(source==RmbInputSource::RawInput)assistRawDownEvents.fetch_add(1,std::memory_order_relaxed);
            else if(source==RmbInputSource::LowLevelHook)assistHookDownEvents.fetch_add(1,std::memory_order_relaxed);
        } else {
            if(source==RmbInputSource::RawInput)assistRawUpEvents.fetch_add(1,std::memory_order_relaxed);
            else if(source==RmbInputSource::LowLevelHook)assistHookUpEvents.fetch_add(1,std::memory_order_relaxed);
        }
        assistHotkeyResetPending.store(true,std::memory_order_release);
        if(held) {
            assistHotkeyDownAtMs.store(GetTickCount64(),std::memory_order_release);
            assistHotkeyToFirstOutputMs.store(-1.0,std::memory_order_relaxed);
            assistFirstOutputPending.store(true,std::memory_order_release);
        } else {
            assistFirstOutputPending.store(false,std::memory_order_release);
        }
        if(controlSender)controlSender->setOutputArmed(held);
    }
    void title() {
        int w,h,r;
        double m,prep,infer,post,inferAge,inferEndAge,mailboxAge,readbackAge,cbmax,compAvg=0,compP95=0,compMax=0;
        double wgcGapP50=0,wgcGapP95=0,wgcGapMax=0;
        double wgcCallbackLagP50=0,wgcCallbackLagP95=0,wgcCallbackLagMax=0;
        double inputMean,inputMax,outputAbsMax;
        SoftwareLatencyWindow::Snapshot latencyStatus;
        size_t frameCount=0,callbackCount=0,consumerCount=0,freshCount=0,reuseCount=0,inferCount=0,readbackCount=0;
        int compOver12=0,detCount=0;
        uint64_t skipped=readbackSkipped.load();
        float topScore=0;
        std::array<float,6> rawRow0{},bestCandidate{};
        int finiteScoreRows=0,aboveThresholdRows=0,validClassRows=0,validBoxRows=0,bestCandidateIndex=-1;
        uint64_t outputHash=0;
        int outputNonFiniteValues=0,scoreNonZeroRows=0;
        float scoreMin=0.0f,scoreMax=0.0f;
        GpuInputDiagnostics gpuInputDiagnostics;
        GpuOutputDiagnostics gpuOutputDiagnostics;
        const auto now=std::chrono::steady_clock::now();
        static auto integritySampleAt=std::chrono::steady_clock::time_point{};
        static DWORD foregroundPidCache=0,foregroundIntegrityCache=0xFFFFFFFFu,hostIntegrityCache=0xFFFFFFFFu;
        static std::string foregroundExeCache="UNKNOWN";
        if(integritySampleAt.time_since_epoch().count()==0 ||
           now-integritySampleAt>=std::chrono::seconds(1)) {
            const HWND foreground=GetForegroundWindow();
            foregroundPidCache=0;
            if(foreground)GetWindowThreadProcessId(foreground,&foregroundPidCache);
            foregroundExeCache=foreground?wideToUtf8(processNameForWindow(foreground)):"NONE";
            foregroundIntegrityCache=processIntegrityRidByPid(foregroundPidCache);
            hostIntegrityCache=processIntegrityRid(GetCurrentProcess());
            integritySampleAt=now;
        }
        const bool uipiMismatch=foregroundIntegrityCache!=0xFFFFFFFFu &&
            hostIntegrityCache!=0xFFFFFFFFu && foregroundIntegrityCache>hostIntegrityCache;
        const auto cutoff=now-std::chrono::seconds(1);
        {
            std::lock_guard<std::mutex> l(mtx);
            w=fw;h=fh;r=pw;m=ms;prep=preprocessAvgMs;infer=inferenceAvgMs;post=postprocessAvgMs;
            inferAge=inferenceFrameAgeMs;
            inferEndAge=inferenceEndAgeMs;
            latencyStatus=softwareLatency.snapshot(Clock::now());
            mailboxAge=latestFrameTime.time_since_epoch().count()
                ?std::chrono::duration<double,std::milli>(now-latestFrameTime).count():-1.0;
            readbackAge=readbackAgeMs;
            inputMean=latestInputMean;inputMax=latestInputMax;outputAbsMax=latestOutputAbsMax;
            rawRow0=latestRawRow0;bestCandidate=latestBestCandidate;
            finiteScoreRows=latestFiniteScoreRows;aboveThresholdRows=latestAboveThresholdRows;
            validClassRows=latestValidClassRows;validBoxRows=latestValidBoxRows;
            bestCandidateIndex=latestBestCandidateIndex;
            outputHash=latestOutputHash;outputNonFiniteValues=latestOutputNonFiniteValues;
            scoreNonZeroRows=latestScoreNonZeroRows;scoreMin=latestScoreMin;scoreMax=latestScoreMax;
            gpuInputDiagnostics=latestGpuInputDiagnostics;gpuOutputDiagnostics=latestGpuOutputDiagnostics;
            cbmax=0;detCount=latestDetectionCount;topScore=latestTopScore;
            for(const auto& t:callbackSamples)if(t>=cutoff)++callbackCount;
            for(const auto& t:newFrameSamples)if(t>=cutoff)++frameCount;
            for(const auto& t:readbackSamples)if(t>=cutoff)++readbackCount;
            for(const auto& t:consumerSamples)if(t.when>=cutoff) {
                ++consumerCount;
                if(t.fresh)++freshCount;else ++reuseCount;
            }
            for(const auto& t:inferenceSamples)if(t>=cutoff)++inferCount;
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
            std::vector<double> wgcFrameGaps;
            for(size_t i=1;i<newFrameSamples.size();++i) {
                if(newFrameSamples[i]>=cutoff) {
                    const double gap=std::chrono::duration<double,std::milli>(
                        newFrameSamples[i]-newFrameSamples[i-1]).count();
                    if(gap>0.0)wgcFrameGaps.push_back(gap);
                }
            }
            if(!wgcFrameGaps.empty()) {
                std::sort(wgcFrameGaps.begin(),wgcFrameGaps.end());
                wgcGapP50=wgcFrameGaps[static_cast<size_t>(0.50*(wgcFrameGaps.size()-1))];
                wgcGapP95=wgcFrameGaps[static_cast<size_t>(0.95*(wgcFrameGaps.size()-1))];
                wgcGapMax=wgcFrameGaps.back();
            }
            std::vector<double> callbackLagTimes;
            for(const auto& sample:wgcCallbackLagSamples)
                if(sample.first>=cutoff)callbackLagTimes.push_back(sample.second);
            if(!callbackLagTimes.empty()) {
                std::sort(callbackLagTimes.begin(),callbackLagTimes.end());
                wgcCallbackLagP50=callbackLagTimes[static_cast<size_t>(0.50*(callbackLagTimes.size()-1))];
                wgcCallbackLagP95=callbackLagTimes[static_cast<size_t>(0.95*(callbackLagTimes.size()-1))];
                wgcCallbackLagMax=callbackLagTimes.back();
            }
            for(size_t i=1;i<callbackSamples.size();++i) {
                if(callbackSamples[i]>=cutoff) {
                    const double gap=std::chrono::duration<double,std::milli>(
                        callbackSamples[i]-callbackSamples[i-1]).count();
                    cbmax=std::max(cbmax,gap);
                }
            }
        }
        // Refresh diagnostics from the UI timer even if inference has stopped.
        // Copy the whole observation/output report under one short lock.
        ObservationGap::Snapshot gapReport;
        ControlReport controlReport;
        {
            std::lock_guard<std::mutex> reportLock(observationMtx);
            selectedObservationGap.advance(Clock::now());
            gapReport=selectedObservationGap.snapshot();
            controlReport=observationReport;
            if(gapReport.state!=ObservationGap::State::Observed)controlReport={};
        }
        const bool diag=diagnosticOnly.load();
        const PidSettings pidLogSettings=runtimeSettingsSnapshot();
        std::wstringstream s;
        s<<std::wstring(captureBackend.begin(),captureBackend.end())<<L" "<<w<<L"x"<<h<<L" | "<<refreshHz<<L"Hz"
         <<L" | Capture "<<frameCount<<L"/s | Readback "<<readbackCount<<L"/s"
         <<L" | Infer "<<inferCount<<L"/s | "<<(eventDispatch?L"EventFrame ":L"PollTick ")<<consumerCount<<L"/s"
         <<L" | Age "<<std::fixed<<std::setprecision(1)<<inferAge<<L"ms"
         <<L" | Dets "<<detCount<<L" | "<<(diag?L"DIAG":L"YOLO")
         <<(inferenceFailed?L" | ERROR":L"");
        SetWindowTextW(wnd,s.str().c_str());

        static auto lastConsoleReport=std::chrono::steady_clock::time_point{};
        if(lastConsoleReport.time_since_epoch().count()==0 ||
            now-lastConsoleReport>=std::chrono::seconds(1)) {
            const auto previousReport=lastConsoleReport;
            lastConsoleReport=now;
            static uint64_t previousOverwriteCount=0;
            const uint64_t overwriteTotal=inferenceFrameOverwrites.load();
            const uint64_t overwritePerSecond=overwriteTotal-previousOverwriteCount;
            previousOverwriteCount=overwriteTotal;
            static uint64_t previousSupersededCount=0;
            const uint64_t supersededTotal=supersededResults.load();
            const uint64_t supersededPerSecond=supersededTotal-previousSupersededCount;
            previousSupersededCount=supersededTotal;
            std::vector<InferenceRunSample> recentSamples;
            static uint64_t previousWindowTick=0;
            uint64_t windowTick=0;bool overflow=false;
            {
                std::lock_guard<std::mutex> lock(mtx);
                windowTick=GetTickCount64();
                recentSamples.swap(reportSamples);overflow=reportOverflow;reportOverflow=false;
            }
            const uint64_t windowMs=previousWindowTick?windowTick-previousWindowTick:0;
            previousWindowTick=windowTick;
            const double windowFps=windowMs&&!overflow?1000.0*recentSamples.size()/windowMs:0.0;
            std::vector<double> prepTimes,runTimes,postTimes,dispatchWaitTimes,resultAgeTimes;
            std::vector<double> gpuMutexTimes,gpuSyncTimes,callbackWakeTimes,callbackLockTimes,submitCallTimes;
            std::vector<double> captureLockTimes,captureFlushTimes,gpuSubmitTimes,gpuShaderTimes,ovProfileSumTimes,ovProfileReadTimes,ovProfileNodeCounts;
            prepTimes.reserve(recentSamples.size());
            runTimes.reserve(recentSamples.size());
            postTimes.reserve(recentSamples.size());
            dispatchWaitTimes.reserve(recentSamples.size());
            for(const auto& sample:recentSamples) {
                prepTimes.push_back(sample.preprocessMs);
                runTimes.push_back(sample.inferenceMs);
                postTimes.push_back(sample.postprocessMs);
                dispatchWaitTimes.push_back(sample.dispatchWaitMs);
                resultAgeTimes.push_back(sample.resultAgeMs);
                if(sample.gpuMutexWaitMs>=0)gpuMutexTimes.push_back(sample.gpuMutexWaitMs);
                if(sample.gpuSyncWaitMs>=0)gpuSyncTimes.push_back(sample.gpuSyncWaitMs);
                if(sample.callbackWakeMs>=0)callbackWakeTimes.push_back(sample.callbackWakeMs);
                if(sample.callbackLockMs>=0)callbackLockTimes.push_back(sample.callbackLockMs);
                if(sample.submitCallMs>=0)submitCallTimes.push_back(sample.submitCallMs);
                if(sample.captureLockMs>=0)captureLockTimes.push_back(sample.captureLockMs);
                if(sample.captureFlushMs>=0)captureFlushTimes.push_back(sample.captureFlushMs);
                if(sample.gpuSubmitMs>=0)gpuSubmitTimes.push_back(sample.gpuSubmitMs);
                if(sample.gpuShaderMs>=0)gpuShaderTimes.push_back(sample.gpuShaderMs);
                if(sample.ovProfileSumMs>=0)ovProfileSumTimes.push_back(sample.ovProfileSumMs);
                if(sample.ovProfileReadMs>=0)ovProfileReadTimes.push_back(sample.ovProfileReadMs);
                if(sample.ovProfileNodes>=0)ovProfileNodeCounts.push_back(sample.ovProfileNodes);
            }
            auto percentile=[](std::vector<double> values,double q) {
                if(values.empty())return 0.0;
                std::sort(values.begin(),values.end());
                const size_t index=std::min(values.size()-1,
                    static_cast<size_t>(q*static_cast<double>(values.size()-1)));
                return values[index];
            };
            auto maximum=[](const std::vector<double>& values) {
                return values.empty()?0.0:*std::max_element(values.begin(),values.end());
            };
            auto mean=[](const std::vector<double>& values) {
                double total=0.0;
                for(double value:values)total+=value;
                return values.empty()?0.0:total/static_cast<double>(values.size());
            };
            const double prepP50=percentile(prepTimes,0.50);
            const double prepP95=percentile(prepTimes,0.95);
            const double prepMax=maximum(prepTimes);
            const double runP50=percentile(runTimes,0.50);
            const double runP95=percentile(runTimes,0.95);
            const double runP99=percentile(runTimes,0.99);
            const double runMax=maximum(runTimes);
            const double postP95=percentile(postTimes,0.95);
            const double postMax=maximum(postTimes);
            const double dispatchWaitP50=percentile(dispatchWaitTimes,0.50);
            const double dispatchWaitP95=percentile(dispatchWaitTimes,0.95);
            const double dispatchWaitMax=maximum(dispatchWaitTimes);
            const auto diagnosticTriplet=[&](const std::vector<double>& v){
                if(v.empty())return std::string("NA");
                std::ostringstream os;os<<std::fixed<<std::setprecision(3)<<percentile(v,0.5)<<"/"<<percentile(v,0.95)<<"/"<<maximum(v)<<"ms";return os.str();
            };
            static bool logInitialized=false;
            static std::ofstream perfLog;
            if(!logInitialized) {
                logInitialized=true;
                if(perfLogEnabled) try {
                    const auto folder=std::filesystem::absolute("logs");
                    std::filesystem::create_directories(folder);
                    SYSTEMTIME st{};
                    GetLocalTime(&st);
                    std::ostringstream fileName;
                    fileName<<"perf_"<<std::setfill('0')<<std::setw(4)<<st.wYear
                        <<std::setw(2)<<st.wMonth<<std::setw(2)<<st.wDay<<"_"
                        <<std::setw(2)<<st.wHour<<std::setw(2)<<st.wMinute
                        <<std::setw(2)<<st.wSecond<<".txt";
                    const auto filePath=folder/fileName.str();
                    perfLog.open(filePath,std::ios::out|std::ios::trunc);
                    if(perfLog)std::cout<<"[LOG] Performance log: "<<filePath.string()<<std::endl;
                } catch(const std::exception& e) {
                    std::cerr<<"[LOG] Could not create log: "<<e.what()<<std::endl;
                }
            }
            std::ostringstream perfLine;
            static uint64_t perfSequence=0;
            perfLine<<"[PERF] WGCFrame/s="<<frameCount<<" | CaptureFrame/s="<<frameCount
                <<" | PerfTickMs="<<windowTick
                <<" | PerfWindowMs="<<windowMs
                <<" | WindowInferenceFPS="<<std::fixed<<std::setprecision(3)<<windowFps
                <<" | PerfOverflow="<<(overflow?1:0)
                <<" | ConfigRevision="<<appliedConfigRevision.load(std::memory_order_acquire)
                <<" | BenchmarkFPS="<<benchmarkFps
                <<" | PerfSequence="<<++perfSequence
                <<" | CaptureRoi="<<roi()
                <<" | RunSamples="<<recentSamples.size()
                <<" | ResultAgeMean="<<std::fixed<<std::setprecision(4)<<mean(resultAgeTimes)<<"ms"
                <<" | InferenceMean="<<mean(runTimes)<<"ms"
                <<" | ResultAgeP50="<<std::fixed<<std::setprecision(2)<<percentile(resultAgeTimes,0.50)<<"ms"
                <<" | ResultAgeP95="<<percentile(resultAgeTimes,0.95)<<"ms"
                <<" | ResultAgeP99="<<percentile(resultAgeTimes,0.99)<<"ms"
                <<" | ResultAgeMax="<<maximum(resultAgeTimes)<<"ms"
                <<" | ReadbackFailed="<<(readbackFailed?1:0)
                <<" | Readback/s="<<readbackCount
                <<" | Inference/s="<<inferCount
                <<" | CaptureBackend="<<captureBackend
                <<" | CapturePipeline="<<(captureBackend=="WGC"?"LEGACY_1271":captureBackend=="DXGI"?"DXGI_DUPLICATION":"GDI_BITBLT")
                <<" | CaptureTimestamp="<<(captureBackend=="GDI"?"POLL_START":"PRESENT_QPC")
                <<" | PixelInput="<<(gpuPathEnabled.load()?"GPU_REMOTE":"HOST")
                <<" | ReadbackWaitMode="<<(gpuPathEnabled.load()?(needsGpuCpuSidecar()?"GPU_REMOTE_SIDECAR":"DISABLED_GPU_REMOTE"):captureBackend=="GDI"?"DIRECT_CPU":readbackWakeMode?"WAKE_QUERY_EXPERIMENT":"LEGACY_1MS")
                <<" | GpuCpuSidecar="<<(gpuPathEnabled.load()&&needsGpuCpuSidecar()?1:0)
                <<" | InferenceCapFPS="<<currentInferenceCapFps.load(std::memory_order_relaxed)
                <<" | GPUObserved="<<observedGpuLoad.load()
                <<" | GPUAdaptiveFresh="<<(governorFresh.load()?1:0)
                <<" | InferenceRateSkipped="<<inferenceRateSkipped.load(std::memory_order_relaxed)
                <<" | "<<(eventDispatch?"EventFrame/s=":"PollTick/s=")<<consumerCount
                <<" | Fresh/Reuse="<<freshCount<<"/"<<reuseCount
                <<" | InferInputAge="<<std::fixed<<std::setprecision(2)<<inferAge<<"ms"
                <<" | InferEndAge="<<inferEndAge<<"ms"
                <<" | SchedulerTick/s="<<(eventDispatch?0:consumerCount)
                <<" | PendingOverwrite/s="<<overwritePerSecond
                <<" | SupersededResults/s="<<supersededPerSecond
                <<" | ActiveWorkers="<<inferenceWorkerCount
                <<" | DispatchMode="<<(eventDispatch?"EVENT":"POLL-180Hz")
                <<" | WGCBufferCount="<<(captureBackend=="WGC"?wgcBufferCount:0)
                <<" | OVInputPrecision="<<(ovDetector?ovDetector->inputPrecisionName():"FP32")
                <<" | WGCMinUpdateIntervalMs="<<(captureBackend=="WGC"?wgcMinUpdateMs:0)
                <<" | GDIPollIntervalMs="<<(captureBackend=="GDI"?wgcMinUpdateMs:0)
                <<" | MinUpdateIntervalSet="<<(minIntervalSet?1:0)
                <<" | DispatchWaitP50/P95/Max="<<dispatchWaitP50<<"/"<<dispatchWaitP95<<"/"<<dispatchWaitMax<<"ms"
                <<" | MailboxAgeNow="<<mailboxAge<<"ms"
                <<" | ReadbackAge="<<readbackAge<<"ms"
                <<" | WGCSubmitAvg="<<ms<<"ms"
                <<" | CallbackWorkAvg="<<callbackWorkMs<<"ms"
                <<" | Preprocess="<<prep<<"ms"
                <<" | PreprocessP50/P95/Max="<<prepP50<<"/"<<prepP95<<"/"<<prepMax<<"ms"
                <<" | Inference="<<infer<<"ms"
                <<" | InferenceP50/P95/P99/Max="<<runP50<<"/"<<runP95<<"/"<<runP99<<"/"<<runMax<<"ms"
                <<" | Postprocess="<<post<<"ms"
                <<" | PostprocessP95/Max="<<postP95<<"/"<<postMax<<"ms"
                <<" | CallbackCompleted="<<callbackCompleted.load()
                <<" | GpuInputReady="<<(gpuPathEnabled.load()?1:0)
                <<" | GpuInputFrames="<<gpuFrames.load()
                <<" | GpuInputCompleted="<<gpuCompleted.load()
                <<" | GpuRemoteExecution="<<(gpuPathEnabled.load()?(remoteCallback?"CALLBACK":"SYNC"):"OFF")
                <<" | GpuPrepStarted="<<gpuPrepStarted.load()
                <<" | GpuPrepFinished="<<gpuPrepFinished.load()
                <<" | GpuInferStarted="<<gpuInferStarted.load()
                <<" | GpuInferReturned="<<gpuInferReturned.load()
                <<" | GpuPoolDrops="<<gpuPoolDrops.load()
                <<" | GpuSrvCreates="<<gpuSrvCreates.load()
                <<" | GpuSyncMode="<<(gpuPathEnabled.load()&&gpuPreprocessor?gpuPreprocessor->syncMode():"OFF")
                <<" | GpuInputPath="<<(gpuPathEnabled.load()?(gpuDirectRemote?"DIRECT_D3D11":"BRIDGE_COPY"):"OFF")
                <<" | GpuSyncWaitLastMs="<<gpuSyncWaitLastMs.load(std::memory_order_relaxed)
                <<" | GpuBridgeCopies="<<gpuBridgeCopies.load(std::memory_order_relaxed)
                <<" | GpuBridgeFailures="<<gpuBridgeFailures.load(std::memory_order_relaxed)
                <<" | GpuBridgeCopyBindLastMs="<<gpuBridgeCopyBindLastMs.load(std::memory_order_relaxed)
                <<" | GpuBridgeSync="<<(gpuPathEnabled.load()&&ovDetector?ovDetector->bridgeSyncMode():"OFF")
                <<" | GpuBridgeBinding="<<(gpuPathEnabled.load()&&ovDetector?ovDetector->bridgeBindingMode():"OFF")
                <<" | GpuBridgeAcquireEnqueueLastMs="<<gpuBridgeAcquireEnqueueMs.load(std::memory_order_relaxed)
                <<" | GpuBridgeCopyEnqueueLastMs="<<gpuBridgeCopyEnqueueMs.load(std::memory_order_relaxed)
                <<" | GpuBridgeReleaseEnqueueLastMs="<<gpuBridgeReleaseEnqueueMs.load(std::memory_order_relaxed)
                <<" | GpuBridgeWaitLastMs="<<gpuBridgeWaitMs.load(std::memory_order_relaxed)
                <<" | GpuBridgeBindLastMs="<<gpuBridgeBindMs.load(std::memory_order_relaxed)
                <<" | AsyncWakeMode="<<(callbackPipeline?(splitAsyncWake?"SPLIT":"LEGACY"):"OFF")
                <<" | AsyncDispatchPriority="<<asyncDispatchPriority.load()
                <<" | AsyncCompletionPriority="<<asyncCompletionPriority.load()
                <<" | AsyncScheduleSamples="<<callbackWakeTimes.size()
                <<" | GpuScheduleSamples="<<gpuMutexTimes.size()
                <<" | GpuMutexWaitP50/P95/Max="<<diagnosticTriplet(gpuMutexTimes)
                <<" | GpuSyncWaitP50/P95/Max="<<diagnosticTriplet(gpuSyncTimes)
                <<" | CallbackWakeP50/P95/Max="<<diagnosticTriplet(callbackWakeTimes)
                <<" | CallbackLockP50/P95/Max="<<diagnosticTriplet(callbackLockTimes)
                <<" | SubmitCallP50/P95/Max="<<diagnosticTriplet(submitCallTimes)
                <<" | GpuStateReuse="<<(reuseGpuState?1:0)
                <<" | CaptureLockP50/P95/Max="<<diagnosticTriplet(captureLockTimes)
                <<" | CaptureFlushP50/P95/Max="<<diagnosticTriplet(captureFlushTimes)
                <<" | GpuSubmitP50/P95/Max="<<diagnosticTriplet(gpuSubmitTimes)
                <<" | GpuTimestampProfile="<<(gpuTimestampProfile?1:0)
                <<" | GpuShaderSamples="<<gpuShaderTimes.size()
                <<" | GpuShaderP50/P95/Max="<<diagnosticTriplet(gpuShaderTimes)
                <<" | OVOpProfile="<<(ovOpProfile?1:0)
                <<" | OVProfileSamples="<<ovProfileSumTimes.size()
                <<" | OVOpSumP50/P95/Max="<<diagnosticTriplet(ovProfileSumTimes)
                <<" | OVProfileReadP50/P95/Max="<<diagnosticTriplet(ovProfileReadTimes)
                <<" | OVProfileNodesAvg="<<(ovProfileNodeCounts.empty()?-1:mean(ovProfileNodeCounts))
                <<" | DxgiApi="<<(captureBackend=="DXGI"?(usingDxgiOutput1.load()?"DuplicateOutput1":"DuplicateOutput"):"NA")
                <<" | PreprocessBackend="<<preprocessPathName
                <<" | InputMean="<<inputMean
                <<" | InputMax="<<inputMax
                <<" | OutputAbsMax="<<outputAbsMax
                <<" | OutputHash="<<std::hex<<outputHash<<std::dec
                <<" | OutputNonFinite="<<outputNonFiniteValues
                <<" | ScoreNonZeroRows="<<scoreNonZeroRows
                <<" | ScoreMin/Max="<<scoreMin<<"/"<<scoreMax
                <<" | OutputHashChanges="<<outputHashChanges.load(std::memory_order_relaxed)
                <<" | GpuRemoteDiagnostics="<<(gpuRemoteDiagnostics?1:0)
                <<" | GpuDiagEvery="<<gpuDiagEvery
                <<" | GpuDiagDispatchSamples="<<gpuDiagDispatchCount.load(std::memory_order_relaxed)
                <<" | GpuDiagInputSamples="<<gpuDiagInputSamples.load(std::memory_order_relaxed)
                <<" | GpuDiagRemoteInputSamples="<<gpuDiagRemoteInputSamples.load(std::memory_order_relaxed)
                <<" | GpuDiagRemoteInputMismatchSamples="<<gpuDiagRemoteInputMismatchSamples.load(std::memory_order_relaxed)
                <<" | GpuDiagOutputSamples="<<gpuDiagOutputSamples.load(std::memory_order_relaxed)
                <<" | GpuDiagOutputMismatchSamples="<<gpuDiagOutputMismatchSamples.load(std::memory_order_relaxed)
                <<" | GpuDiagSourceHashChanges="<<gpuDiagSourceHashChanges.load(std::memory_order_relaxed)
                <<" | GpuInputDiagValid="<<(gpuInputDiagnostics.valid?1:0)
                <<" | GpuInputDiagReadbackMs="<<gpuInputDiagnostics.readbackMs
                <<" | GpuInputSourceMean="<<gpuInputDiagnostics.sourceRgbMean
                <<" | GpuInputGpuMean="<<gpuInputDiagnostics.gpuMean
                <<" | GpuInputCpuMean="<<gpuInputDiagnostics.cpuMean
                <<" | GpuInputGpuMinMax="<<gpuInputDiagnostics.gpuMin<<"/"<<gpuInputDiagnostics.gpuMax
                <<" | GpuInputCpuMinMax="<<gpuInputDiagnostics.cpuMin<<"/"<<gpuInputDiagnostics.cpuMax
                <<" | GpuInputMaxAbsDiff="<<gpuInputDiagnostics.maxAbsDiff
                <<" | GpuInputMeanAbsDiff="<<gpuInputDiagnostics.meanAbsDiff
                <<" | GpuInputRmsDiff="<<gpuInputDiagnostics.rmsDiff
                <<" | GpuInputGpuNonFinite="<<gpuInputDiagnostics.gpuNonFinite
                <<" | GpuInputCpuNonFinite="<<gpuInputDiagnostics.cpuNonFinite
                <<" | GpuInputSourceHash="<<std::hex<<gpuInputDiagnostics.sourceHash
                <<" | GpuInputGpuHash="<<gpuInputDiagnostics.gpuTensorHash
                <<" | GpuInputCpuHash="<<gpuInputDiagnostics.cpuTensorHash<<std::dec
                <<" | GpuInputDiagError="<<([&](){std::string v=gpuInputDiagnostics.error;for(char& c:v)if(c=='|'||c==' '||c=='\t'||c=='\r'||c=='\n')c='_';return v.empty()?std::string("NA"):v;})()
                <<" | GpuRemoteTensorValid="<<(gpuInputDiagnostics.remoteTensor.valid?1:0)
                <<" | GpuRemoteTensorMatches="<<(gpuInputDiagnostics.remoteTensor.matches?1:0)
                <<" | GpuRemoteTensorReadbackMs="<<gpuInputDiagnostics.remoteTensor.readbackMs
                <<" | GpuRemoteTensorValues="<<gpuInputDiagnostics.remoteTensor.comparedValues
                <<" | GpuRemoteTensorFinitePairs="<<gpuInputDiagnostics.remoteTensor.finitePairs
                <<" | GpuRemoteTensorMaxAbsDiff="<<gpuInputDiagnostics.remoteTensor.maxAbsDiff
                <<" | GpuRemoteTensorMeanAbsDiff="<<gpuInputDiagnostics.remoteTensor.meanAbsDiff
                <<" | GpuRemoteTensorRmsDiff="<<gpuInputDiagnostics.remoteTensor.rmsDiff
                <<" | GpuRemoteTensorMean="<<gpuInputDiagnostics.remoteTensor.remoteMean
                <<" | GpuRemoteTensorMinMax="<<gpuInputDiagnostics.remoteTensor.remoteMin<<"/"<<gpuInputDiagnostics.remoteTensor.remoteMax
                <<" | GpuRemoteTensorNonFinite="<<gpuInputDiagnostics.remoteTensor.remoteNonFinite
                <<" | GpuRemoteTensorSourceNonFinite="<<gpuInputDiagnostics.remoteTensor.sourceNonFinite
                <<" | GpuRemoteTensorNonFinitePairs="<<gpuInputDiagnostics.remoteTensor.nonFinitePairs
                <<" | GpuRemoteTensorSourceHash="<<std::hex<<gpuInputDiagnostics.remoteTensor.sourceHash
                <<" | GpuRemoteTensorHash="<<gpuInputDiagnostics.remoteTensor.remoteHash<<std::dec
                <<" | GpuRemoteTensorErrorPresent="<<(gpuInputDiagnostics.remoteTensor.error.empty()?0:1)
                <<" | GpuHostCompareValid="<<(gpuOutputDiagnostics.valid?1:0)
                <<" | GpuHostCompareMatches="<<(gpuOutputDiagnostics.matches?1:0)
                <<" | GpuHostCompareMaxAbsDiff="<<gpuOutputDiagnostics.maxAbsDiff
                <<" | GpuHostCompareMeanAbsDiff="<<gpuOutputDiagnostics.meanAbsDiff
                <<" | GpuHostCompareRmsDiff="<<gpuOutputDiagnostics.rmsDiff
                <<" | GpuHostCompareNonFinite="<<gpuOutputDiagnostics.nonFinitePairs
                <<" | GpuHostCompareRemoteHash="<<std::hex<<gpuOutputDiagnostics.remoteHash
                <<" | GpuHostCompareHostHash="<<gpuOutputDiagnostics.hostHash<<std::dec
                <<" | GpuHostCompareRemoteDetections="<<gpuOutputDiagnostics.remoteDetections
                <<" | GpuHostCompareHostDetections="<<gpuOutputDiagnostics.hostDetections
                <<" | GpuHostCompareRemoteTopScore="<<gpuOutputDiagnostics.remoteTopScore
                <<" | GpuHostCompareHostTopScore="<<gpuOutputDiagnostics.hostTopScore
                <<" | GpuHostCompareHostInferenceMs="<<gpuOutputDiagnostics.hostInferenceMs
                <<" | GpuHostCompareErrorPresent="<<(gpuOutputDiagnostics.error.empty()?0:1)
                <<" | GpuHostCompareError="<<([&](){std::string v=gpuOutputDiagnostics.error;for(char& c:v)if(c=='|'||c==' '||c=='\\t'||c=='\\r'||c=='\\n')c='_';return v.empty()?std::string("NA"):v;})()
                <<" | Detections="<<detCount
                <<" | TopScore="<<std::setprecision(5)<<topScore
                <<" | ScoreRowsFinite/AboveThr="<<finiteScoreRows<<"/"<<aboveThresholdRows
                <<" | ClassRowsValid/BoxRowsValid="<<validClassRows<<"/"<<validBoxRows
                <<" | BestCandidateIndex="<<bestCandidateIndex
                <<" | BestCandidate=["<<bestCandidate[0]<<","<<bestCandidate[1]<<","<<bestCandidate[2]<<","
                    <<bestCandidate[3]<<","<<bestCandidate[4]<<","<<bestCandidate[5]<<"]"
                <<" | RawRow0=["<<rawRow0[0]<<","<<rawRow0[1]<<","<<rawRow0[2]<<","
                    <<rawRow0[3]<<","<<rawRow0[4]<<","<<rawRow0[5]<<"]"
                <<" | CaptureMode="<<captureModeName
                <<" | CaptureTarget="<<captureTargetName
                <<" | ForegroundExe="<<foregroundExeCache
                <<" | ForegroundPID="<<foregroundPidCache
                <<" | HostIntegrity="<<integrityLevelName(hostIntegrityCache)
                <<" | ForegroundIntegrity="<<integrityLevelName(foregroundIntegrityCache)
                <<" | UIPIMismatch="<<(uipiMismatch?1:0)
                <<" | Provider="<<providerName
                <<" | ModelInputSize="<<modelInputSize.load(std::memory_order_relaxed)
                // Compositor/event gaps can grow when the source display is static;
                // they are not equivalent to the GPU inference duration.
                <<" | CompositorGap(avg/p95/max)="<<compAvg<<"/"<<compP95<<"/"<<compMax<<"ms"
                <<" | WGCFrameGap(P50/P95/Max)="<<wgcGapP50<<"/"<<wgcGapP95<<"/"<<wgcGapMax<<"ms"
                <<" | WGCCallbackLag(P50/P95/Max)="<<wgcCallbackLagP50<<"/"<<wgcCallbackLagP95<<"/"<<wgcCallbackLagMax<<"ms"
                <<" | CaptureTimestampSource="<<(captureBackend=="WGC"?"SystemRelativeTime_QPC":captureBackend=="DXGI"?"LastPresentTime_QPC":"GDI_PollStart_SteadyClock")
                <<" | WGCEventGapMax="<<cbmax<<"ms"
                <<" | ReadbackSkipped="<<skipped
                <<" | Mode="<<(diag?"diagnostic":"YOLO latest-frame")
                <<" | AssistConfigured="<<(assistConfigured.load()?1:0)
                <<" | ClassEnabledMask="<<runtimeClassEnabledMask.load(std::memory_order_relaxed)
                <<" | ClassHotkeyToggleCount="<<classHotkeyToggleCount.load(std::memory_order_relaxed)
    <<" | TriggerFires="<<triggerFireCount.load(std::memory_order_relaxed)
    <<" | AimRadiusPx="<<aimRadiusPx.load(std::memory_order_relaxed)
                <<" | ClassHotkeysConfigured="<<([&](){uint64_t n=0;for(const auto& k:classHotkeyVirtualKeys)if(k.load(std::memory_order_relaxed))++n;return n;})()
                <<" | HotkeyHeld="<<(assistHotkeyDown.load()?1:0)
                <<" | HotkeyToFirstOutputMs="<<assistHotkeyToFirstOutputMs.load()
                <<" | CrosshairEnabled="<<(crosshairEnabled.load()?1:0)
                <<" | CrosshairConfigured="<<(crosshairConfigured.load()?1:0)
                <<" | CrosshairSampleHSV="<<crosshairSampleH.load()<<","<<crosshairSampleS.load()<<","<<crosshairSampleV.load()
                <<" | CrosshairFound="<<(crosshairFound.load()?1:0)
                <<" | CrosshairXY="<<crosshairX.load()<<","<<crosshairY.load()
                <<" | CrosshairScore="<<crosshairScore.load()
                <<" | CrosshairPixels="<<crosshairPixels.load()
                <<" | CrosshairUpdate="<<crosshairUpdateMs.load()<<"ms"
                <<" | CrosshairProcessed="<<crosshairProcessedFrames.load()
                <<" | CrosshairQueueOverwrites="<<crosshairQueueOverwrites.load()
                <<" | CrosshairOrigin="<<(crosshairOriginUsingReticle.load()?"RETICLE":"ROI_CENTER")
                <<" | CrosshairCenterFallbacks="<<crosshairCenterFallbacks.load()
                <<" | CrosshairSuppressed="<<assistCrosshairSuppressed.load()
                <<" | RMBHeld="<<(assistHotkeyDown.load()?1:0)
                <<" | RawMouseMsgs="<<assistRawMouseMessages.load()
                <<" | RawInputForeground/Background="<<assistRawInputForegroundMessages.load()<<"/"<<assistRawInputBackgroundMessages.load()
                <<" | RawInputReadErrors="<<assistRawInputReadErrors.load()
                <<" | RawButtonEdgesDown/Up="<<assistRawButtonDownObserved.load()<<"/"<<assistRawButtonUpObserved.load()
                <<" | RawRightPacketsDown/Up="<<assistRawRightDownPackets.load()<<"/"<<assistRawRightUpPackets.load()
                <<" | RawButtonFlagsLast/OR="<<assistRawLastButtonFlags.load()<<"/"<<assistRawButtonFlagsOr.load()
                <<" | RawLastDevice=0x"<<std::hex<<assistRawLastDevice.load()<<std::dec
                <<" | HookButtonEdgesDown/Up="<<assistHookButtonDownObserved.load()<<"/"<<assistHookButtonUpObserved.load()
                <<" | AsyncPollSamples="<<assistPollSamples.load()
                <<" | AsyncPollState="<<assistPollState.load()
                <<" | AsyncPollEdgesDown/Up="<<assistPollDownEvents.load()<<"/"<<assistPollUpEvents.load()
                <<" | RMBDownEvents="<<assistRawDownEvents.load()
                <<" | RMBUpEvents="<<assistRawUpEvents.load()
                <<" | HookRMBDown/Up="<<assistHookDownEvents.load()<<"/"<<assistHookUpEvents.load()
                <<" | PollRMBDown/Up="<<assistPollDownEvents.load()<<"/"<<assistPollUpEvents.load()
                <<" | RMBInputSource="<<([&](){const int v=assistLastInputSource.load();return v==1?"RAWINPUT":(v==2?"LLHOOK":(v==3?"ASYNC_POLL":"NONE"));})()
                <<" | TargetFound="<<(controlReport.found?1:0)
                <<" | TargetClass="<<controlReport.classId
                <<" | SelectedObservationState="<<static_cast<unsigned>(gapReport.state)
                <<" | SelectedObservationMissingFrames="<<gapReport.frames
                <<" | SelectedObservationGapEpisodes="<<gapReport.episodes
                <<" | SelectedObservationShortRecoveries="<<gapReport.shortRecoveries
                <<" | SelectedObservationExpired="<<gapReport.expired
                <<" | SelectedObservationStalls="<<gapReport.stalls
                <<" | SelectedObservationRejected="<<gapReport.rejected
                <<" | TargetErrorXY="<<controlReport.errorX<<","<<controlReport.errorY
                <<" | ControlMode=V3-original"
                <<" | V3PendingFramePxXY="<<controlReport.pendingX<<","<<controlReport.pendingY
                <<" | V3FutureErrorFramePxXY="<<controlReport.futureX<<","<<controlReport.futureY
                <<" | V3BrakeClampedXY="<<controlReport.brakeX<<","<<controlReport.brakeY
                <<" | PredictedLeadXY="<<controlReport.leadX<<","<<controlReport.leadY
                <<" | TargetVelocityXY="<<controlReport.velocityX<<","<<controlReport.velocityY
                <<" | PredictionHorizonMs="<<controlReport.horizon
                <<" | PredictionFrameAgeHorizonMs="<<assistPredictionFrameAgeHorizonMs.load()
                <<" | PredictionOutputDelayHorizonMs="<<assistPredictionOutputDelayHorizonMs.load()
                <<" | PredictionConfiguredDelayMs="<<assistPredictionConfiguredLatencyMs.load()
                <<" | V3LatencyMode="<<(pidLogSettings.v3.autoLatency?"AUTO":"MANUAL")
                <<" | V3LatencySamples="<<latencyStatus.count
                <<" | V3LatencyState="<<(pidLogSettings.v3.autoLatency?(latencyStatus.ready()?"READY":"NO_SAMPLE"):"MANUAL")
                <<" | V3AutoLatencyMs="<<(latencyStatus.ready()?std::to_string(SoftwareLatencyWindow::automaticTotal(pidLogSettings.v3,latencyStatus.latestMs)):"NA")
                <<" | V3SoftwareFrameAgeMs="<<(latencyStatus.ready()?std::to_string(latencyStatus.latestMs):"NA")
                <<" | V3SoftwareMedianMs="<<(latencyStatus.medianReady()?std::to_string(latencyStatus.medianMs):"NA")
                <<" | V3DownstreamLatencyMs="<<pidLogSettings.v3.downstreamLatencyMs
                <<" | V3ManualLatencyMs="<<pidLogSettings.v3.latencyMs
                <<" | V3LastAppliedLatencyMs="<<(assistPredictionConfiguredLatencyMs.load()>=0?std::to_string(assistPredictionConfiguredLatencyMs.load()):"NA")
                <<" | V3MaxStepLimit="<<assistV3MaxStep.load()
                <<" | V3EffectiveLatencyMs="<<latencyStatus.resolve(pidLogSettings.v3)
                <<" | PredictorInnovationPx="<<assistPredictionInnovationPx.load()
                <<" | PredictorRobustWeight="<<assistPredictionRobustWeight.load()
                <<" | OutputDispatchEmaMs="<<assistOutputDispatchLatencyMs.load()
                <<" | MotionAccelerationXY="<<assistMotionAccelerationX.load()<<","<<assistMotionAccelerationY.load()
                <<" | MotionConfidence="<<assistMotionConfidence.load()
                <<" | MotionReversalXY="<<(assistMotionReversalX.load()?1:0)<<","<<(assistMotionReversalY.load()?1:0)
                <<" | PIDAdaptiveAlphaXY="<<assistPidAdaptiveAlphaX.load()<<","<<assistPidAdaptiveAlphaY.load()
                <<" | PIDStableTrackingXY="<<(assistPidStableX.load()?1:0)<<","<<(assistPidStableY.load()?1:0)
                <<" | PIDDTermLimitedXY="<<(assistPidDLimitedX.load()?1:0)<<","<<(assistPidDLimitedY.load()?1:0)
                <<" | PIDDTermEffectiveXY="<<assistPidEffectiveDX.load()<<","<<assistPidEffectiveDY.load()
                <<" | PIDOutputReversals="<<assistPidReversalCount.load()
                <<" | ControlEnqueueMs="<<controlReport.enqueueMs
                <<" | PIDKpXY="<<pidLogSettings.kpX<<","<<pidLogSettings.kpY
                <<" | PIDKiXY="<<pidLogSettings.kiX<<","<<pidLogSettings.kiY
                <<" | PIDKdXY="<<pidLogSettings.kdX<<","<<pidLogSettings.kdY
                <<" | PIDSmooth="<<pidLogSettings.smooth
                <<" | PIDDeadzone="<<pidLogSettings.deadzone
                <<" | PIDMaxMove="<<pidLogSettings.maxMove
                <<" | DirectionBrake="<<(pidLogSettings.directionBrake?1:0)
                <<" | PredictionEnabled="<<(pidLogSettings.predictionEnabled?1:0)
                <<" | PredictionLatencyCompMs="<<pidLogSettings.latencyCompMs
                <<" | PredictionMaxMs="<<pidLogSettings.maxPredictionMs
                <<" | PredictionMaxLeadPx="<<pidLogSettings.maxLeadPx
                <<" | VelocityAlphaRef100Hz="<<pidLogSettings.velocityAlpha
                <<" | UDPPacketsSent="<<assistUpdates.load()
                <<" | UDPZeroPackets="<<assistZeroPackets.load()
                <<" | UDPNoTargetSuppressed="<<assistNoTargetPackets.load()
                <<" | UDPNoMoveSuppressed="<<assistNoMoveSuppressed.load()
                <<" | UDPStaleTargetSuppressed="<<assistStaleTargetSuppressed.load()
                <<" | PIDRawXY="<<controlReport.rawX<<","<<controlReport.rawY
                <<" | PIDOutXY="<<controlReport.dx<<","<<controlReport.dy
                <<" | UDPSendErrors="<<assistSendFailures.load();
            if(controlSender && controlSender->isDirectMakcu()) {
                const auto timing=controlSender->outputTimingSnapshotAndClear();
                perfLine<<" | OutputMode=MAKCU_SERIAL"
                        <<" | MakcuBaud="<<controlSender->makcuBaud()
                        <<" | MakcuQueued="<<controlSender->outputAccepted()
                        <<" | MakcuWritten="<<controlSender->outputWritten()
                        <<" | MakcuExpired="<<controlSender->outputExpired()
                        <<" | MakcuCancelled="<<controlSender->outputCancelled()
                        <<" | MakcuWriteErrors="<<controlSender->outputWriteErrors()
                        <<" | PuzzleRunning="<<(puzzleRunning.load()?1:0)
                        <<" | PuzzleStarts="<<puzzleStarts.load()
                        <<" | PuzzleStops="<<puzzleStops.load()
                        <<" | PuzzlePointIndex="<<puzzlePointIndex.load()
                        <<" | PuzzlePointCount="<<puzzlePointCount.load()
                        <<" | PuzzleAccepted="<<controlSender->puzzleAccepted()
                        <<" | PuzzleWritten="<<controlSender->puzzleWritten()
                        <<" | PuzzleCancelled="<<controlSender->puzzleCancelled()
                        <<" | PuzzleSnapshotRevision="<<puzzleSnapshotRevision.load()
                        <<" | PuzzleReloads="<<puzzleReloads.load()
                        <<" | PuzzleReloadErrors="<<puzzleReloadErrors.load()
                        <<" | PuzzleQueueDepth="<<controlSender->puzzleQueueDepth()
                        <<" | PuzzleMaxQueueDepth="<<controlSender->puzzleMaxQueueDepth()
                        <<" | PuzzleBackpressure="<<controlSender->puzzleBackpressure()
                        <<" | PuzzleLateWrites="<<controlSender->puzzleLateWrites()
                        <<" | PuzzleQueueWaitEmaMs="<<controlSender->puzzleQueueWaitEmaMs()
                        <<" | FusionMode=ROUND_ROBIN_1_1"
                        <<" | MakcuPidRateLimitHz="<<controlSender->makcuPidRateHz()
                        <<" | MakcuPidWriteHz="<<(windowMs>0?1000.0*static_cast<double>(timing.samples)/windowMs:0.0)
                        <<" | MakcuTimingSamples="<<timing.samples
                        <<" | MakcuQueueWaitP50/P95/Max="<<timing.queueWait.p50<<"/"<<timing.queueWait.p95<<"/"<<timing.queueWait.maximum<<"ms"
                        <<" | MakcuWriteCallP50/P95/Max="<<timing.writeCall.p50<<"/"<<timing.writeCall.p95<<"/"<<timing.writeCall.maximum<<"ms"
                        <<" | CaptureToMakcuOldestP50/P95/Max="<<timing.captureToWriteOldest.p50<<"/"<<timing.captureToWriteOldest.p95<<"/"<<timing.captureToWriteOldest.maximum<<"ms"
                        <<" | CaptureToMakcuNewestP50/P95/Max="<<timing.captureToWriteNewest.p50<<"/"<<timing.captureToWriteNewest.p95<<"/"<<timing.captureToWriteNewest.maximum<<"ms";
            } else {
                perfLine<<" | OutputMode=UDP";
            }
            if(inferenceFailed)perfLine<<" | ERROR="<<inferenceError;
            if(readbackFailed)perfLine<<" | READBACK_ERROR";
            std::cout<<perfLine.str()<<std::endl;
            if(perfLog)perfLog<<perfLine.str()<<std::endl;
        }
    }
    void paint(HDC dc,RECT const& rc) {
        FillRect(dc,&rc,static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        std::shared_ptr<const std::vector<uint8_t>> framePixels;
        std::vector<YoloDetection> frameDetections;
        std::optional<std::pair<double,double>> frameAim;
        std::optional<std::pair<double,double>> framePredictedAim;
        int frameAimClass=-1;
        int imageW=0,imageH=0;
        const bool showCrosshair=crosshairEnabled.load(std::memory_order_relaxed);
        const bool haveCrosshair=crosshairFound.load(std::memory_order_relaxed);
        const double reticleX=crosshairX.load(std::memory_order_relaxed);
        const double reticleY=crosshairY.load(std::memory_order_relaxed);
        {
            // Copy a coherent preview snapshot quickly; never hold the capture
            // mailbox lock during StretchDIBits, Rectangle or text rendering.
            std::lock_guard<std::mutex> l(mtx);
            framePixels=pixels;
            frameDetections=detections;
            frameAim=latestAimPoint;
            framePredictedAim=latestPredictedAimPoint;
            frameAimClass=latestAimClass;
            if(lastDetectionFrameTime.time_since_epoch().count()==0 ||
               std::chrono::steady_clock::now()-lastDetectionFrameTime>std::chrono::milliseconds(90)) {
                frameDetections.clear();
                frameAim.reset();
                framePredictedAim.reset();
                frameAimClass=-1;
            }
            imageW=gpuPathEnabled.load()?cpuSidecarW:pw;imageH=gpuPathEnabled.load()?cpuSidecarH:ph;
        }
        if(!framePixels||framePixels->empty()||imageW<=0||imageH<=0) {
            SetBkMode(dc,TRANSPARENT);SetTextColor(dc,RGB(255,255,255));
            RECT r=rc;DrawTextW(dc,L"Waiting for capture frame...",-1,&r,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
            return;
        }
        BITMAPINFO bi{};
        bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth=imageW;bi.bmiHeader.biHeight=-imageH;
        bi.bmiHeader.biPlanes=1;bi.bmiHeader.biBitCount=32;bi.bmiHeader.biCompression=BI_RGB;
        const int viewW=rc.right-rc.left,viewH=rc.bottom-rc.top;
        SetStretchBltMode(dc,COLORONCOLOR);
        StretchDIBits(dc,0,0,viewW,viewH,0,0,imageW,imageH,
            framePixels->data(),&bi,DIB_RGB_COLORS,SRCCOPY);
        HPEN pen=CreatePen(PS_SOLID,2,RGB(0,255,80));
        HGDIOBJ oldPen=SelectObject(dc,pen);
        HGDIOBJ oldBrush=SelectObject(dc,GetStockObject(HOLLOW_BRUSH));
        SetBkMode(dc,TRANSPARENT);
        for(const auto& det:frameDetections) {
            int x1=static_cast<int>(det.x1*viewW/416.0f);
            int y1=static_cast<int>(det.y1*viewH/416.0f);
            int x2=static_cast<int>(det.x2*viewW/416.0f);
            int y2=static_cast<int>(det.y2*viewH/416.0f);
            Rectangle(dc,x1,y1,x2,y2);
            wchar_t label[80]{};
            swprintf_s(label,L"%s  %.0f%%",detectionClassName(det.classId),det.confidence*100.0f);
            SetTextColor(dc,RGB(0,255,80));
            TextOutW(dc,x1,std::max(0,y1-18),label,static_cast<int>(wcslen(label)));
        }
        SelectObject(dc,oldBrush);SelectObject(dc,oldPen);DeleteObject(pen);
        if(frameAim) {
            const int ax=static_cast<int>(frameAim->first*viewW/416.0);
            const int ay=static_cast<int>(frameAim->second*viewH/416.0);
            HPEN aimPen=CreatePen(PS_SOLID,3,RGB(255,64,64));
            HGDIOBJ oldAimPen=SelectObject(dc,aimPen);
            HGDIOBJ oldAimBrush=SelectObject(dc,GetStockObject(HOLLOW_BRUSH));
            MoveToEx(dc,ax-12,ay,nullptr);LineTo(dc,ax+13,ay);
            MoveToEx(dc,ax,ay-12,nullptr);LineTo(dc,ax,ay+13);
            Ellipse(dc,ax-6,ay-6,ax+7,ay+7);
            wchar_t aimLabel[64]{};
            swprintf_s(aimLabel,L"TARGET %s",detectionClassName(frameAimClass));
            SetTextColor(dc,RGB(255,80,80));
            TextOutW(dc,std::min(viewW-120,ax+10),std::max(0,ay-24),
                aimLabel,static_cast<int>(wcslen(aimLabel)));
            SelectObject(dc,oldAimBrush);SelectObject(dc,oldAimPen);DeleteObject(aimPen);
        }
        if(framePredictedAim) {
            const int px=static_cast<int>(framePredictedAim->first*viewW/416.0);
            const int py=static_cast<int>(framePredictedAim->second*viewH/416.0);
            HPEN predictedPen=CreatePen(PS_DOT,2,RGB(255,180,0));
            HGDIOBJ oldPredicted=SelectObject(dc,predictedPen);
            MoveToEx(dc,px-9,py,nullptr);LineTo(dc,px+10,py);
            MoveToEx(dc,px,py-9,nullptr);LineTo(dc,px,py+10);
            SelectObject(dc,oldPredicted);DeleteObject(predictedPen);
        }
        if(showCrosshair) {
            const int centerX=viewW/2,centerY=viewH/2;
            HPEN centerPen=CreatePen(PS_DOT,1,RGB(255,64,64));
            HGDIOBJ oldCenter=SelectObject(dc,centerPen);
            MoveToEx(dc,centerX-10,centerY,nullptr);LineTo(dc,centerX+11,centerY);
            MoveToEx(dc,centerX,centerY-10,nullptr);LineTo(dc,centerX,centerY+11);
            SelectObject(dc,oldCenter);DeleteObject(centerPen);
            if(haveCrosshair) {
                const int rx=static_cast<int>(reticleX*viewW/imageW);
                const int ry=static_cast<int>(reticleY*viewH/imageH);
                HPEN reticlePen=CreatePen(PS_SOLID,2,RGB(0,255,255));
                HGDIOBJ oldReticle=SelectObject(dc,reticlePen);
                MoveToEx(dc,rx-14,ry,nullptr);LineTo(dc,rx+15,ry);
                MoveToEx(dc,rx,ry-14,nullptr);LineTo(dc,rx,ry+15);
                Ellipse(dc,rx-5,ry-5,rx+6,ry+6);
                SelectObject(dc,oldReticle);DeleteObject(reticlePen);
            }
        }
        SetTextColor(dc,RGB(255,255,0));
        RECT label{8,8,viewW-8,40};
        wchar_t statusLabel[180]{};
        if(showCrosshair) {
            if(haveCrosshair)swprintf_s(statusLabel,L"CSAssist V2.1.7 | Crosshair FOUND (%.1f, %.1f) | Red=center, Cyan=reticle, Orange=predicted | sample hotkey calibrates",reticleX,reticleY);
            else if(!crosshairConfigured.load())swprintf_s(statusLabel,L"CSAssist V2.1.7 | Crosshair not calibrated - press configured sample hotkey | output suppressed");
            else swprintf_s(statusLabel,L"CSAssist V2.1.7 | Crosshair not found - check sample color/visibility | output suppressed");
        } else {
            swprintf_s(statusLabel,L"CSAssist V2.1.7 | Orange=V3 forecast (active output only) | 1/2/3 ROI | D diagnostic | S save | ESC exit");
        }
        DrawTextW(dc,statusLabel,-1,&label,DT_SINGLELINE);
    }
    bool save() {
        std::shared_ptr<const std::vector<uint8_t>> framePixels;
        int imageW=0,imageH=0;
        {
            std::lock_guard<std::mutex> l(mtx);
            framePixels=pixels;
            imageW=gpuPathEnabled.load()?cpuSidecarW:pw;imageH=gpuPathEnabled.load()?cpuSidecarH:ph;
        }
        if(!framePixels||framePixels->empty())return false;
        std::filesystem::create_directories(L"captures");
        SYSTEMTIME st{};GetLocalTime(&st);
        std::wstringstream n;
        n<<L"captures\\roi_"<<st.wYear<<st.wMonth<<st.wDay<<L"_"
         <<st.wHour<<st.wMinute<<st.wSecond<<L".bmp";
        BITMAPFILEHEADER a{};BITMAPINFOHEADER b{};
        a.bfType=0x4D42;a.bfOffBits=sizeof(a)+sizeof(b);
        a.bfSize=a.bfOffBits+static_cast<DWORD>(framePixels->size());
        b.biSize=sizeof(b);b.biWidth=imageW;b.biHeight=-imageH;b.biPlanes=1;
        b.biBitCount=32;b.biCompression=BI_RGB;b.biSizeImage=static_cast<DWORD>(framePixels->size());
        std::ofstream f(std::filesystem::path(n.str()),std::ios::binary);
        if(!f)return false;
        f.write(reinterpret_cast<const char*>(&a),sizeof(a));
        f.write(reinterpret_cast<const char*>(&b),sizeof(b));
        f.write(reinterpret_cast<const char*>(framePixels->data()),static_cast<std::streamsize>(framePixels->size()));
        return f.good();
    }
};
Engine* engine=nullptr;
enum class AssistHotkeyKind { MouseLeft,MouseRight,MouseMiddle,MouseX1,MouseX2,Keyboard };
struct AssistHotkeyConfig {
    AssistHotkeyKind kind=AssistHotkeyKind::MouseRight;
    int vk=0;
    int requiredModifiers=0; // bit 0=Ctrl, bit 1=Shift, bit 2=Alt
    bool toggle=false;
    std::wstring label=L"mouse-right";
};
AssistHotkeyConfig gAssistHotkey;
std::atomic<bool> globalHookReady{false};
std::atomic<bool> globalHookThreadRunning{false};
std::atomic<DWORD> globalHookThreadId{0};
std::thread globalMouseHookThread;
std::mutex globalHookInitMutex;
std::condition_variable globalHookInitCv;
bool globalHookInitComplete=false;
std::atomic<bool> globalPhysicalHotkeyDown{false};
std::atomic<bool> mouseHotkeyPollerStop{false};
std::atomic<bool> mouseHotkeyPollerAssistEnabled{false};
std::thread mouseHotkeyPollerThread;
HANDLE mouseHotkeyPollerStopEvent=nullptr;
std::array<bool,256> globalKeyboardDown{};
bool globalKeyboardComboActive=false;

bool isMouseHotkey() { return gAssistHotkey.kind!=AssistHotkeyKind::Keyboard; }
int mouseHotkeyVirtualKey() {
    // GetAsyncKeyState reports physical mouse buttons. Respect Windows'
    // logical left/right swap so "Mouse Right" means the user's right button.
    const bool swapped=GetSystemMetrics(SM_SWAPBUTTON)!=0;
    switch(gAssistHotkey.kind) {
    case AssistHotkeyKind::MouseLeft: return swapped?VK_RBUTTON:VK_LBUTTON;
    case AssistHotkeyKind::MouseRight: return swapped?VK_LBUTTON:VK_RBUTTON;
    case AssistHotkeyKind::MouseMiddle: return VK_MBUTTON;
    case AssistHotkeyKind::MouseX1: return VK_XBUTTON1;
    case AssistHotkeyKind::MouseX2: return VK_XBUTTON2;
    case AssistHotkeyKind::Keyboard: break;
    }
    return 0;
}
// Mouse hotkey control is sampled from the asynchronous physical button state.
// Raw Input and WH_MOUSE_LL remain independent diagnostics, not competing writers.
// This avoids cross-thread duplicate-edge races between two independent mouse event streams.
void publishPhysicalHotkey(bool down,RmbInputSource source) {
    // LLHOOK and Raw Input are redundant sources. A single physical-state
    // atomic deduplicates the same edge regardless of which source arrives first.
    const bool previous=globalPhysicalHotkeyDown.exchange(down,std::memory_order_acq_rel);
    if(previous==down||!engine)return;
    if(gAssistHotkey.toggle) {
        if(down)engine->setRmbHeldFast(!engine->assistHotkeyIsHeld(),source);
    } else {
        engine->setRmbHeldFast(down,source);
    }
}

static HANDLE gDesktopStopEvent=nullptr,gDesktopParent=nullptr;
static bool gDesktopManaged=false;
LRESULT CALLBACK GlobalLowLevelMouseProc(int code,WPARAM message,LPARAM data) {
    if(code==HC_ACTION) {
        const auto* m=reinterpret_cast<const MSLLHOOKSTRUCT*>(data);
        bool down=false,up=false,match=false;
        switch(gAssistHotkey.kind) {
        case AssistHotkeyKind::MouseLeft:
            down=(message==WM_LBUTTONDOWN||message==WM_NCLBUTTONDOWN);
            up=(message==WM_LBUTTONUP||message==WM_NCLBUTTONUP); match=down||up; break;
        case AssistHotkeyKind::MouseRight:
            down=(message==WM_RBUTTONDOWN||message==WM_NCRBUTTONDOWN);
            up=(message==WM_RBUTTONUP||message==WM_NCRBUTTONUP); match=down||up; break;
        case AssistHotkeyKind::MouseMiddle:
            down=(message==WM_MBUTTONDOWN||message==WM_NCMBUTTONDOWN);
            up=(message==WM_MBUTTONUP||message==WM_NCMBUTTONUP); match=down||up; break;
        case AssistHotkeyKind::MouseX1:
        case AssistHotkeyKind::MouseX2: {
            const bool wanted=(HIWORD(m->mouseData)==(gAssistHotkey.kind==AssistHotkeyKind::MouseX1?XBUTTON1:XBUTTON2));
            down=(message==WM_XBUTTONDOWN||message==WM_NCXBUTTONDOWN)&&wanted;
            up=(message==WM_XBUTTONUP||message==WM_NCXBUTTONUP)&&wanted;
            match=down||up; break;
        }
        case AssistHotkeyKind::Keyboard: break;
        }
        // Observe LLHOOK independently, but do not use it to drive mouse-hotkey state.
        // Raw Input is the single authoritative mouse source (same proven path as V1.19).
        if(match&&engine)engine->noteHookMouseButtonEdge(down);
    }
    return CallNextHookEx(nullptr,code,message,data);
}
LRESULT CALLBACK GlobalLowLevelKeyboardProc(int code,WPARAM message,LPARAM data) {
    if(code==HC_ACTION) {
        const auto* k=reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
        const int vk=static_cast<int>(k->vkCode);
        const bool down=(message==WM_KEYDOWN||message==WM_SYSKEYDOWN);
        const bool up=(message==WM_KEYUP||message==WM_SYSKEYUP);
        bool wasDown=false;
        if(vk>=0&&vk<static_cast<int>(globalKeyboardDown.size())) {
            wasDown=globalKeyboardDown[static_cast<size_t>(vk)];
            if(down)globalKeyboardDown[static_cast<size_t>(vk)]=true;
            else if(up)globalKeyboardDown[static_cast<size_t>(vk)]=false;
        }
        auto modifierDown=[](int left,int right,int generic) {
            return globalKeyboardDown[static_cast<size_t>(left)]||
                   globalKeyboardDown[static_cast<size_t>(right)]||
                   globalKeyboardDown[static_cast<size_t>(generic)];
        };
        const bool ctrl=modifierDown(VK_LCONTROL,VK_RCONTROL,VK_CONTROL);
        const bool shift=modifierDown(VK_LSHIFT,VK_RSHIFT,VK_SHIFT);
        const bool alt=modifierDown(VK_LMENU,VK_RMENU,VK_MENU);
        const int modifiers=(ctrl?1:0)|(shift?2:0)|(alt?4:0);

        if(gAssistHotkey.kind==AssistHotkeyKind::Keyboard) {
            const bool modifiersOk=((gAssistHotkey.requiredModifiers&1)==0||ctrl)&&
                ((gAssistHotkey.requiredModifiers&2)==0||shift)&&
                ((gAssistHotkey.requiredModifiers&4)==0||alt);
            if(vk==gAssistHotkey.vk) {
                if(down&&modifiersOk&&!globalKeyboardComboActive) {
                    globalKeyboardComboActive=true;
                    publishPhysicalHotkey(true,RmbInputSource::LowLevelHook);
                } else if(up&&globalKeyboardComboActive) {
                    globalKeyboardComboActive=false;
                    publishPhysicalHotkey(false,RmbInputSource::LowLevelHook);
                }
            }
            // Releasing a required modifier while the trigger key is still down
            // must release the hold-mode hotkey immediately.
            if(up&&globalKeyboardComboActive&&!modifiersOk&&vk!=gAssistHotkey.vk) {
                globalKeyboardComboActive=false;
                publishPhysicalHotkey(false,RmbInputSource::LowLevelHook);
            }
        }
    }
    return CallNextHookEx(nullptr,code,message,data);
}

void globalMouseHookThreadMain() {
    MSG msg{};
    PeekMessageW(&msg,nullptr,WM_USER,WM_USER,PM_NOREMOVE);
    globalHookThreadId.store(GetCurrentThreadId(),std::memory_order_release);
    HHOOK mouseHook=SetWindowsHookExW(WH_MOUSE_LL,GlobalLowLevelMouseProc,GetModuleHandleW(nullptr),0);
    HHOOK keyboardHook=SetWindowsHookExW(WH_KEYBOARD_LL,GlobalLowLevelKeyboardProc,GetModuleHandleW(nullptr),0);
    const bool selectedReady=isMouseHotkey()?(mouseHook!=nullptr):(keyboardHook!=nullptr);
    globalHookReady.store(selectedReady,std::memory_order_release);
    globalHookThreadRunning.store(selectedReady,std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(globalHookInitMutex);
        globalHookInitComplete=true;
    }
    globalHookInitCv.notify_all();
    if(!selectedReady) {
        std::cerr<<"[INPUT] Selected low-level hook install failed; Win32 error="<<GetLastError()<<std::endl;
        if(mouseHook)UnhookWindowsHookEx(mouseHook);
        if(keyboardHook)UnhookWindowsHookEx(keyboardHook);
        return;
    }
    std::cout<<"[INPUT] Global low-level mouse/keyboard hooks installed; selected="
             <<(isMouseHotkey()?"mouse":"keyboard")
             <<" | class-hotkeys="<<(engine&&engine->hasClassHotkeys()?"ON":"OFF")<<std::endl;
    while(GetMessageW(&msg,nullptr,0,0)>0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if(mouseHook)UnhookWindowsHookEx(mouseHook);
    if(keyboardHook)UnhookWindowsHookEx(keyboardHook);
    globalPhysicalHotkeyDown.store(false,std::memory_order_release);
    globalKeyboardDown.fill(false);globalKeyboardComboActive=false;
    if(engine)engine->setRmbHeldFast(false,RmbInputSource::LowLevelHook);
    globalHookReady.store(false,std::memory_order_release);
    globalHookThreadRunning.store(false,std::memory_order_release);
}

void stopMouseHotkeyPoller() {
    mouseHotkeyPollerStop.store(true,std::memory_order_release);
    mouseHotkeyPollerAssistEnabled.store(false,std::memory_order_release);
    if(mouseHotkeyPollerStopEvent)SetEvent(mouseHotkeyPollerStopEvent);
    if(mouseHotkeyPollerThread.joinable())mouseHotkeyPollerThread.join();
    if(mouseHotkeyPollerStopEvent) {
        CloseHandle(mouseHotkeyPollerStopEvent);
        mouseHotkeyPollerStopEvent=nullptr;
    }
}
void stopGlobalRmbFallback() {
    stopMouseHotkeyPoller();
    const DWORD hookTid=globalHookThreadId.load(std::memory_order_acquire);
    if(hookTid)PostThreadMessageW(hookTid,WM_QUIT,0,0);
    if(globalMouseHookThread.joinable())globalMouseHookThread.join();
    if(engine)engine->setRmbHeldFast(false,isMouseHotkey()?RmbInputSource::AsyncPoll:RmbInputSource::LowLevelHook);
    globalPhysicalHotkeyDown.store(false,std::memory_order_release);
    globalHookReady.store(false,std::memory_order_release);
    globalHookThreadId.store(0,std::memory_order_release);
}

bool startGlobalRmbFallback() {
    {
        std::lock_guard<std::mutex> lock(globalHookInitMutex);
        globalHookInitComplete=false;
    }
    globalPhysicalHotkeyDown.store(false,std::memory_order_release);
    globalHookReady.store(false,std::memory_order_release);
    globalHookThreadId.store(0,std::memory_order_release);
    globalMouseHookThread=std::thread(globalMouseHookThreadMain);
    bool initCompleted=false;
    {
        std::unique_lock<std::mutex> lock(globalHookInitMutex);
        initCompleted=globalHookInitCv.wait_for(lock,std::chrono::milliseconds(1500),[] {return globalHookInitComplete;});
    }
    if(!initCompleted) {
        const DWORD tid=globalHookThreadId.load(std::memory_order_acquire);
        if(tid)PostThreadMessageW(tid,WM_QUIT,0,0);
    }
    if(!globalHookReady.load(std::memory_order_acquire)) {
        if(globalMouseHookThread.joinable())globalMouseHookThread.join();
        globalHookThreadId.store(0,std::memory_order_release);
        std::cout<<"[INPUT] Low-level hook unavailable; using Raw Input fallback for mouse hotkeys only."<<std::endl;
        return false;
    }
    if(isMouseHotkey())
        std::cout<<"[INPUT] LL mouse hook active for diagnostics only; Raw Input drives mouse hotkey state."
                 <<" | mode="<<(gAssistHotkey.toggle?"TOGGLE":"HOLD")<<std::endl;
    else
        std::cout<<"[INPUT] Direct atomic keyboard hotkey dispatch active; no event queue or state worker."
                 <<" | mode="<<(gAssistHotkey.toggle?"TOGGLE":"HOLD")<<std::endl;
    return true;
}

void mouseHotkeyPollerMain() {
    SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_ABOVE_NORMAL);
    HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
    if(!timer)timer=CreateWaitableTimerW(nullptr,FALSE,nullptr);
    if(timer) {
        LARGE_INTEGER due{};
        due.QuadPart=-10000; // 1 ms relative due time
        if(!SetWaitableTimer(timer,&due,1,nullptr,nullptr,FALSE)) {
            CloseHandle(timer);
            timer=nullptr;
        }
    }
    const int vk=mouseHotkeyVirtualKey();
    bool lastDown=false;
    std::array<bool,7> lastClassDown{};
    bool lastCrosshairSampleDown=false;
    bool lastTriggerHotkeyDown=false;
    const bool debugTriggerKeys=envFlagA("CSASSIST_TRIGGER_DEBUG");
    int lastCrosshairSampleVk=-1,lastCrosshairSampleModifiers=-1;
    while(!mouseHotkeyPollerStop.load(std::memory_order_acquire)) {
        if(mouseHotkeyPollerAssistEnabled.load(std::memory_order_acquire)&&isMouseHotkey()) {
            const SHORT state=vk?GetAsyncKeyState(vk):0;
            const bool down=(state&0x8000)!=0; // high bit only: current physical down state
            if(engine)engine->noteAsyncPollSample(down);
            if(down!=lastDown) {
                if(engine)engine->noteAsyncPollEdge(down);
                publishPhysicalHotkey(down,RmbInputSource::AsyncPoll);
                lastDown=down;
            }
        }
        if(engine) {
            const bool ctrl=(GetAsyncKeyState(VK_LCONTROL)&0x8000)||(GetAsyncKeyState(VK_RCONTROL)&0x8000);
            const bool shift=(GetAsyncKeyState(VK_LSHIFT)&0x8000)||(GetAsyncKeyState(VK_RSHIFT)&0x8000);
            const bool alt=(GetAsyncKeyState(VK_LMENU)&0x8000)||(GetAsyncKeyState(VK_RMENU)&0x8000);
            const int currentModifiers=(ctrl?1:0)|(shift?2:0)|(alt?4:0);
            const int sampleVk=engine->crosshairSampleHotkeyVirtualKey();
            const int sampleModifiers=engine->crosshairSampleHotkeyModifierMask();
            if(sampleVk!=lastCrosshairSampleVk||sampleModifiers!=lastCrosshairSampleModifiers) {
                lastCrosshairSampleDown=false;
                lastCrosshairSampleVk=sampleVk;
                lastCrosshairSampleModifiers=sampleModifiers;
            }
            const bool sampleComboDown=sampleVk>0&&currentModifiers==sampleModifiers&&
                (GetAsyncKeyState(sampleVk)&0x8000)!=0;
            if(sampleComboDown&&!lastCrosshairSampleDown)engine->requestCrosshairSample();
            lastCrosshairSampleDown=sampleComboDown;
            {
                const int triggerVk=triggerHotkeyVk.load(std::memory_order_relaxed);
                const int triggerMods=triggerHotkeyMods.load(std::memory_order_relaxed);
                const bool triggerCombo=triggerVk>0&&currentModifiers==triggerMods&&
                    (GetAsyncKeyState(triggerVk)&0x8000)!=0;
                if(debugTriggerKeys&&triggerVk>0) {
                    const bool rawDown=(GetAsyncKeyState(triggerVk)&0x8000)!=0;
                    if(rawDown!=triggerCombo)
                        std::cout<<"[TRIGGER-DEBUG] vk="<<triggerVk<<" mods="<<currentModifiers
                                 <<"/"<<triggerMods<<" down="<<rawDown<<std::endl;
                }
                // Press toggles the trigger on/off; holding the key repeats nothing
                // because only the down edge flips the latch.
                if(triggerCombo&&!lastTriggerHotkeyDown) {
                    const bool armedNow=!triggerArmed.load(std::memory_order_relaxed);
                    triggerArmed.store(armedNow,std::memory_order_release);
                    std::cout<<"[TOGGLE] trigger="<<(armedNow?1:0)<<std::endl;
                }
                lastTriggerHotkeyDown=triggerCombo;
            }
            if(mouseHotkeyPollerAssistEnabled.load(std::memory_order_acquire)) {
                for(size_t i=0;i<lastClassDown.size();++i) {
                    const int classVk=engine->classHotkeyVirtualKey(i);
                    const int required=engine->classHotkeyModifierMask(i);
                    const bool comboDown=classVk>0&&currentModifiers==required&&
                        (GetAsyncKeyState(classVk)&0x8000)!=0;
                    if(comboDown&&!lastClassDown[i])
                        engine->toggleClassForHotkey(classVk,required);
                    lastClassDown[i]=comboDown;
                }
            }
        }
        if(timer&&mouseHotkeyPollerStopEvent) {
            HANDLE waits[2]={mouseHotkeyPollerStopEvent,timer};
            const DWORD result=WaitForMultipleObjects(2,waits,FALSE,INFINITE);
            if(result==WAIT_OBJECT_0)break;
            if(result!=WAIT_OBJECT_0+1)Sleep(1);
        } else {
            Sleep(1);
        }
    }
    if(timer) {
        CancelWaitableTimer(timer);
        CloseHandle(timer);
    }
}
bool startMouseHotkeyPoller(bool assistControlsEnabled) {
    if(mouseHotkeyPollerThread.joinable())return false;
    mouseHotkeyPollerStop.store(false,std::memory_order_release);
    mouseHotkeyPollerAssistEnabled.store(assistControlsEnabled,std::memory_order_release);
    mouseHotkeyPollerStopEvent=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    if(!mouseHotkeyPollerStopEvent) {
        std::cerr<<"[INPUT] Could not create mouse hotkey poller stop event; Win32 error="<<GetLastError()<<std::endl;
        return false;
    }
    try {
        mouseHotkeyPollerThread=std::thread(mouseHotkeyPollerMain);
    } catch(...) {
        CloseHandle(mouseHotkeyPollerStopEvent);
        mouseHotkeyPollerStopEvent=nullptr;
        throw;
    }
    std::cout<<"[INPUT] 1 ms GetAsyncKeyState poller active"
             <<" | crosshair-sample=ON"
             <<" | assist-controls="<<(assistControlsEnabled?"ON":"OFF")
             <<(assistControlsEnabled?(std::string(" | assist-source=")+(isMouseHotkey()?"mouse":"low-level keyboard hook")):std::string{})
             <<std::endl;
    return true;
}

bool parseAssistHotkey(const std::wstring& input,AssistHotkeyConfig& out) {
    std::wstring v=lowerWide(input);
    out.label=v;out.requiredModifiers=0;out.vk=0;
    if(v==L"mouse-left")out.kind=AssistHotkeyKind::MouseLeft;
    else if(v==L"mouse-right")out.kind=AssistHotkeyKind::MouseRight;
    else if(v==L"mouse-middle")out.kind=AssistHotkeyKind::MouseMiddle;
    else if(v==L"mouse-x1")out.kind=AssistHotkeyKind::MouseX1;
    else if(v==L"mouse-x2")out.kind=AssistHotkeyKind::MouseX2;
    else if(v.rfind(L"key-",0)==0) {
        out.kind=AssistHotkeyKind::Keyboard;
        std::wstring spec=v.substr(4);
        std::vector<std::wstring> parts;
        size_t begin=0;
        while(begin<=spec.size()) {
            size_t pos=spec.find(L'+',begin);
            parts.push_back(spec.substr(begin,pos==std::wstring::npos?std::wstring::npos:pos-begin));
            if(pos==std::wstring::npos)break;
            begin=pos+1;
        }
        if(parts.empty()||parts.back().empty())return false;
        for(size_t i=0;i+1<parts.size();++i) {
            if(parts[i]==L"ctrl"||parts[i]==L"control")out.requiredModifiers|=1;
            else if(parts[i]==L"shift")out.requiredModifiers|=2;
            else if(parts[i]==L"alt")out.requiredModifiers|=4;
            else return false;
        }
        const std::wstring& key=parts.back();
        if(key==L"space")out.vk=VK_SPACE;
        else if(key==L"tab")out.vk=VK_TAB;
        else if(key==L"enter")out.vk=VK_RETURN;
        else if(key==L"shift"||key==L"leftshift")out.vk=VK_LSHIFT;
        else if(key==L"rightshift")out.vk=VK_RSHIFT;
        else if(key==L"ctrl"||key==L"leftctrl")out.vk=VK_LCONTROL;
        else if(key==L"rightctrl")out.vk=VK_RCONTROL;
        else if(key==L"alt"||key==L"leftalt")out.vk=VK_LMENU;
        else if(key==L"rightalt")out.vk=VK_RMENU;
        else if(key.size()==2&&key[0]==L'f'&&key[1]>=L'1'&&key[1]<=L'9')out.vk=VK_F1+(key[1]-L'1');
        else if(key.size()==3&&key[0]==L'f'&&key[1]==L'1'&&key[2]>=L'0'&&key[2]<=L'2')out.vk=VK_F10+(key[2]-L'0');
        else if(key.size()==1&&((key[0]>=L'a'&&key[0]<=L'z')||(key[0]>=L'0'&&key[0]<=L'9')))out.vk=static_cast<int>(key[0]);
        else return false;
    } else return false;
    return out.kind!=AssistHotkeyKind::Keyboard||out.vk!=0;
}

bool rawInputHotkeyTransition(USHORT flags,bool& down) {
    switch(gAssistHotkey.kind) {
    case AssistHotkeyKind::MouseLeft:
        if(flags&RI_MOUSE_LEFT_BUTTON_DOWN){down=true;return true;}
        if(flags&RI_MOUSE_LEFT_BUTTON_UP){down=false;return true;} break;
    case AssistHotkeyKind::MouseRight:
        if(flags&RI_MOUSE_RIGHT_BUTTON_DOWN){down=true;return true;}
        if(flags&RI_MOUSE_RIGHT_BUTTON_UP){down=false;return true;} break;
    case AssistHotkeyKind::MouseMiddle:
        if(flags&RI_MOUSE_MIDDLE_BUTTON_DOWN){down=true;return true;}
        if(flags&RI_MOUSE_MIDDLE_BUTTON_UP){down=false;return true;} break;
    case AssistHotkeyKind::MouseX1:
        if(flags&RI_MOUSE_BUTTON_4_DOWN){down=true;return true;}
        if(flags&RI_MOUSE_BUTTON_4_UP){down=false;return true;} break;
    case AssistHotkeyKind::MouseX2:
        if(flags&RI_MOUSE_BUTTON_5_DOWN){down=true;return true;}
        if(flags&RI_MOUSE_BUTTON_5_UP){down=false;return true;} break;
    case AssistHotkeyKind::Keyboard: break;
    }
    return false;
}

struct GlobalRmbFallbackGuard {
    ~GlobalRmbFallbackGuard(){stopGlobalRmbFallback();}
};

bool registerGlobalRawMouse(HWND target) {
    RAWINPUTDEVICE device{};
    device.usUsagePage=0x01; // HID_USAGE_PAGE_GENERIC
    device.usUsage=0x02;     // HID_USAGE_GENERIC_MOUSE
    device.dwFlags=RIDEV_INPUTSINK;
    device.hwndTarget=target;
    if(!RegisterRawInputDevices(&device,1,sizeof(device))) {
        const DWORD error=GetLastError();
        std::cerr<<"[INPUT] RegisterRawInputDevices failed; Win32 error="<<error<<std::endl;
        return false;
    }
    std::cout<<"[INPUT] Global Raw Input mouse sink registered (RIDEV_INPUTSINK)."
             <<" Foreground-window gate: OFF."<<std::endl;
    return true;
}
LRESULT CALLBACK WindowProc(HWND w,UINT m,WPARAM p,LPARAM l) {
    switch(m) {
    case WM_INPUT: {
        // Keep the V1.19 Raw Input path authoritative for mouse hotkeys.
        // In particular, do not gate a valid RAWMOUSE edge with GetAsyncKeyState:
        // that second state query can disagree with a queued input edge.
        if(engine)engine->noteRawInputDelivery(static_cast<UINT>(GET_RAWINPUT_CODE_WPARAM(p)));
        alignas(RAWINPUT) std::array<BYTE,sizeof(RAWINPUT)> rawData{};
        UINT bytes=static_cast<UINT>(rawData.size());
        const HRAWINPUT input=reinterpret_cast<HRAWINPUT>(l);
        const UINT copied=GetRawInputData(input,RID_INPUT,rawData.data(),&bytes,
                                           sizeof(RAWINPUTHEADER));
        if(copied==bytes && bytes>=sizeof(RAWINPUT)) {
            const auto* raw=reinterpret_cast<const RAWINPUT*>(rawData.data());
            if(raw->header.dwType==RIM_TYPEMOUSE) {
                if(engine) {
                    engine->noteRawMouseMessage();
                    engine->noteRawMouseFlags(raw->data.mouse.usButtonFlags,raw->header.hDevice);
                }
                if(engine&&isMouseHotkey()) {
                    bool down=false;
                    if(rawInputHotkeyTransition(raw->data.mouse.usButtonFlags,down)) {
                        engine->noteRawMouseButtonEdge(down);
                        // Raw Input remains diagnostic; the async-state poller is
                        // the single control source for mouse hotkeys. This avoids
                        // losing the hold/release state when a game acquires input.

                    }
                }
            }
        } else if(engine) {
            engine->noteRawInputReadError();
        }
        return DefWindowProcW(w,m,p,l);
    }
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
    case WM_TIMER:
        if((gDesktopStopEvent && WaitForSingleObject(gDesktopStopEvent,0)==WAIT_OBJECT_0)||
           (gDesktopParent && WaitForSingleObject(gDesktopParent,0)==WAIT_OBJECT_0)) {
            DestroyWindow(w);return 0;
        }
        if(engine&&engine->failed()){DestroyWindow(w);return 0;}
        if(engine)engine->title();return 0;
    case WM_DESTROY:PostQuitMessage(0);return 0;
    }
    return DefWindowProcW(w,m,p,l);
}
int wmain(int argc,wchar_t** argv) {
    try {
        SetUnhandledExceptionFilter(CrashLogger);
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        auto ms=monitors();if(ms.empty())throw std::runtime_error("No monitors detected");
        int monitor=0,roi=416,ox=0,oy=0;
        for(int i=0;i<static_cast<int>(ms.size());++i)if(ms[i].primary)monitor=i;
        bool list=false,listWindows=false,cpu=false,highPriorityDmlQueue=false,
             preferOpenVino=true,noPreview=false,captureWindow=false;
        std::wstring captureMode=L"monitor",windowProcess=L"hl.exe",windowTitle;
        int previewHz=60,ovWorkers=1,wgcBuffers=2,expectedModelSize=0,wgcMinIntervalMs=4;
        std::wstring desktopStopName;DWORD desktopParentPid=0;
        std::wstring ovQueuePriority=L"medium",ovQueueThrottle=L"medium";
        bool ovAsync=false,ovRemote=false,ovInt8=false,fixedReadOnly=false,readbackWake=false,ovNativeInput=false;
        std::wstring ovInputPrecision=L"fp32",gpuSyncPreference=L"auto",dxgiApiPreference=L"auto",asyncWakePreference=L"split",asyncPriorityPreference=L"normal";
        bool reuseGpuState=true,gpuTimestampProfile=false,ovOpProfile=false,remoteCallback=false,persistentGpuBinding=false,gpuDirectRemote=false;
        bool gpuRemoteDiagnostics=false;
        int gpuDiagEvery=120;
        bool eventDispatch=true,assistArm=false,crosshairEnable=false,makcuTest=false;
        int benchmarkFps=0;
        std::wstring outputMode=L"udp",makcuPort=L"COM5";
        std::filesystem::path puzzlePath;
        std::wstring puzzleProcess;
        uint32_t makcuBaud=0;
        unsigned makcuPidRateHz=100;
        bool physicalMotionMask=false;
        std::wstring assistHotkeyText=L"mouse-right",assistHotkeyMode=L"hold";
        std::wstring triggerHotkeyText=L"key-f6";
        bool triggerEnabledArg=false;
        int aimRadiusArg=0,triggerZonePct=35,triggerDelayArg=30,triggerHoldArg=40,triggerCooldownArg=120;
        int udpPort=46792;
        std::string udpIp="192.168.77.2";
        PidSettings pidSettings;
        std::filesystem::path modelPath=std::filesystem::absolute(argv[0]).parent_path()/L"cs1.6-26s-416-fp16.onnx";
        for(int i=1;i<argc;++i) {
            std::wstring a=argv[i];
            if(a==L"--list-monitors")list=true;
            else if(a==L"--list-windows")listWindows=true;
            else if(a==L"--capture"&&i+1<argc) {
                captureMode=lowerWide(argv[++i]);
                if(captureMode==L"window")captureWindow=true;
                else if(captureMode==L"monitor"||captureMode==L"dxgi"||captureMode==L"gdi")captureWindow=false;
                else throw std::runtime_error("--capture must be monitor, window, dxgi, or gdi");
            }
            else if(a==L"--window-process"&&i+1<argc)windowProcess=argv[++i];
            else if(a==L"--window-title"&&i+1<argc)windowTitle=argv[++i];
            else if(a==L"--monitor"&&i+1<argc)monitor=std::stoi(argv[++i]);
            else if(a==L"--roi"&&i+1<argc)roi=std::stoi(argv[++i]);
            else if(a==L"--offset-x"&&i+1<argc)ox=std::stoi(argv[++i]);
            else if(a==L"--offset-y"&&i+1<argc)oy=std::stoi(argv[++i]);
            else if(a==L"--model"&&i+1<argc)modelPath=argv[++i];
            else if(a==L"--model-size"&&i+1<argc) {
                expectedModelSize=std::stoi(argv[++i]);
                if(expectedModelSize!=256&&expectedModelSize!=320&&expectedModelSize!=416&&expectedModelSize!=512&&expectedModelSize!=640)
                    throw std::runtime_error("--model-size must be 256, 320, 416, 512, or 640");
            }
            else if(a==L"--ov-queue-priority"&&i+1<argc) {
                ovQueuePriority=lowerWide(argv[++i]);
                if(ovQueuePriority!=L"low"&&ovQueuePriority!=L"medium"&&ovQueuePriority!=L"high")
                    throw std::runtime_error("--ov-queue-priority must be low, medium, or high");
            }
            else if(a==L"--ov-queue-throttle"&&i+1<argc) {
                ovQueueThrottle=lowerWide(argv[++i]);
                if(ovQueueThrottle!=L"low"&&ovQueueThrottle!=L"medium"&&ovQueueThrottle!=L"high")
                    throw std::runtime_error("--ov-queue-throttle must be low, medium, or high");
            }
            else if(a==L"--stop-event"&&i+1<argc){desktopStopName=argv[++i];gDesktopManaged=true;}
            else if(a==L"--parent-pid"&&i+1<argc){desktopParentPid=std::stoul(argv[++i]);gDesktopManaged=true;}
            else if(a==L"--cpu")cpu=true;
            else if(a==L"--no-preview")noPreview=true;
            else if(a==L"--preview-fps"&&i+1<argc)previewHz=std::clamp(std::stoi(argv[++i]),1,240);
            else if(a==L"--wgc-buffers"&&i+1<argc) {
                wgcBuffers=std::stoi(argv[++i]);
                if(wgcBuffers<1||wgcBuffers>3)
                    throw std::runtime_error("--wgc-buffers must be 1, 2, or 3");
            }
            else if(a==L"--wgc-min-interval-ms"&&i+1<argc) {
                wgcMinIntervalMs=std::stoi(argv[++i]);
                if(wgcMinIntervalMs<1||wgcMinIntervalMs>16)
                    throw std::runtime_error("--wgc-min-interval-ms must be between 1 and 16");
            }
            else if(a==L"--dispatch"&&i+1<argc) {
                std::wstring mode=lowerWide(argv[++i]);
                if(mode==L"event")eventDispatch=true;
                else if(mode==L"poll")eventDispatch=false;
                else throw std::runtime_error("--dispatch must be event or poll");
            }
            else if(a==L"--output-mode"&&i+1<argc) {
                outputMode=lowerWide(argv[++i]);
                if(outputMode!=L"udp"&&outputMode!=L"makcu")
                    throw std::runtime_error("--output-mode must be udp or makcu");
            }
            else if(a==L"--makcu-port"&&i+1<argc)makcuPort=argv[++i];
            else if(a==L"--makcu-baud"&&i+1<argc) {
                const auto v=lowerWide(argv[++i]);
                if(v==L"auto")makcuBaud=0;
                else if(v==L"4000000")makcuBaud=4000000;
                else if(v==L"115200")makcuBaud=115200;
                else throw std::runtime_error("--makcu-baud must be auto, 4000000 or 115200");
            }
            else if(a==L"--makcu-pid-rate-hz") {
                if(i+1>=argc)throw std::runtime_error("--makcu-pid-rate-hz requires 100 or 1000");
                const std::wstring v=argv[++i];
                if(v==L"100")makcuPidRateHz=100;
                else if(v==L"1000")makcuPidRateHz=1000;
                else throw std::runtime_error("--makcu-pid-rate-hz must be 100 or 1000");
            }
            else if(a==L"--physical-motion-mask")physicalMotionMask=true;
            else if(a==L"--makcu-test")makcuTest=true;
            else if(a==L"--udp-ip"&&i+1<argc)udpIp=wideToUtf8(argv[++i]);
            else if(a==L"--udp-port"&&i+1<argc)udpPort=std::stoi(argv[++i]);
            else if(a==L"--benchmark-fps"&&i+1<argc){benchmarkFps=std::stoi(argv[++i]);if(benchmarkFps!=60&&benchmarkFps!=120&&benchmarkFps!=180)throw std::runtime_error("Benchmark FPS must be 60, 120 or 180");}
            else if(a==L"--trajectory-snapshot"&&i+1<argc)puzzlePath=argv[++i];
            else if(a==L"--trajectory-process"&&i+1<argc)puzzleProcess=argv[++i];
            else if(a==L"--assist-arm")assistArm=true;
            else if(a==L"--assist-hotkey"&&i+1<argc)assistHotkeyText=argv[++i];
        else if(a==L"--aim-radius"&&i+1<argc)aimRadiusArg=std::clamp(_wtoi(argv[++i]),0,10000);
        else if(a==L"--trigger-enabled")triggerEnabledArg=true;
        else if(a==L"--perf-log")perfLogEnabled=true;
        else if(a==L"--trigger-hotkey"&&i+1<argc)triggerHotkeyText=argv[++i];
        else if(a==L"--trigger-zone"&&i+1<argc)triggerZonePct=std::clamp(_wtoi(argv[++i]),5,100);
        else if(a==L"--trigger-delay"&&i+1<argc)triggerDelayArg=std::clamp(_wtoi(argv[++i]),0,500);
        else if(a==L"--trigger-hold"&&i+1<argc)triggerHoldArg=std::clamp(_wtoi(argv[++i]),10,500);
        else if(a==L"--trigger-cooldown"&&i+1<argc)triggerCooldownArg=std::clamp(_wtoi(argv[++i]),0,2000);
            else if(a==L"--assist-hotkey-mode"&&i+1<argc)assistHotkeyMode=lowerWide(argv[++i]);
            else if(a==L"--crosshair-enable")crosshairEnable=true;
            else if(a==L"--pid-kp-x"&&i+1<argc)pidSettings.kpX=std::stod(argv[++i]);
            else if(a==L"--pid-ki-x"&&i+1<argc)pidSettings.kiX=std::stod(argv[++i]);
            else if(a==L"--pid-kd-x"&&i+1<argc)pidSettings.kdX=std::stod(argv[++i]);
            else if(a==L"--pid-kp-y"&&i+1<argc)pidSettings.kpY=std::stod(argv[++i]);
            else if(a==L"--pid-ki-y"&&i+1<argc)pidSettings.kiY=std::stod(argv[++i]);
            else if(a==L"--pid-kd-y"&&i+1<argc)pidSettings.kdY=std::stod(argv[++i]);
            else if(a==L"--pid-deadzone"&&i+1<argc)pidSettings.deadzone=std::stod(argv[++i]);
            else if(a==L"--pid-max"&&i+1<argc)pidSettings.maxMove=std::stod(argv[++i]);
            else if(a==L"--pid-smooth"&&i+1<argc)pidSettings.smooth=std::stod(argv[++i]);
            else if(a==L"--aim-head-y"&&i+1<argc)pidSettings.classes[1].yRatio=std::stod(argv[++i]);
            else if(a==L"--aim-body-y"&&i+1<argc)pidSettings.classes[0].yRatio=std::stod(argv[++i]);
            else if(a==L"--aim-head-enabled"&&i+1<argc)pidSettings.classes[1].enabled=(std::stoi(argv[++i])!=0);
            else if(a==L"--aim-body-enabled"&&i+1<argc)pidSettings.classes[0].enabled=(std::stoi(argv[++i])!=0);
            else if(a==L"--aim-head-priority"&&i+1<argc)pidSettings.classes[1].priority=std::stoi(argv[++i]);
            else if(a==L"--aim-body-priority"&&i+1<argc)pidSettings.classes[0].priority=std::stoi(argv[++i]);
            else if(a==L"--aim-conf"&&i+1<argc)pidSettings.minConfidence=std::stod(argv[++i]);
            else if(a==L"--aim-head-x"&&i+1<argc)pidSettings.classes[1].xRatio=std::stod(argv[++i]);
            else if(a==L"--aim-body-x"&&i+1<argc)pidSettings.classes[0].xRatio=std::stod(argv[++i]);
            else if(a==L"--pid-prediction"&&i+1<argc)pidSettings.predictionEnabled=(std::stoi(argv[++i])!=0);
            else if(a==L"--pid-latency-ms"&&i+1<argc)pidSettings.latencyCompMs=std::stod(argv[++i]);
            else if(a==L"--pid-max-lead"&&i+1<argc)pidSettings.maxLeadPx=std::stod(argv[++i]);
            else if(a==L"--ov-input"&&i+1<argc) {
                ovInputPrecision=lowerWide(argv[++i]);
                if(ovInputPrecision!=L"fp32"&&ovInputPrecision!=L"fp16")
                    throw std::runtime_error("--ov-input must be fp32 or fp16");
            }
            else if(a==L"--fixed-read-only")fixedReadOnly=true;
            else if(a==L"--readback-wake")readbackWake=true;
            else if(a==L"--ov-native-input")ovNativeInput=true;
            else if(a==L"--ov-async")ovAsync=true;
            else if(a==L"--ov-remote")ovRemote=true;
            else if(a==L"--gpu-persistent-binding")persistentGpuBinding=true;
            else if(a==L"--gpu-direct-remote")gpuDirectRemote=true;
            else if(a==L"--remote-execution"&&i+1<argc){auto mode=lowerWide(argv[++i]);if(mode!=L"sync"&&mode!=L"callback")throw std::runtime_error("--remote-execution must be sync or callback");remoteCallback=mode==L"callback";}
            else if(a==L"--gpu-sync"&&i+1<argc){gpuSyncPreference=lowerWide(argv[++i]);if(gpuSyncPreference!=L"auto"&&gpuSyncPreference!=L"query"&&gpuSyncPreference!=L"fence")throw std::runtime_error("--gpu-sync must be auto, query, or fence");}
            else if(a==L"--dxgi-api"&&i+1<argc){dxgiApiPreference=lowerWide(argv[++i]);if(dxgiApiPreference!=L"auto"&&dxgiApiPreference!=L"legacy")throw std::runtime_error("--dxgi-api must be auto or legacy");}
            else if(a==L"--async-wake"&&i+1<argc){asyncWakePreference=lowerWide(argv[++i]);if(asyncWakePreference!=L"split"&&asyncWakePreference!=L"legacy")throw std::runtime_error("--async-wake must be split or legacy");}
            else if(a==L"--async-priority"&&i+1<argc){asyncPriorityPreference=lowerWide(argv[++i]);if(asyncPriorityPreference!=L"normal"&&asyncPriorityPreference!=L"above-normal")throw std::runtime_error("--async-priority must be normal or above-normal");}
            else if(a==L"--legacy-gpu-state")reuseGpuState=false;
            else if(a==L"--gpu-timestamp-profile")gpuTimestampProfile=true;
            else if(a==L"--gpu-diag")gpuRemoteDiagnostics=true;
            else if(a==L"--gpu-diag-every"&&i+1<argc){gpuDiagEvery=std::stoi(argv[++i]);if(gpuDiagEvery<1||gpuDiagEvery>100000)throw std::runtime_error("--gpu-diag-every must be 1..100000");}
            else if(a==L"--ov-op-profile")ovOpProfile=true;
            else if(a==L"--ov-int8")ovInt8=true;
            else if(a==L"--ov-requests"&&i+1<argc) {
                ovWorkers=std::stoi(argv[++i]);
                if(ovWorkers!=1&&ovWorkers!=2)
                    throw std::runtime_error("--ov-requests must be 1 or 2");
            }
            else if(a==L"--backend"&&i+1<argc) {
                std::wstring backend=argv[++i];
                if(backend==L"openvino")preferOpenVino=true;
                else if(backend==L"directml")preferOpenVino=false;
                else throw std::runtime_error("--backend must be openvino or directml");
            }
            else if(a==L"--dml-queue"&&i+1<argc) {
                std::wstring mode=argv[++i];
                if(mode==L"high")highPriorityDmlQueue=true;
                else if(mode==L"normal")highPriorityDmlQueue=false;
                else throw std::runtime_error("--dml-queue must be high or normal");
            }
            else throw std::runtime_error("Invalid command-line arguments");
        }
        // CSASSIST_CAPTURE=dxgi|gdi|monitor|window overrides --capture without
        // touching the GUI: the desktop pins capture=monitor, so this is the
        // opt-in way to benchmark or force the DXGI duplication backend.
        {
            char value[32]{};
            const DWORD length=GetEnvironmentVariableA("CSASSIST_CAPTURE",value,32);
            if(length>0&&length<32) {
                std::string raw(value,length);
                std::wstring forced;
                for(char c:raw) {
                    if(c>='A'&&c<='Z')c=static_cast<char>(c-'A'+'a');
                    forced.push_back(static_cast<wchar_t>(c));
                }
                if(forced==L"dxgi"||forced==L"gdi"||forced==L"monitor"||forced==L"window") {
                    captureMode=forced;
                    captureWindow=(forced==L"window");
                }
            }
        }
        if(!desktopStopName.empty()) {
            gDesktopStopEvent=OpenEventW(SYNCHRONIZE,FALSE,desktopStopName.c_str());
            if(!gDesktopStopEvent)throw std::runtime_error("Could not open desktop stop event");
        }
        if(desktopParentPid) {
            gDesktopParent=OpenProcess(SYNCHRONIZE,FALSE,desktopParentPid);
            if(!gDesktopParent)throw std::runtime_error("Desktop parent process is not available");
        }
        const auto appDirectory=std::filesystem::absolute(argv[0]).parent_path();
        const auto runtimeConfigPath=appDirectory/L"runtime_params.ini";
        RuntimeSettingsFile startupBase;startupBase.pid=pidSettings;
        startupBase.roi=roi;startupBase.crosshairEnabled=crosshairEnable;
        RuntimeSettingsFile startupSettings=startupBase;std::string runtimeConfigError;
        if(ovRemote)ovAsync=true; // Remote tensor uses the existing callback pipeline.
        if(gpuRemoteDiagnostics){
            if(!ovRemote||!preferOpenVino||cpu||!eventDispatch||captureMode==L"gdi"||
               ovInputPrecision!=L"fp32"||ovNativeInput||readbackWake)
                throw std::runtime_error("GPU diagnostics require --ov-remote, OpenVINO GPU, FP32 input, event dispatch and WGC/DXGI");
            fixedReadOnly=true;
            noPreview=true;
            std::cout<<"[GPU-DIAG] Deep sampled readback and same-frame HOST comparison; isolated read-only diagnostic session. Normal sessions retain lightweight PERF logs."<<std::endl;
        }
        if(ovRemote&&(!preferOpenVino||cpu||!eventDispatch||captureMode==L"gdi"||ovInputPrecision!=L"fp32"||ovNativeInput||readbackWake))
            throw std::runtime_error("GPU remote input requires OpenVINO GPU, event dispatch, FP32 input and WGC/DXGI; incompatible with native host input or experimental host readback wake");
        if(ovNativeInput&&(!fixedReadOnly||!preferOpenVino||cpu))throw std::runtime_error("Native host tensor experiment requires fixed read-only OpenVINO GPU");
        // WAKE(1): 3.1.12 accepted --readback-wake only together with
        // --fixed-read-only, and that mode forbids device output, so the desktop
        // "event-driven readback" switch aborted the core in every normal session.
        // The readback thread only replaces a 1 ms sleep with a generation-counter
        // wait (same pending-copy 250 us timeout), so the mode is valid with device
        // output armed; log it instead of failing.
        if(readbackWake)
            std::cout<<"[SCHED] Readback wake mode: event-driven readback instead of the 1 ms poll"
                     <<(fixedReadOnly?" (read-only session)":" (normal session)")<<std::endl;
        if(fixedReadOnly) {
            if(assistArm||makcuTest)throw std::runtime_error("Fixed read-only test forbids device output");
            crosshairEnable=false;
            startupSettings.crosshairEnabled=false;
            std::cout<<"[CONFIG] Fixed read-only test; live INI ignored; ROI="<<roi<<std::endl;
        } else if(loadRuntimeSettingsIni(runtimeConfigPath,startupBase,startupSettings,runtimeConfigError)) {
            pidSettings=startupSettings.pid;roi=startupSettings.roi;
            crosshairEnable=startupSettings.crosshairEnabled;
            std::cout<<"[CONFIG] Loaded live parameters from "<<runtimeConfigPath.string()<<std::endl;
        } else if(gDesktopManaged||std::filesystem::exists(runtimeConfigPath)) {
            throw std::runtime_error("Startup configuration rejected: "+runtimeConfigError);
        }
        if(benchmarkFps&&(assistArm||makcuTest))throw std::runtime_error("Benchmark must run without device output");
        if(physicalMotionMask&&(!assistArm||outputMode!=L"makcu"||fixedReadOnly||benchmarkFps||makcuTest))
            throw std::runtime_error("Physical motion mask requires explicitly armed direct MAKCU and normal session");
        std::optional<PuzzleTrajectory> puzzleData;
        if(!puzzlePath.empty()){
            if(!assistArm||outputMode!=L"makcu"||fixedReadOnly||benchmarkFps||makcuTest||puzzleProcess.empty())
                throw std::runtime_error("Trajectory requires explicitly armed MAKCU, foreground process and normal session");
            puzzleData=loadPuzzleTrajectory(puzzlePath);
        }
        aimRadiusPx.store(aimRadiusArg,std::memory_order_release);
        triggerFeatureEnabled.store(triggerEnabledArg,std::memory_order_release);
        triggerZoneRatio.store(static_cast<double>(triggerZonePct)/100.0,std::memory_order_release);
        triggerDelayMs.store(triggerDelayArg,std::memory_order_release);
        triggerHoldMs.store(triggerHoldArg,std::memory_order_release);
        triggerCooldownMs.store(triggerCooldownArg,std::memory_order_release);
        {
            // The desktop captures the key in a box and writes the same text the
            // class hotkeys use ("F6", "CTRL+F8"), so accept that spelling too.
            std::wstring text=triggerHotkeyText;
            while(!text.empty()&&(text.front()==L' '||text.front()==L'\t'))text.erase(text.begin());
            while(!text.empty()&&(text.back()==L' '||text.back()==L'\t'))text.pop_back();
            AssistHotkeyConfig triggerKey{};
            bool parsed=!text.empty()&&parseAssistHotkey(text,triggerKey);
            if(!parsed&&!text.empty()&&text.rfind(L"key-",0)!=0)
                parsed=parseAssistHotkey(std::wstring(L"key-")+text,triggerKey);
            if(text.empty()) {
                triggerHotkeyVk.store(0,std::memory_order_release);
                triggerHotkeyMods.store(0,std::memory_order_release);
                std::cout<<"[TRIGGER] hotkey unbound; the trigger stays off until a key is set"
                         <<std::endl;
            } else if(!parsed||triggerKey.kind!=AssistHotkeyKind::Keyboard) {
                throw std::runtime_error(
                    "Invalid --trigger-hotkey. Use a keyboard key such as F6, G or CTRL+F8.");
            } else {
                triggerHotkeyVk.store(triggerKey.vk,std::memory_order_release);
                triggerHotkeyMods.store(triggerKey.requiredModifiers,std::memory_order_release);
            }
        }
        std::cout<<"[TRIGGER] aim-radius="<<aimRadiusArg<<"px | toggle hotkey vk=0x"<<std::hex
                 <<triggerHotkeyVk.load()<<std::dec<<" mods="<<triggerHotkeyMods.load()
                 <<" | zone="<<triggerZonePct<<"% | enabled="<<(triggerEnabledArg?1:0)<<std::endl;
        if(!parseAssistHotkey(assistHotkeyText,gAssistHotkey))
            throw std::runtime_error("Invalid --assist-hotkey. Use mouse-left/right/middle/x1/x2 or key-f1..f12/space/shift/ctrl/alt/a..z/0..9.");
        startupSettings.deviceOutputHotkey={};
        if(gAssistHotkey.kind==AssistHotkeyKind::Keyboard) {
            startupSettings.deviceOutputHotkey={gAssistHotkey.vk,gAssistHotkey.requiredModifiers};
            if(startupSettings.crosshairSampleHotkey.virtualKey==gAssistHotkey.vk)
                throw std::runtime_error("Crosshair sample hotkey uses the same main key as the device-output hotkey");
            for(size_t i=0;i<startupSettings.classHotkeys.size();++i) {
                const auto& key=startupSettings.classHotkeys[i];
                if(key.virtualKey==gAssistHotkey.vk)
                    throw std::runtime_error("Class "+std::to_string(i)+" hotkey uses the same main key as the device-output hotkey");
            }
        }
        if(assistHotkeyMode==L"hold")gAssistHotkey.toggle=false;
        else if(assistHotkeyMode==L"toggle")gAssistHotkey.toggle=true;
        else throw std::runtime_error("--assist-hotkey-mode must be hold or toggle");
        if(makcuTest) {
            MakcuSerialSender test(wideToUtf8(makcuPort),makcuBaud);
            std::cout<<"[MAKCU TEST] Device identity verified; COM="<<wideToUtf8(makcuPort)
                     <<" baud="<<test.baud()
                     <<". No mouse movement was sent."<<std::endl;
            return 0;
        }
        for(size_t i=0;i<ms.size();++i)
            std::wcout<<i<<L": "<<ms[i].name<<L" "<<ms[i].r.right-ms[i].r.left<<L"x"
                <<ms[i].r.bottom-ms[i].r.top<<(ms[i].primary?L" [primary]":L"")<<L"\n";
        if(list)return 0;
        if(listWindows) {
            printTopLevelWindows();
            return 0;
        }
        if(monitor<0||monitor>=static_cast<int>(ms.size()))
            throw std::runtime_error("Bad monitor index");

        HWND targetWindow=nullptr;
        std::wstring targetTitle,targetProcess;
        Monitor captureMonitor=ms[monitor];
        if(captureWindow) {
            auto candidates=enumerateTopLevelWindows();
            const auto wantedProcess=lowerWide(windowProcess);
            const auto wantedTitle=lowerWide(windowTitle);
            auto found=std::find_if(candidates.begin(),candidates.end(),[&](const WindowCandidate& w) {
                const bool processMatches=lowerWide(w.process)==wantedProcess;
                const bool titleMatches=wantedTitle.empty()||
                    lowerWide(w.title).find(wantedTitle)!=std::wstring::npos;
                return processMatches&&titleMatches;
            });
            if(found==candidates.end()) {
                std::wcerr<<L"[WGC] Could not find a visible window for process "
                    <<windowProcess<<L". Available windows:\n";
                printTopLevelWindows();
                throw std::runtime_error(
                    "Game window not found. Run CS 1.6 first; use --list-windows to check its process name.");
            }
            targetWindow=found->hwnd;
            targetTitle=found->title;
            targetProcess=found->process;
            const HMONITOR targetMonitor=MonitorFromWindow(targetWindow,MONITOR_DEFAULTTONEAREST);
            const auto monitorIt=std::find_if(ms.begin(),ms.end(),
                [&](const Monitor& m){return m.h==targetMonitor;});
            if(monitorIt==ms.end())
                throw std::runtime_error("Could not identify the monitor containing the game window.");
            captureMonitor=*monitorIt;
            std::wcout<<L"[WGC] Selected largest matching game window: "
                <<targetProcess<<L" | "<<targetTitle<<L"\n";
        }
        const wchar_t* cls=L"WGCMonitorROIWindow";
        WNDCLASSW wc{};wc.lpfnWndProc=WindowProc;wc.hInstance=GetModuleHandleW(nullptr);
        wc.lpszClassName=cls;wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
        if(!RegisterClassW(&wc))throw std::runtime_error("RegisterClassW failed");
        HWND window=CreateWindowW(cls,L"CSAssist Capture ROI",
            WS_OVERLAPPEDWINDOW|(noPreview?0:WS_VISIBLE),
            ms[monitor].r.left+20,ms[monitor].r.top+20,760,620,
            nullptr,nullptr,wc.hInstance,nullptr);
        if(!window)throw std::runtime_error("CreateWindowW failed");
        if(!noPreview) {
            // Prevent the monitor capture feed from capturing its own preview.
            // This is supported on Windows 10 2004+ for an owned top-level HWND.
            if(SetWindowDisplayAffinity(window,WDA_EXCLUDEFROMCAPTURE))
                std::cout<<"[PREVIEW] Requested exclusion of own preview window from capture."<<std::endl;
            else
                std::cout<<"[PREVIEW] Display affinity unavailable; continuing normally."<<std::endl;
        } else {
            std::cout<<"[PREVIEW] Hidden (benchmark mode). Close the console to exit."<<std::endl;
        }
        Engine e(roi,ox,oy,!noPreview,previewHz,wgcBuffers,eventDispatch,wgcMinIntervalMs);engine=&e;
        e.setBenchmarkFps(benchmarkFps);
        e.setReadbackWakeMode(readbackWake);
        e.setGpuCaptureOptions(wideToUtf8(gpuSyncPreference),dxgiApiPreference==L"auto");
        e.setAsyncScheduling(asyncWakePreference==L"split",asyncPriorityPreference==L"above-normal");
        e.setGpuDiagnostics(reuseGpuState,gpuTimestampProfile,ovOpProfile);
        e.setRemoteExecution(remoteCallback);
        e.setPersistentGpuBinding(persistentGpuBinding);
        e.setDirectGpuRemote(gpuDirectRemote);
        e.setGpuRemoteDiagnostics(gpuRemoteDiagnostics,gpuDiagEvery);
        const auto crosshairConfigPath=std::filesystem::absolute(argv[0]).parent_path()/L"crosshair_hsv.dat";
        e.configureRuntimeDefaults(startupSettings);
        e.configureCrosshair(crosshairConfigPath,crosshairEnable);
        GlobalRmbFallbackGuard rmbFallbackGuard;
        if(assistArm) {
            if(outputMode==L"makcu")
                e.configureMakcu(wideToUtf8(makcuPort),makcuBaud,pidSettings,makcuPidRateHz,physicalMotionMask);
            else
                e.configureUdp(udpIp,udpPort,pidSettings);
            const bool hookReady=startGlobalRmbFallback();
            if(!hookReady && !isMouseHotkey())
                throw std::runtime_error("Global keyboard hook unavailable; keyboard hotkeys cannot fall back to Raw Input.");
            if(isMouseHotkey()) {
                const bool rawReady=registerGlobalRawMouse(window);
                if(!rawReady)
                    std::cerr<<"[INPUT] Raw Input registration unavailable; continuing with async-state poller and LLHOOK diagnostics."<<std::endl;
            }
            if(isMouseHotkey()) {
                if(hookReady)std::cout<<"[INPUT] Mouse assist control=ASYNC_POLL; class toggles use the same 1 ms poller."<<std::endl;
                else std::cout<<"[INPUT] Mouse assist control=ASYNC_POLL; LLHOOK diagnostics unavailable; class toggles remain polled."<<std::endl;
            } else {
                std::cout<<"[INPUT] Keyboard assist control=LLHOOK; class toggles use the 1 ms poller."<<std::endl;
            }
        }
        // Keep the configurable crosshair sampler available even when device output is disarmed.
        // The poller also follows live crosshair-hotkey changes from runtime_params.ini.
        if(!fixedReadOnly&&!startMouseHotkeyPoller(assistArm))
            throw std::runtime_error("Could not start the global hotkey poller.");
        e.start(window,captureMonitor,targetWindow,captureWindow,captureMode,targetTitle,targetProcess,
            modelPath,cpu,highPriorityDmlQueue,preferOpenVino,ovWorkers,
            expectedModelSize,wideToUtf8(ovQueuePriority),wideToUtf8(ovQueueThrottle),ovAsync,ovRemote,ovInt8,wideToUtf8(ovInputPrecision),ovNativeInput);
        if(puzzleData)e.startPuzzle(std::move(*puzzleData),puzzlePath,puzzleProcess);
        if(!fixedReadOnly)e.activateRuntimeConfigWatcher(runtimeConfigPath);
        std::cout<<"[V3.1.10] WGC / DXGI / GDI capture; selectable GPU remote input, fence/SRV optimization; default cap=0 (unpaced)"
            <<" | Hotkey="<<wideToUtf8(gAssistHotkey.label)
            <<" | HotkeyMode="<<(gAssistHotkey.toggle?"TOGGLE":"HOLD")
            <<" | Crosshair="<<(crosshairEnable?"ON":"OFF")
            <<" | Dispatch="<<(eventDispatch?"EVENT":"POLL-180Hz")
            <<" | WGC buffers="<<wgcBuffers
            <<" | OpenVINO requests="<<ovWorkers
            <<" | Global hotkey tracking="<<(assistArm?"ARMED":"DISABLED")
            <<" | Output="<<(assistArm?(outputMode==L"makcu"?"MAKCU SERIAL":"UDP"):"DISABLED")<<std::endl;
        SetTimer(window,1,350,nullptr);
        MSG msg{};
        while(GetMessageW(&msg,nullptr,0,0)>0){TranslateMessage(&msg);DispatchMessageW(&msg);}
        KillTimer(window,1);stopGlobalRmbFallback();e.stop();const bool failed=e.failed();engine=nullptr;
        if(gDesktopStopEvent){CloseHandle(gDesktopStopEvent);gDesktopStopEvent=nullptr;}
        if(gDesktopParent){CloseHandle(gDesktopParent);gDesktopParent=nullptr;}
        return failed?3:0;
    }catch(winrt::hresult_error const& e){
        writeCoreErrorLog(std::string("fatal winrt: ")+wideToUtf8(e.message().c_str()));
        if(gDesktopManaged)std::cerr<<"[ERROR] "<<wideToUtf8(e.message().c_str())<<std::endl;
        else MessageBoxW(nullptr,e.message().c_str(),L"CSAssist capture error",MB_OK|MB_ICONERROR);
        return 2;
    }catch(std::exception const& e){
        writeCoreErrorLog(std::string("fatal: ")+e.what());
        if(gDesktopManaged)std::cerr<<"[ERROR] "<<e.what()<<std::endl;
        else MessageBoxA(nullptr,e.what(),"CSAssist capture error",MB_OK|MB_ICONERROR);
        return 1;
    }
}
