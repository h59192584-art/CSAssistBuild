#pragma once
#include "output_cancel_gate.h"
#include "physical_motion_mask.h"
#include "serial_write_all.h"
#include "makcu_text_protocol.h"
#include <optional>
#include <string_view>
#include <vector>
#include <initializer_list>
#include <iostream>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef _WIN32
#include <windows.h>
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <stdexcept>
#include <thread>
#include "latency_stats.h"
#include "motion_fusion.h"

struct WrittenMoveRecord { std::chrono::steady_clock::time_point at; int dx,dy; };
#ifdef _WIN32
class MakcuSerialSender {
    HANDLE port_=INVALID_HANDLE_VALUE;
    std::wstring portName_;
    uint32_t baud_=0;
    const unsigned pidRateHz_;
    const bool maskEnabled_;
    PhysicalMotionGate maskGate_;
    std::atomic<bool> maskShuttingDown_{false};
    bool maskActive_=false,maskChordWasBoth_=false;
    HWND maskChordWindow_=nullptr;
    PhysicalMaskLease maskLease_;
    bool maskAutoreleaseSupported_=false;
    static constexpr uint32_t maskLeaseMs_=static_cast<uint32_t>(PhysicalMaskLease::duration.count());
    std::string firmware_="unknown";
    std::thread worker_;
    std::mutex mtx_;
#ifdef CSASSIST_V3_CONTROL
    std::mutex writtenMovesMtx_;
    std::deque<WrittenMoveRecord> writtenMoves_;
#endif
    std::condition_variable cv_;
    bool stopping_=false;
    bool pending_=false;
    int pendingX_=0,pendingY_=0;
    std::chrono::steady_clock::time_point pendingAt_{};
    std::chrono::steady_clock::time_point pendingOldestFrameAt_{};
    std::chrono::steady_clock::time_point pendingNewestFrameAt_{};
    RollingLatencyStats timingStats_;
    std::atomic<double> dispatchLatencyEmaMs_{0.0};
    std::atomic<bool> failed_{false};
    OutputCancelGate outputGate_;
    uint64_t pendingGeneration_=0; // protected by mtx_
    struct PuzzleMove { int x,y; uint64_t generation; std::chrono::steady_clock::time_point queued; };
    static constexpr size_t PuzzleQueueCapacity=4096;
    std::deque<PuzzleMove> puzzleQueue_;
    std::atomic<bool> puzzleArmed_{false};
    std::atomic<uint64_t> puzzleGeneration_{0};
    std::atomic<uint64_t> puzzleAccepted_{0},puzzleWritten_{0},puzzleCancelled_{0};
    std::atomic<uint64_t> puzzleQueueDepth_{0},puzzleMaxQueueDepth_{0};
    std::atomic<uint64_t> puzzleBackpressure_{0},puzzleLateWrites_{0};
    std::atomic<double> puzzleQueueWaitEmaMs_{0.0};
    bool puzzleValid(uint64_t gen) const {
        return puzzleArmed_.load(std::memory_order_acquire)&&
            gen==puzzleGeneration_.load(std::memory_order_acquire)&&
            (GetAsyncKeyState(VK_LBUTTON)&0x8000)&&(GetAsyncKeyState(VK_RBUTTON)&0x8000)&&
            !(GetAsyncKeyState(VK_ESCAPE)&0x8000);
    }
    std::atomic<uint64_t> accepted_{0},written_{0},expired_{0},cancelled_{0},writeErrors_{0};

