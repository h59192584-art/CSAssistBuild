#include "../src/shutdown_wait.h"
#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>

int main() {
    using namespace std::chrono_literals;
    for(int round=0;round<300;++round) {
        std::mutex mu;
        std::condition_variable cv;
        std::atomic<bool> stop{false},checked{false},release{false};
        bool passed=false;
        std::thread worker([&] {
            std::unique_lock<std::mutex> lock(mu);
            // Deliberately pause between testing the predicate and entering
            // the wait, while still holding the actual waiter mutex.
            const bool before=stop.load(std::memory_order_acquire);
            checked.store(true,std::memory_order_release);
            while(!release.load(std::memory_order_acquire))std::this_thread::yield();
            if(before){passed=false;return;}
            const auto deadline=std::chrono::steady_clock::now()+1s;
            for(;;) {
                auto result=cv.wait_until(lock,deadline);
                if(result==std::cv_status::timeout){passed=false;return;}
                if(stop.load(std::memory_order_acquire)){passed=true;return;}
            }
        });
        while(!checked.load(std::memory_order_acquire))std::this_thread::yield();
        std::thread stopper([&]{
            stop.store(true,std::memory_order_release);
            notifyShutdownWaiter(mu,cv);
        });
        while(!stop.load(std::memory_order_acquire))std::this_thread::yield();
        release.store(true,std::memory_order_release);
        stopper.join();
        worker.join();
        if(!passed){std::cerr<<"Missed shutdown wake in round "<<round<<"\n";return 1;}
    }
    std::cout<<"Shutdown waiter regression: 300/300 passed\n";
    return 0;
}
