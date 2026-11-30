#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>

// Single atomic epoch/armed state; hotkey publication remains lock-free.
// The write barrier is used only by the worker and cancellation, never by the hook.
class OutputCancelGate {
public:
    using Token=std::uint64_t;
    static bool armed(Token t) noexcept { return (t&1u)!=0; }
    Token token() const noexcept { return state_.load(std::memory_order_acquire); }
    bool valid(Token t) const noexcept { return armed(t)&&token()==t; }
    void setArmed(bool enabled) noexcept {
        auto old=token();
        while(armed(old)!=enabled) {
            const Token next=((old+2u)&~Token{1})|static_cast<Token>(enabled);
            if(state_.compare_exchange_weak(old,next,std::memory_order_acq_rel,std::memory_order_acquire))return;
        }
    }
    void invalidate() noexcept { state_.fetch_add(2u,std::memory_order_acq_rel); }
    std::unique_lock<std::mutex> acquireWrite() {return std::unique_lock<std::mutex>(writeMtx_);}
    void waitForWrite() {std::lock_guard<std::mutex> lock(writeMtx_);}
private:
    std::atomic<Token> state_{0};
    std::mutex writeMtx_;
};