    static std::wstring widen(const std::string& s) {
        if(s.empty()) return {};
        const int n=MultiByteToWideChar(CP_UTF8,0,s.data(),(int)s.size(),nullptr,0);
        if(n<=0) return std::wstring(s.begin(),s.end());
        std::wstring out(n,L'\0');
        MultiByteToWideChar(CP_UTF8,0,s.data(),(int)s.size(),out.data(),n);
        return out;
    }
    static std::wstring devicePath(const std::wstring& name) {
        if(name.rfind(L"\\\\.\\",0)==0) return name;
        return L"\\\\.\\"+name;
    }
    bool openAt(uint32_t baud) {
        if(port_!=INVALID_HANDLE_VALUE) { CloseHandle(port_); port_=INVALID_HANDLE_VALUE; }
        port_=CreateFileW(devicePath(portName_).c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,
                          OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(port_==INVALID_HANDLE_VALUE) {
            const DWORD error=GetLastError();
            std::wcerr<<L"[MAKCU SERIAL] CreateFile failed port="<<portName_
                     <<L" baud="<<baud<<L" win32="<<error<<std::endl;
            return false;
        }
        const auto fail=[&](const wchar_t* stage) {
            const DWORD error=GetLastError();
            std::wcerr<<L"[MAKCU SERIAL] "<<stage<<L" failed port="<<portName_
                     <<L" baud="<<baud<<L" win32="<<error<<std::endl;
            CloseHandle(port_);port_=INVALID_HANDLE_VALUE;
            return false;
        };
        if(!SetupComm(port_,4096,4096)){
            const DWORD error=GetLastError();
            std::wcerr<<L"[MAKCU SERIAL] SetupComm warning port="<<portName_
                     <<L" win32="<<error<<std::endl;
        }
        DCB dcb{}; dcb.DCBlength=sizeof(dcb);
        if(!GetCommState(port_,&dcb))return fail(L"GetCommState");
        dcb.BaudRate=baud; dcb.ByteSize=8; dcb.Parity=NOPARITY; dcb.StopBits=ONESTOPBIT;
        dcb.fBinary=TRUE; dcb.fParity=FALSE;
        dcb.fOutxCtsFlow=FALSE; dcb.fOutxDsrFlow=FALSE; dcb.fDtrControl=DTR_CONTROL_DISABLE;
        dcb.fDsrSensitivity=FALSE; dcb.fTXContinueOnXoff=TRUE;
        dcb.fOutX=FALSE; dcb.fInX=FALSE; dcb.fErrorChar=FALSE; dcb.fNull=FALSE;
        dcb.fRtsControl=RTS_CONTROL_DISABLE; dcb.fAbortOnError=FALSE;
        if(!SetCommState(port_,&dcb))return fail(L"SetCommState");
        COMMTIMEOUTS t{};
        t.ReadIntervalTimeout=20; t.ReadTotalTimeoutMultiplier=0; t.ReadTotalTimeoutConstant=maskEnabled_?20:40;
        t.WriteTotalTimeoutMultiplier=0; t.WriteTotalTimeoutConstant=maskEnabled_?40:150;
        if(!SetCommTimeouts(port_,&t))return fail(L"SetCommTimeouts");
        if(!PurgeComm(port_,PURGE_RXCLEAR|PURGE_TXCLEAR|PURGE_RXABORT|PURGE_TXABORT)){
            const DWORD error=GetLastError();
            std::wcerr<<L"[MAKCU SERIAL] PurgeComm warning port="<<portName_
                     <<L" win32="<<error<<std::endl;
        }
        baud_=baud;
        std::wcerr<<L"[MAKCU SERIAL] opened port="<<portName_<<L" baud="<<baud_<<std::endl;
        return true;
    }
    bool writeAll(const char* data,DWORD length) {
        if(port_==INVALID_HANDLE_VALUE) return false;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(maskEnabled_?40:150);
        return completeSerialWrite(data,length,[&](const char* part,std::size_t remaining,std::size_t& written){
            if(std::chrono::steady_clock::now()>=deadline)return false;
            DWORD sent=0;
            const bool ok=WriteFile(port_,part,static_cast<DWORD>(remaining),&sent,nullptr)!=FALSE;
            written=sent;
            return ok;
        });
    }
    // Text protocol is used for mask control and queries. Each query consumes its
    // complete prompt before another command is sent, so echoed text can never be
    // mistaken for a DE AD binary response.
    // Read a whole serial transaction. Do not return on the first prompt:
    // firmware/USB serial may deliver several prompt fragments in one RX burst.
    // Wait for a quiet tail so the next command cannot inherit stale replies.
    bool readTextResponse(std::string& response,DWORD timeoutMs,DWORD quietMs=20,bool requirePrompt=true) {
        response.clear();
        const auto started=std::chrono::steady_clock::now();
        auto lastByte=started;
        bool sawPrompt=false;
        const auto deadline=started+std::chrono::milliseconds(timeoutMs);
        while(std::chrono::steady_clock::now()<deadline) {
            char buffer[128]{};
            DWORD got=0;
            if(!ReadFile(port_,buffer,sizeof(buffer),&got,nullptr)) {
                const DWORD error=GetLastError();
                std::wcerr<<L"[MAKCU TEXT] ReadFile failed port="<<portName_
                         <<L" baud="<<baud_<<L" win32="<<error<<std::endl;
                return false;
            }
            if(got) {
                response.append(buffer,buffer+got);
                lastByte=std::chrono::steady_clock::now();
                sawPrompt=sawPrompt||MakcuTextProtocol::hasPrompt(response);
            } else {
                const auto now=std::chrono::steady_clock::now();
                const bool quiet=now-lastByte>=std::chrono::milliseconds(quietMs);
                if(quiet&&(!requirePrompt||sawPrompt))return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        return !requirePrompt || sawPrompt;
    }
    bool writeTextCommand(std::string_view command) {
        std::string line(command);
        line+="\r\n";
        return writeAll(line.data(),static_cast<DWORD>(line.size()));
    }
    // Setters are silent when echo is disabled and return an echoed ACK/prompt
    // when echo is enabled. Drain after each single command or after a whole
    // mask-command batch so replies cannot leak into the next query.
    bool drainTextResponses(std::string_view context) {
        std::string response;
        if(!readTextResponse(response,180,20,false))return false;
        if(response.find("ERR")!=std::string::npos||response.find("ERROR")!=std::string::npos) {
            std::cerr<<"[MAKCU TEXT] command rejected context="<<context
                     <<" response="<<response<<std::endl;
            return false;
        }
        return true;
    }
    bool sendTextCommand(std::string_view command) {
        if(!writeTextCommand(command)) {
            std::cerr<<"[MAKCU TEXT] command write failed command="<<command
                     <<" baud="<<baud_<<std::endl;
            return false;
        }
        return drainTextResponses(command);
    }
    std::optional<int> queryTextScalar(std::string_view command) {
        if(!writeTextCommand(command)) {
            std::cerr<<"[MAKCU TEXT] query write failed command="<<command
                     <<" baud="<<baud_<<std::endl;
            return std::nullopt;
        }
        std::string response;
        if(!readTextResponse(response,600,20,true)) {
            std::cerr<<"[MAKCU TEXT] query prompt timeout command="<<command
                     <<" baud="<<baud_<<" bytes="<<response.size()
                     <<" response="<<response<<std::endl;
            return std::nullopt;
        }
        const auto value=MakcuTextProtocol::parseScalarReply(response);
        if(!value) {
            std::cerr<<"[MAKCU TEXT] query returned no scalar command="<<command
                     <<" response="<<response<<std::endl;
        }
        return value;
    }
    bool initializeTextSession(bool requireMaskCommands) {
        const auto echo=queryTextScalar("km.echo()");
        if(!echo||(*echo!=0&&*echo!=1))return false;
        if(*echo!=0) {
            if(!sendTextCommand("km.echo(0)"))return false;
        }
        const auto echoAfter=queryTextScalar("km.echo()");
        if(!echoAfter||*echoAfter!=0) {
            std::cerr<<"[MAKCU TEXT] unable to disable and verify command echo"<<std::endl;
            return false;
        }
        if(requireMaskCommands) {
            const auto x=queryTextScalar("km.lock_mx()");
            const auto y=queryTextScalar("km.lock_my()");
            if(!x||!y||(*x!=0&&*x!=1)||(*y!=0&&*y!=1)) {
                std::cerr<<"[INPUT MASK] axis lock text commands are unavailable"<<std::endl;
                return false;
            }
        }
        std::cout<<"[MAKCU TEXT] command channel ready; identity string not required"<<std::endl;
        return true;
    }
    static std::string hexBytes(const unsigned char* data,std::size_t length) {
        std::string out;
        char byte[4]{};
        for(std::size_t i=0;i<length;++i){
            std::snprintf(byte,sizeof(byte),"%02X ",static_cast<unsigned>(data[i]));
            out+=byte;
        }
        return out;
    }
    bool writeMask(bool enabled) {
        static constexpr std::string_view moveOn="km.move_mask(1,1,1,1)";
        static constexpr std::string_view moveOff="km.move_mask(0,0,0,0)";
        static constexpr std::string_view lockXOn="km.lock_mx(1)";
        static constexpr std::string_view lockYOn="km.lock_my(1)";
        static constexpr std::string_view lockXOff="km.lock_mx(0)";
        static constexpr std::string_view lockYOff="km.lock_my(0)";
        const auto started=std::chrono::steady_clock::now();
        const auto moveCommand=enabled?moveOn:moveOff;
        const auto xCommand=enabled?lockXOn:lockXOff;
        const auto yCommand=enabled?lockYOn:lockYOff;
        // Send all three mask setters back-to-back, then drain their combined
        // ACK/prompt tail once. This avoids both stale replies and a 20 ms pause
        // between each axis update on the 115200-baud path.
        const bool moveSent=writeTextCommand(moveCommand);
        const bool xSent=writeTextCommand(xCommand);
        const bool ySent=writeTextCommand(yCommand);
        const bool drained=drainTextResponses("physical XY mask transition");
        if(!moveSent||!xSent||!ySent||!drained) {
            std::cerr<<"[INPUT MASK] physical XY lock write failed; attempting immediate release"<<std::endl;
            if(enabled){
                (void)writeTextCommand(lockXOff);(void)writeTextCommand(lockYOff);(void)writeTextCommand(moveOff);
                (void)drainTextResponses("physical XY fail-safe release");
            }
            return false;
        }
        const auto x=queryTextScalar("km.lock_mx()");
        const auto y=queryTextScalar("km.lock_my()");
        const int expected=enabled?1:0;
        if(!x||!y||*x!=expected||*y!=expected) {
            std::cerr<<"[INPUT MASK] axis lock readback mismatch expected="<<expected
                     <<" x="<<(x?std::to_string(*x):"unavailable")
                     <<" y="<<(y?std::to_string(*y):"unavailable")<<std::endl;
            if(enabled){
                (void)writeTextCommand(lockXOff);(void)writeTextCommand(lockYOff);(void)writeTextCommand(moveOff);
                (void)drainTextResponses("physical XY readback-failure release");
            }
            return false;
        }
        maskActive_=enabled;
        if(maskAutoreleaseSupported_)maskLease_.renewed(started);
        std::cout<<"[INPUT MASK] physical XY "<<(enabled?"masked":"released")
                 <<" (text command readback confirmed)"<<std::endl;
        return true;
    }
    bool setupPhysicalMask() {
        // Start from a verified clear state. The binary 0x6e command is NOT a
        // physical-mask lease on older firmware; it is km.autorelease for
        // injected mouse buttons. API v2 (V4.131+) additionally clears locks.
        if(!writeMask(false)&&!writeMask(false))return false;
        const auto apiVersion=queryTextScalar("km.api_version()");
        if(apiVersion&&*apiVersion>=2) {
            if(!sendTextCommand("km.autorelease("+std::to_string(maskLeaseMs_)+")"))return false;
            const auto timeout=queryTextScalar("km.autorelease()");
            if(!timeout||*timeout!=static_cast<int>(maskLeaseMs_)) {
                std::cerr<<"[INPUT MASK] API v2 autorelease configuration could not be verified"<<std::endl;
                return false;
            }
            maskAutoreleaseSupported_=true;
            maskLease_.renewed(std::chrono::steady_clock::now());
            std::cout<<"[INPUT MASK] firmware API v2 auto-release enabled ("<<maskLeaseMs_<<" ms)"<<std::endl;
        } else {
            std::cerr<<"[INPUT MASK] firmware API v1/unknown: direct XY locks are supported, "
                     <<"but firmware auto-clear on process crash is unavailable; orderly shutdown releases the locks"
                     <<std::endl;
        }
        return true;
    }
    bool desiredMask(std::chrono::steady_clock::time_point now) {
        const bool both=(GetAsyncKeyState(VK_LBUTTON)&0x8000)&&(GetAsyncKeyState(VK_RBUTTON)&0x8000);
        HWND fg=GetForegroundWindow();
        if(both&&!maskChordWasBoth_)maskChordWindow_=fg;
        maskChordWasBoth_=both;
        const bool emergency=(GetAsyncKeyState(VK_ESCAPE)&0x8000)!=0;
        return maskGate_.desired(now,!maskShuttingDown_.load(std::memory_order_acquire)&&OutputCancelGate::armed(outputGate_.token()),both,emergency,!fg||fg!=maskChordWindow_);
    }
    bool serviceMask() {
        auto now=std::chrono::steady_clock::now();
        const bool desired=desiredMask(now);
        if(maskActive_&&maskAutoreleaseSupported_&&maskLease_.expired(now)) {
            std::cerr<<"[INPUT MASK] firmware auto-release deadline exceeded; attempting XY unlock"<<std::endl;
            (void)writeMask(false);
            return false;
        }
        if(desired!=maskActive_&&!writeMask(desired))return false;
        now=std::chrono::steady_clock::now();
        if(maskActive_&&maskAutoreleaseSupported_&&maskLease_.expired(now)) {
            std::cerr<<"[INPUT MASK] lease expired during mask transition; attempting XY unlock"<<std::endl;
            (void)writeMask(false);
            return false;
        }
        if(maskActive_&&maskAutoreleaseSupported_&&maskLease_.heartbeatDue(now)) {
            // Official V4 semantics: heartbeat is silent on success with echo
            // disabled. Do not block the high-rate move worker waiting for a
            // response that the firmware does not send.
            if(!writeTextCommand("km.heartbeat()")) {
                std::cerr<<"[INPUT MASK] heartbeat write failed; attempting XY unlock"<<std::endl;
                (void)writeMask(false);
                return false;
            }
            maskLease_.renewed(std::chrono::steady_clock::now());
        }
        return true;
    }
    bool maskReadyToWrite() {
        if(!maskEnabled_)return true;
        const auto now=std::chrono::steady_clock::now();
        if(!maskActive_||!desiredMask(now))return false;
        return !maskAutoreleaseSupported_||!maskLease_.expired(now);
    }
    // Worker owns all mask transitions. Drop both lanes across mask transitions
    // so an older batch cannot survive a release and replay on the next chord.
    void discardMaskedMoves(bool havePid,bool havePuzzle){
        if(havePid)cancelled_.fetch_add(1,std::memory_order_relaxed);
        if(havePuzzle)puzzleCancelled_.fetch_add(1,std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lock(mtx_);
            if(pending_)cancelled_.fetch_add(1,std::memory_order_relaxed);
            pending_=false;pendingX_=pendingY_=0;
            pendingAt_={};pendingOldestFrameAt_={};pendingNewestFrameAt_={};
            puzzleCancelled_.fetch_add(puzzleQueue_.size(),std::memory_order_relaxed);
            puzzleQueue_.clear();
            puzzleQueueDepth_.store(0,std::memory_order_relaxed);
        }
        cv_.notify_all();
    }
    void finishMask() {
        if(!writeMask(false)&&!writeMask(false)) {
            std::cerr<<"[INPUT MASK] XY unlock unconfirmed after retry; "
                     <<(maskAutoreleaseSupported_?"firmware API v2 auto-release remains enabled":"firmware has no mask auto-release")
                     <<std::endl;
            return;
        }
        if(maskAutoreleaseSupported_) {
            if(!sendTextCommand("km.autorelease(0)"))
                std::cerr<<"[INPUT MASK] could not disable firmware auto-release after verified XY unlock"<<std::endl;
            maskAutoreleaseSupported_=false;
        }
    }
    std::string queryVersion() {
        PurgeComm(port_,PURGE_RXCLEAR|PURGE_TXCLEAR);
        static constexpr char query[]="km.version()\r\n";
        if(!writeAll(query,(DWORD)(sizeof(query)-1))){
            const DWORD error=GetLastError();
            std::wcerr<<L"[MAKCU SERIAL] version query write failed port="<<portName_
                     <<L" baud="<<baud_<<L" win32="<<error<<std::endl;
            return {};
        }
        std::string response; response.reserve(128);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(600);
        while(std::chrono::steady_clock::now()<deadline && response.size()<512) {
            char buf[128]{}; DWORD got=0;
            if(!ReadFile(port_,buf,sizeof(buf),&got,nullptr)){
                const DWORD error=GetLastError();
                std::wcerr<<L"[MAKCU SERIAL] version query ReadFile failed port="<<portName_
                         <<L" baud="<<baud_<<L" win32="<<error<<std::endl;
                break;
            }
            if(got) {
                response.append(buf,buf+got);
                if(response.find(">>>")!=std::string::npos) break;
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        if(response.empty()){
            std::wcerr<<L"[MAKCU SERIAL] version query received no bytes port="<<portName_
                     <<L" baud="<<baud_<<std::endl;
        }else{
            std::cerr<<"[MAKCU SERIAL] version response bytes="<<response.size()
                     <<" hex="<<hexBytes(reinterpret_cast<const unsigned char*>(response.data()),response.size())
                     <<std::endl;
        }
        return response;
    }
    static bool looksLikeMakcu(const std::string& s) {
        if(s.find("km.MAKCU")!=std::string::npos || s.find("MAKCU")!=std::string::npos) return true;
        // Legacy AIO builds can report V3.x / V27 / V29 after echoing the query.
        if(s.find("V3.")!=std::string::npos || s.find("V27")!=std::string::npos ||
           s.find("V29")!=std::string::npos) return true;
        return false;
    }
    void workerMain() {
        BalancedMotionScheduler fusion;
        FixedOutputRate pidRate(pidRateHz_);
        for(;;) {
            int px=0,py=0;
            bool havePid=false,havePuzzle=false;
            uint64_t generation=0,puzzleGen=0;
            std::chrono::steady_clock::time_point queuedAt{},oldestFrameAt{},newestFrameAt{};
            {
                std::unique_lock<std::mutex> lock(mtx_);
                // Sleep until a pending source is eligible. No spin and no catch-up burst.
                if(maskEnabled_){
                    cv_.wait_for(lock,std::chrono::milliseconds(2),[&]{return stopping_||!puzzleQueue_.empty()||(pending_&&pidRate.ready(std::chrono::steady_clock::now()));});
                }else for(;;) {
                    cv_.wait(lock,[&]{return stopping_||pending_||!puzzleQueue_.empty();});
                    if(stopping_||!puzzleQueue_.empty()||pidRate.ready(std::chrono::steady_clock::now()))break;
                    cv_.wait_until(lock,pidRate.nextAllowed(),[&]{return stopping_||!pending_||!puzzleQueue_.empty();});
                }
                if(stopping_) break;
                const auto now=std::chrono::steady_clock::now();
                const bool hasPid=pending_&&pidRate.ready(now);
                const bool hasPuzzle=!puzzleQueue_.empty();
                const auto source=fusion.choose(hasPid,hasPuzzle);
                if(source==MotionOutputSource::Pid&&hasPid) {
                    px=pendingX_;py=pendingY_;generation=pendingGeneration_;
                    queuedAt=pendingAt_;oldestFrameAt=pendingOldestFrameAt_;newestFrameAt=pendingNewestFrameAt_;
                    pendingX_=pendingY_=0;pending_=false;
                    if(now-queuedAt>std::chrono::milliseconds(40))
                        expired_.fetch_add(1,std::memory_order_relaxed);
                    else havePid=(px!=0||py!=0);
                } else if(source==MotionOutputSource::Trajectory&&hasPuzzle) {
                    auto p=std::move(puzzleQueue_.front());puzzleQueue_.pop_front();
                    puzzleQueueDepth_.store(puzzleQueue_.size(),std::memory_order_relaxed);
                    puzzleGen=p.generation;queuedAt=p.queued;px=p.x;py=p.y;
                    if(!puzzleValid(puzzleGen))
                        puzzleCancelled_.fetch_add(1,std::memory_order_relaxed);
                    else havePuzzle=true;
                    cv_.notify_all();
                }
            }
            // Service even when no movement is pending: a lost target, released
            // button, focus change or stopped inference must release the mouse.
            const bool wasMasked=maskActive_;
            if(maskEnabled_&&!serviceMask()){
                discardMaskedMoves(havePid,havePuzzle);
                failed_.store(true,std::memory_order_release);writeErrors_.fetch_add(1,std::memory_order_relaxed);
                cv_.notify_all();break;
            }
            if(maskEnabled_&&(wasMasked!=maskActive_||!maskReadyToWrite())){
                discardMaskedMoves(havePid,havePuzzle);
                continue;
            }
            // Recheck each source independently immediately before its own write.
            // The two vectors are never summed, so opposite directions cannot
            // erase one another into a single zero-length serial command.
            if(havePid&&!outputGate_.valid(generation)){
                havePid=false;cancelled_.fetch_add(1,std::memory_order_relaxed);
            }
            if(havePuzzle&&!puzzleValid(puzzleGen)){
                havePuzzle=false;puzzleCancelled_.fetch_add(1,std::memory_order_relaxed);
            }
            if(!havePid&&!havePuzzle)continue;
            const int x=px,y=py;
            if(x==0&&y==0)continue;
            char cmd[64]{};
            const int n=std::snprintf(cmd,sizeof(cmd),"km.move(%d,%d)\r\n",x,y);
            // Cancellation invalidates the epoch first and then waits for this
            // barrier. Once cancellation returns, an old PID write cannot start.
            // The lock-free hotkey still cannot recall a committed write.
            std::unique_lock<std::mutex> pidWriteLock;
            if(havePid)pidWriteLock=outputGate_.acquireWrite();
            if(havePid&&!outputGate_.valid(generation)) {
                cancelled_.fetch_add(1,std::memory_order_relaxed);
                continue;
            }
            if(havePuzzle&&!puzzleValid(puzzleGen)) {
                puzzleCancelled_.fetch_add(1,std::memory_order_relaxed);
                continue;
            }
            // Mask service can block and PID cancellation can wait at the barrier.
            // Recheck authorization and lease after both, just before serial I/O.
            if(maskEnabled_&&!maskReadyToWrite()){
                if(pidWriteLock.owns_lock())pidWriteLock.unlock();
                discardMaskedMoves(havePid,havePuzzle);
                continue;
            }
            const auto writeStarted=std::chrono::steady_clock::now();
            if(havePid&&writeStarted-queuedAt>std::chrono::milliseconds(40)){
                expired_.fetch_add(1,std::memory_order_relaxed);
                continue;
            }
            if(havePid)pidRate.markWriteStart(writeStarted);
            if(n<=0||!writeAll(cmd,(DWORD)n)) {
                failed_.store(true,std::memory_order_release);
                writeErrors_.fetch_add(1,std::memory_order_relaxed);
                cv_.notify_all();
                break;
            }
            const auto writeCompleted=std::chrono::steady_clock::now();
            // A motion write is not evidence that the mask lease was renewed.
#ifdef CSASSIST_V3_CONTROL
            // A successful host write is not a physical device acknowledgement.
            {std::lock_guard<std::mutex> lock(writtenMovesMtx_);
             if(writtenMoves_.size()>=2048)writtenMoves_.pop_front();
             writtenMoves_.push_back({writeCompleted,x,y});}
#endif
            if(pidWriteLock.owns_lock())pidWriteLock.unlock();
            if(havePuzzle) {
                puzzleWritten_.fetch_add(1,std::memory_order_relaxed);
                const double waitMs=std::chrono::duration<double,std::milli>(writeStarted-queuedAt).count();
                double previous=puzzleQueueWaitEmaMs_.load(std::memory_order_relaxed);
                for(;;) {
                    const double next=previous<=0.0?waitMs:0.20*waitMs+0.80*previous;
                    if(puzzleQueueWaitEmaMs_.compare_exchange_weak(previous,next,std::memory_order_relaxed,std::memory_order_relaxed))break;
                }
                if(waitMs>40.0)puzzleLateWrites_.fetch_add(1,std::memory_order_relaxed);
            }
            if(havePid) {
                const double queueWaitMs=std::chrono::duration<double,std::milli>(writeStarted-queuedAt).count();
                const double writeCallMs=std::chrono::duration<double,std::milli>(writeCompleted-writeStarted).count();
                const double oldestAgeMs=oldestFrameAt.time_since_epoch().count()?std::chrono::duration<double,std::milli>(writeCompleted-oldestFrameAt).count():0.0;
                const double newestAgeMs=newestFrameAt.time_since_epoch().count()?std::chrono::duration<double,std::milli>(writeCompleted-newestFrameAt).count():0.0;
                timingStats_.record(queueWaitMs,writeCallMs,oldestAgeMs,newestAgeMs);
                const double dispatchMs=queueWaitMs+writeCallMs;
                double previous=dispatchLatencyEmaMs_.load(std::memory_order_relaxed);
                for(;;) {
                    const double next=previous<=0.0?dispatchMs:0.20*dispatchMs+0.80*previous;
                    if(dispatchLatencyEmaMs_.compare_exchange_weak(previous,next,std::memory_order_relaxed,std::memory_order_relaxed))break;
                }
                written_.fetch_add(1,std::memory_order_relaxed);
            }
        }
        if(maskEnabled_)finishMask();
    }

public:
    // baud=0 probes current supported rates; explicit values are 4000000 or 115200.
    explicit MakcuSerialSender(const std::string& portName,uint32_t baud=0,unsigned pidRateHz=100,bool maskEnabled=false,bool manualConnect=false)
        : portName_(widen(portName)),pidRateHz_(pidRateHz),maskEnabled_(maskEnabled) {
        if(!FixedOutputRate::supported(pidRateHz_))throw std::invalid_argument("Output rate must be 100 or 1000 Hz");
        if(portName_.empty()) throw std::runtime_error("MAKCU COM port is empty");
        if(baud!=0 && baud!=4000000 && baud!=115200)
            throw std::runtime_error("MAKCU baud must be auto, 4000000 or 115200");
        const uint32_t rates[2]={4000000,115200};
        const bool commandMode=manualConnect||maskEnabled_;
        bool connected=false;
        for(uint32_t rate:rates) {
            if(baud!=0 && baud!=rate)continue;
            if(!openAt(rate))continue;
            if(commandMode) {
                if(initializeTextSession(maskEnabled_)) {
                    firmware_="manual-text-command-api";
                    connected=true;
                    break;
                }
                std::wcerr<<L"[MAKCU SERIAL] no usable text command API on port="<<portName_
                         <<L" baud="<<rate<<std::endl;
            } else {
                const std::string reply=queryVersion();
                if(looksLikeMakcu(reply)) {
                    firmware_=reply;
                    static constexpr char echoOff[]="km.echo(0)\r\n";
                    if(!writeAll(echoOff,static_cast<DWORD>(sizeof(echoOff)-1))) {
                        std::cerr<<"[MAKCU SERIAL] identified, but echo-disable write failed"<<std::endl;
                    } else {
                        std::string setterResponse;
                        (void)readTextResponse(setterResponse,250,60,false);
                        PurgeComm(port_,PURGE_RXCLEAR);
                        connected=true;
                        break;
                    }
                }
            }
            CloseHandle(port_);port_=INVALID_HANDLE_VALUE;
        }
        if(!connected) {
            const std::string mode=commandMode?"manual text command probe":"identity probe";
            throw std::runtime_error("MAKCU "+mode+" failed. Check USB2 COM port, baud and firmware command interface. No movement commands were sent.");
        }
        if(maskEnabled_&&!setupPhysicalMask()) {
            (void)sendTextCommand("km.lock_mx(0)");
            (void)sendTextCommand("km.lock_my(0)");
            CloseHandle(port_);port_=INVALID_HANDLE_VALUE;
            throw std::runtime_error("Physical motion mask unavailable: text axis-lock commands could not be verified.");
        }
        try {worker_=std::thread(&MakcuSerialSender::workerMain,this);}
        catch(...){if(maskEnabled_)finishMask();CloseHandle(port_);port_=INVALID_HANDLE_VALUE;throw;}
    }
    ~MakcuSerialSender() {
        outputGate_.setArmed(false);
        {
            std::lock_guard<std::mutex> lock(mtx_);
            stopping_=true; pending_=false; pendingX_=pendingY_=0;
        }
        cv_.notify_all();
        if(worker_.joinable()) worker_.join();
        if(port_!=INVALID_HANDLE_VALUE) { CloseHandle(port_);port_=INVALID_HANDLE_VALUE; }
    }
    MakcuSerialSender(const MakcuSerialSender&)=delete;
    MakcuSerialSender& operator=(const MakcuSerialSender&)=delete;

    void setArmed(bool enabled) {
        outputGate_.setArmed(enabled);
        if(maskEnabled_&&!enabled)maskGate_.publish(false,{});
    }
    void shutdownPhysicalMask() noexcept {if(maskEnabled_)maskShuttingDown_.store(true,std::memory_order_release);}
    void publishPhysicalObservation(bool found,std::chrono::steady_clock::time_point captured) noexcept {
        if(maskEnabled_)maskGate_.publish(found,captured);
    }
    // Invalidate a queued or dequeued PID contribution on control reset.
    // Does not affect the independent trajectory lane or change hotkey state.
    // Wait for a committed host write to finish; physical device actions cannot be recalled.
    void cancelPendingPid() {
        {
            std::lock_guard<std::mutex> lock(mtx_);
            outputGate_.invalidate();
            if(pending_)cancelled_.fetch_add(1,std::memory_order_relaxed);
            pending_=false;pendingX_=pendingY_=0;
            pendingAt_={};pendingOldestFrameAt_={};pendingNewestFrameAt_={};
        }
        cv_.notify_one();
        outputGate_.waitForWrite(); // never hold the queue mutex across the barrier
    }
    bool sendMove(int dx,int dy) {
        return sendMove(dx,dy,std::chrono::steady_clock::now());
    }
    bool sendMove(int dx,int dy,std::chrono::steady_clock::time_point sourceCapturedAt) {
        if(failed_.load(std::memory_order_acquire)) return false;
        if(dx==0&&dy==0) return true;
        if(!OutputCancelGate::armed(outputGate_.token()))return false;
        std::lock_guard<std::mutex> lock(mtx_);
        const uint64_t generation=outputGate_.token();
        if(stopping_||failed_.load(std::memory_order_relaxed)||!OutputCancelGate::armed(generation))return false;
        const auto now=std::chrono::steady_clock::now();
        if(!sourceCapturedAt.time_since_epoch().count())sourceCapturedAt=now;
        if(!pending_ || pendingGeneration_!=generation) {
            pendingX_=pendingY_=0;
            pendingAt_=now; // preserve oldest enqueue time to bound aggregate queue age
            pendingOldestFrameAt_=sourceCapturedAt;
            pendingNewestFrameAt_=sourceCapturedAt;
            pendingGeneration_=generation;
            pending_=true;
        } else {
            if(sourceCapturedAt<pendingOldestFrameAt_)pendingOldestFrameAt_=sourceCapturedAt;
            if(sourceCapturedAt>pendingNewestFrameAt_)pendingNewestFrameAt_=sourceCapturedAt;
        }
        pendingX_=std::clamp(pendingX_+dx,-32767,32767);
        pendingY_=std::clamp(pendingY_+dy,-32767,32767);
        accepted_.fetch_add(1,std::memory_order_relaxed);
        cv_.notify_one();
        return true;
    }
    void setPuzzleArmed(bool enabled) {
        const bool previous=puzzleArmed_.exchange(enabled,std::memory_order_acq_rel);
        if(previous==enabled)return;
        puzzleGeneration_.fetch_add(1,std::memory_order_acq_rel);
        if(!enabled) {
            std::lock_guard<std::mutex> lock(mtx_);
            puzzleCancelled_.fetch_add(puzzleQueue_.size(),std::memory_order_relaxed);
            puzzleQueue_.clear();
            puzzleQueueDepth_.store(0,std::memory_order_relaxed);
            cv_.notify_all();
        }
    }
    bool sendPuzzleMove(int dx,int dy) {
        if(dx==0&&dy==0)return true;
        const auto gen=puzzleGeneration_.load(std::memory_order_acquire);
        if(!puzzleValid(gen))return false;
        std::unique_lock<std::mutex> lock(mtx_);
        bool backpressured=false;
        while(!stopping_&&!failed_.load(std::memory_order_relaxed)&&
              puzzleValid(gen)&&puzzleQueue_.size()>=PuzzleQueueCapacity) {
            if(!backpressured) {
                puzzleBackpressure_.fetch_add(1,std::memory_order_relaxed);
                backpressured=true;
            }
            cv_.wait_for(lock,std::chrono::milliseconds(1));
        }
        if(stopping_||failed_.load(std::memory_order_relaxed)||!puzzleValid(gen))return false;
        puzzleQueue_.push_back({dx,dy,gen,std::chrono::steady_clock::now()});
        const uint64_t depth=puzzleQueue_.size();
        puzzleQueueDepth_.store(depth,std::memory_order_relaxed);
        uint64_t maximum=puzzleMaxQueueDepth_.load(std::memory_order_relaxed);
        while(depth>maximum&&!puzzleMaxQueueDepth_.compare_exchange_weak(maximum,depth,std::memory_order_relaxed,std::memory_order_relaxed)){}
        puzzleAccepted_.fetch_add(1,std::memory_order_relaxed);
        cv_.notify_one();return true;
    }
    uint64_t puzzleAccepted()const{return puzzleAccepted_.load();}
    uint64_t puzzleWritten()const{return puzzleWritten_.load();}
    uint64_t puzzleCancelled()const{return puzzleCancelled_.load();}
    uint64_t puzzleQueueDepth()const{return puzzleQueueDepth_.load();}
    uint64_t puzzleMaxQueueDepth()const{return puzzleMaxQueueDepth_.load();}
    uint64_t puzzleBackpressure()const{return puzzleBackpressure_.load();}
    uint64_t puzzleLateWrites()const{return puzzleLateWrites_.load();}
    double puzzleQueueWaitEmaMs()const{return puzzleQueueWaitEmaMs_.load();}
    #ifdef CSASSIST_V3_CONTROL
    std::deque<WrittenMoveRecord> takeWrittenMoves(){std::lock_guard<std::mutex> lock(writtenMovesMtx_);std::deque<WrittenMoveRecord> out;out.swap(writtenMoves_);return out;}
#endif
    uint32_t baud() const { return baud_; }
    unsigned pidRateHz() const {return pidRateHz_;}
    std::string firmwareReply() const { return firmware_; }
    bool failed() const { return failed_.load(std::memory_order_acquire); }
    uint64_t accepted() const { return accepted_.load(std::memory_order_relaxed); }
    uint64_t written() const { return written_.load(std::memory_order_relaxed); }
    uint64_t expired() const { return expired_.load(std::memory_order_relaxed); }
    uint64_t cancelled() const { return cancelled_.load(std::memory_order_relaxed); }
    uint64_t writeErrors() const { return writeErrors_.load(std::memory_order_relaxed); }
    double estimatedDispatchLatencyMs() const {
        return dispatchLatencyEmaMs_.load(std::memory_order_relaxed);
    }
    MakcuTimingSnapshot timingSnapshotAndClear() { return timingStats_.snapshotAndClear(); }
};

#else
class MakcuSerialSender {
public:
    explicit MakcuSerialSender(const std::string&,uint32_t=0,unsigned=100,bool=false,bool=false) { throw std::runtime_error("MAKCU serial output is available only on Windows."); }
    void setArmed(bool) {}
    void shutdownPhysicalMask() noexcept {}
    void publishPhysicalObservation(bool,std::chrono::steady_clock::time_point) noexcept {}
    void cancelPendingPid() {}
    void setPuzzleArmed(bool) {}
    bool sendPuzzleMove(int,int){return false;}
    uint64_t puzzleAccepted()const{return 0;}
    uint64_t puzzleWritten()const{return 0;}
    uint64_t puzzleCancelled()const{return 0;}
    uint64_t puzzleQueueDepth()const{return 0;}
    uint64_t puzzleMaxQueueDepth()const{return 0;}
    uint64_t puzzleBackpressure()const{return 0;}
    uint64_t puzzleLateWrites()const{return 0;}
    double puzzleQueueWaitEmaMs()const{return 0.0;}
    bool sendMove(int,int,std::chrono::steady_clock::time_point = {}) { return false; }
#ifdef CSASSIST_V3_CONTROL
    std::deque<WrittenMoveRecord> takeWrittenMoves(){return {};}
#endif
    uint32_t baud() const { return 0; }
    unsigned pidRateHz() const {return 0;}
    std::string firmwareReply() const { return {}; }
    bool failed() const { return true; }
    uint64_t accepted() const { return 0; }
    uint64_t written() const { return 0; }
    uint64_t expired() const { return 0; }
    uint64_t cancelled() const { return 0; }
    uint64_t writeErrors() const { return 0; }
    double estimatedDispatchLatencyMs() const { return 0.0; }
    MakcuTimingSnapshot timingSnapshotAndClear() { return {}; }
};
#endif
