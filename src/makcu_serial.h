#pragma once
#include "output_cancel_gate.h"
#include "physical_motion_mask.h"
#include "serial_write_all.h"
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
    bool maskEnabled_;
    PhysicalMotionGate maskGate_;
    std::atomic<bool> maskShuttingDown_{false};
    bool maskActive_=false,maskChordWasBoth_=false;
    // v9 auto-trigger state (serial worker only)
    bool fireEnabled_=false,fireActive_=false,fireRequested_=false;
    std::chrono::steady_clock::time_point fireReleaseAt_{},fireNextAllowed_{},maskAssertAt_{},firePressAt_{};
    int fireDelayMs_=30,fireHoldMs_=40,fireCooldownMs_=120;
    double fireZone_=0.35;
    std::string fireOnCmd_{"km.left(1)"},fireOffCmd_{"km.left(0)"};
    HWND maskChordWindow_=nullptr;
    PhysicalMaskLease maskLease_;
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
        if(port_==INVALID_HANDLE_VALUE) return false;
        SetupComm(port_,4096,4096);
        DCB dcb{}; dcb.DCBlength=sizeof(dcb);
        if(!GetCommState(port_,&dcb)) { CloseHandle(port_);port_=INVALID_HANDLE_VALUE;return false; }
        dcb.BaudRate=baud; dcb.ByteSize=8; dcb.Parity=NOPARITY; dcb.StopBits=ONESTOPBIT;
        dcb.fBinary=TRUE; dcb.fParity=FALSE;
        dcb.fOutxCtsFlow=FALSE; dcb.fOutxDsrFlow=FALSE; dcb.fDtrControl=DTR_CONTROL_DISABLE;
        dcb.fDsrSensitivity=FALSE; dcb.fTXContinueOnXoff=TRUE;
        dcb.fOutX=FALSE; dcb.fInX=FALSE; dcb.fErrorChar=FALSE; dcb.fNull=FALSE;
        dcb.fRtsControl=RTS_CONTROL_DISABLE; dcb.fAbortOnError=FALSE;
        if(!SetCommState(port_,&dcb)) { CloseHandle(port_);port_=INVALID_HANDLE_VALUE;return false; }
        COMMTIMEOUTS t{};
        t.ReadIntervalTimeout=20; t.ReadTotalTimeoutMultiplier=0; t.ReadTotalTimeoutConstant=maskEnabled_?20:40;
        t.WriteTotalTimeoutMultiplier=0; t.WriteTotalTimeoutConstant=maskEnabled_?40:150;
        if(!SetCommTimeouts(port_,&t)) { CloseHandle(port_);port_=INVALID_HANDLE_VALUE;return false; }
        PurgeComm(port_,PURGE_RXCLEAR|PURGE_TXCLEAR|PURGE_RXABORT|PURGE_TXABORT);
        baud_=baud;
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
    // Only used during opted-in startup or by the serial worker. Read the exact
    // frame size, not a large buffer that waits out the COM read timeout.
    bool readExact(unsigned char* out,DWORD n) {
        DWORD total=0;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(maskEnabled_?60:100);
        while(total<n&&std::chrono::steady_clock::now()<deadline){
            DWORD got=0;
            if(!ReadFile(port_,out+total,n-total,&got,nullptr)||!got)return false;
            total+=got;
        }
        return total==n;
    }
    std::vector<unsigned char> binaryQuery(unsigned char opcode,std::initializer_list<unsigned char> payload) {
        std::vector<unsigned char> frame{0xde,0xad,static_cast<unsigned char>(payload.size()),0,opcode};
        frame.insert(frame.end(),payload.begin(),payload.end());
        PurgeComm(port_,PURGE_RXCLEAR);
        if(!writeAll(reinterpret_cast<const char*>(frame.data()),static_cast<DWORD>(frame.size())))return {};
        unsigned char h[5]{};
        if(!readExact(h,5)||h[0]!=0xde||h[1]!=0xad||h[4]!=opcode||h[3]!=0||h[2]>64||h[2]==0)return {};
        std::vector<unsigned char> reply(h[2]);
        if(!readExact(reply.data(),static_cast<DWORD>(reply.size())))return {};
        return reply;
    }
        // v6: MAKCU text protocol only.
    // The 0x56 snapshot / 0x6e lease contract assumed by 3.1.12 is not implemented
    // by shipping firmware, so mask setup could never succeed. Physical masking is
    // now pure text:
    //   enable : km.move_mask(1,1,1,1) + km.lock_mx(1) + km.lock_my(1)
    //   release: km.lock_mx(0) + km.lock_my(0) + km.move_mask(0,0,0,0)
    // Verification is host-side (write success + lease). Any setup failure only
    // disables masking; device output keeps working.
    bool writeMaskLine(const char* command) {
        std::string line(command);
        line += "\r\n";
        return writeAll(line.c_str(), static_cast<DWORD>(line.size()));
    }
    // Some MAKCU firmwares treat km.lock_mx/km.lock_my as a full axis lock that
    // also swallows injected km.move() deltas. CSASSIST_MASK_LOCKS=0 keeps only
    // km.move_mask, for a quick A/B when the cursor still feels sticky.
    static bool maskAxisLocks() {
        char flag[8]{};
        const DWORD n=GetEnvironmentVariableA("CSASSIST_MASK_LOCKS",flag,8);
        return !(n==1&&flag[0]=='0');
    }
    bool writeMask(bool enabled) {
        const auto started=std::chrono::steady_clock::now();
        const bool locks=maskAxisLocks();
        bool ok;
        if(enabled)
            ok=writeMaskLine("km.move_mask(1,1,1,1)")
              && (!locks||(writeMaskLine("km.lock_mx(1)")&&writeMaskLine("km.lock_my(1)")));
        else
            ok=(!locks||(writeMaskLine("km.lock_mx(0)")&&writeMaskLine("km.lock_my(0)")))
              && writeMaskLine("km.move_mask(0,0,0,0)");
        if(!ok)return false;
        maskLease_.renewed(started);
        maskActive_=enabled;
        std::cout<<"[INPUT MASK] physical XY "<<(enabled?"masked":"released")<<" (text protocol)"<<std::endl;
        return true;
    }
    bool setupMaskLease() {
        if(!writeMaskLine("km.lock_mx(0)"))return false;
        if(!writeMaskLine("km.lock_my(0)"))return false;
        if(!writeMaskLine("km.move_mask(0,0,0,0)"))return false;
        maskActive_=false;
        maskLease_.renewed(std::chrono::steady_clock::now());
        std::cout<<"[INPUT MASK] text protocol ready; hold LMB+RMB to mask physical XY"<<std::endl;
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
        // If a masked worker stalled for a complete lease, do not re-arm.
        if(maskActive_&&maskLease_.expired(now)){
            std::cerr<<"[INPUT MASK] lease deadline exceeded; stopping output and releasing XY"<<std::endl;
            return false;
        }
        if(desired!=maskActive_&&!writeMask(desired))return false;
        now=std::chrono::steady_clock::now();
        if(maskActive_&&maskLease_.expired(now)){
            std::cerr<<"[INPUT MASK] lease expired during state verification"<<std::endl;
            return false;
        }
        if(maskLease_.heartbeatDue(now)){
            static constexpr char beat[]="km.heartbeat()\r\n";
            if(!writeAll(beat,static_cast<DWORD>(sizeof(beat)-1)))return false;
            const auto completed=std::chrono::steady_clock::now();
            if(maskActive_&&maskLease_.expired(completed)){
                std::cerr<<"[INPUT MASK] heartbeat completed after lease deadline"<<std::endl;
                return false;
            }
            maskLease_.renewed(now);
        }
        return true;
    }
    // v7: software output must never depend on the mask being active. Physical
    // masking only gates the *device* mouse; km.move() commands keep flowing.
    // Only a stale lease (worker stalled) blocks writes.
    // Re-assert the device mask every 100 ms. Some firmwares clear move_mask on
    // their own timeout, which showed up as the cursor stuttering while dragging.
    void serviceMaskAssert() {
        const auto now=std::chrono::steady_clock::now();
        if(!maskActive_||now<maskAssertAt_)return;
        maskAssertAt_=now+std::chrono::milliseconds(100);
        writeMaskLine("km.move_mask(1,1,1,1)");
    }
    // Auto-trigger: press -> hold -> release -> cooldown, serialized with km.move.
    void serviceTrigger(std::chrono::steady_clock::time_point now) {
        if(!fireEnabled_)return;
        if(fireActive_&&now>=fireReleaseAt_) {
            if(!writeMaskLine(fireOffCmd_.c_str()))
                std::cerr<<"[TRIGGER] release write failed"<<std::endl;
            fireActive_=false;
            fireNextAllowed_=now+std::chrono::milliseconds(fireCooldownMs_);
            return;
        }
        if(!fireRequested_||fireActive_)return;
        if(now<fireNextAllowed_){fireRequested_=false;firePressAt_={};return;}
        if(firePressAt_.time_since_epoch().count()==0){
            // Arm the delay window; the press happens fireDelayMs_ later.
            firePressAt_=now+std::chrono::milliseconds(fireDelayMs_);
            if(fireDelayMs_>0)return;
        }
        if(now<firePressAt_)return;
        fireRequested_=false;
        firePressAt_={};
        if(!writeMaskLine(fireOnCmd_.c_str())) {
            std::cerr<<"[TRIGGER] press write failed"<<std::endl;
            return;
        }
        fireActive_=true;
        fireReleaseAt_=now+std::chrono::milliseconds(fireHoldMs_);
    }
    bool maskReadyToWrite(){
        if(!maskEnabled_)return true;
        return !maskLease_.expired(std::chrono::steady_clock::now());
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
        if(!writeMask(false)&&!writeMask(false))
            std::cerr<<"[INPUT MASK] release unconfirmed after retry; physical XY may still be locked"<<std::endl;
    }

    std::string queryVersion() {
        PurgeComm(port_,PURGE_RXCLEAR|PURGE_TXCLEAR);
        static constexpr char query[]="km.version()\r\n";
        if(!writeAll(query,(DWORD)(sizeof(query)-1))) return {};
        std::string response; response.reserve(128);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(450);
        while(std::chrono::steady_clock::now()<deadline && response.size()<512) {
            char buf[128]{}; DWORD got=0;
            if(!ReadFile(port_,buf,sizeof(buf),&got,nullptr)) break;
            if(got) {
                response.append(buf,buf+got);
                if(response.find(">>>")!=std::string::npos) break;
            }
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
                if(maskEnabled_||fireActive_||fireRequested_){
                    cv_.wait_for(lock,std::chrono::milliseconds(2),[&]{return stopping_||!puzzleQueue_.empty()||fireActive_||fireRequested_||(pending_&&pidRate.ready(std::chrono::steady_clock::now()));});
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
            if(maskEnabled_&&!serviceMask()){
                discardMaskedMoves(havePid,havePuzzle);
                failed_.store(true,std::memory_order_release);writeErrors_.fetch_add(1,std::memory_order_relaxed);
                cv_.notify_all();break;
            }
            // v7: mask transitions must not drop a pending move. Only an invalid
            // lease (stalled worker) stops output.
            if(maskEnabled_)serviceMaskAssert();
            serviceTrigger(std::chrono::steady_clock::now());
            if(maskEnabled_&&!maskReadyToWrite()){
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
    explicit MakcuSerialSender(const std::string& portName,uint32_t baud=0,unsigned pidRateHz=100,bool maskEnabled=false)
        : portName_(widen(portName)),pidRateHz_(pidRateHz),maskEnabled_(maskEnabled) {
        if(!FixedOutputRate::supported(pidRateHz_))throw std::invalid_argument("Output rate must be 100 or 1000 Hz");
        if(portName_.empty()) throw std::runtime_error("MAKCU COM port is empty");
        if(baud!=0 && baud!=4000000 && baud!=115200)
            throw std::runtime_error("MAKCU baud must be auto, 4000000 or 115200");
        const uint32_t rates[2]={4000000,115200};
        bool identified=false;
        for(uint32_t rate:rates) {
            if(baud!=0 && baud!=rate) continue;
            if(!openAt(rate)) continue;
            const std::string reply=queryVersion();
            if(looksLikeMakcu(reply)) {
                firmware_=reply;
                identified=true;
                break;
            }
            CloseHandle(port_); port_=INVALID_HANDLE_VALUE;
        }
        if(!identified)
            throw std::runtime_error("MAKCU identification failed. Check USB2 COM port, CH343 driver, firmware mode and baud (4M/115200). No movement commands were sent.");
        // Disable text echo so high-rate move commands do not create a receive backlog.
        static constexpr char echoOff[]="km.echo(0)\r\n";
        if(!writeAll(echoOff,(DWORD)(sizeof(echoOff)-1))) {
            CloseHandle(port_);port_=INVALID_HANDLE_VALUE;
            throw std::runtime_error("MAKCU identified but could not configure command echo");
        }
        PurgeComm(port_,PURGE_RXCLEAR|PURGE_TXCLEAR);
        if(maskEnabled_&&!setupMaskLease()){
            // v6: firmware that ignores the text mask commands must not kill device
            // output. Drop masking only; aiming keeps working.
            std::cerr<<"[INPUT MASK] setup failed; continuing WITHOUT physical mask"<<std::endl;
            maskEnabled_=false;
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

    void configureTrigger(bool enabled,double zone,int delayMs,int holdMs,int cooldownMs) {
        fireEnabled_=enabled;
        if(zone>0.05&&zone<=1.0)fireZone_=zone;
        fireDelayMs_=std::clamp(delayMs,0,500);
        fireHoldMs_=std::clamp(holdMs,10,500);
        fireCooldownMs_=std::clamp(cooldownMs,0,2000);
        if(enabled)std::cout<<"[TRIGGER] auto-fire on | zone="<<fireZone_
            <<" delay="<<fireDelayMs_<<"ms hold="<<fireHoldMs_
            <<"ms cooldown="<<fireCooldownMs_<<"ms"<<std::endl;
    }
    void requestTrigger(std::chrono::steady_clock::time_point now) noexcept {
        if(!fireEnabled_)return;
        if(fireActive_||fireRequested_)return;
        if(now<fireNextAllowed_)return;
        fireRequested_=true;
        cv_.notify_all();
    }
    void cancelTrigger() noexcept {fireRequested_=false;firePressAt_={};}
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
    explicit MakcuSerialSender(const std::string&,uint32_t=0,unsigned=100,bool=false) { throw std::runtime_error("MAKCU serial output is available only on Windows."); }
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
