#include "../src/async_wake_channels.h"
#include <atomic>
#include <chrono>
#include <iostream>
#include <mutex>
#include <thread>

using namespace std::chrono_literals;
bool exercise(bool split) {
    AsyncWakeChannels cv;
    std::mutex mu;
    bool pending=false,busy=false,callback=false,submitted=false,stopping=false;
    int completed=0;
    std::atomic<bool> failed{false};
    constexpr int n=100;
    std::thread producer([&]{
        for(int i=0;i<n;++i){
            {std::lock_guard<std::mutex> l(mu);if(stopping)return;pending=true;}
            cv.notifyDispatch(split);
            const auto deadline=std::chrono::steady_clock::now()+2s;
            for(;;){
                {std::lock_guard<std::mutex> l(mu);if(completed>i||stopping)break;}
                if(std::chrono::steady_clock::now()>=deadline){failed=true;break;}
                std::this_thread::yield();
            }
            if(failed.load())break;
        }
        {std::lock_guard<std::mutex> l(mu);stopping=true;}
        cv.notifyAll();
    });
    std::thread dispatcher([&]{
        for(;;){
            {
                std::unique_lock<std::mutex> l(mu);
                if(!cv.dispatch.wait_for(l,2s,[&]{return stopping||(pending&&!busy);})) {failed=true;stopping=true;l.unlock();cv.notifyAll();return;}
                if(stopping)return;
                pending=false;busy=true;callback=false;submitted=false;
            }
            // Exercise both completion-before-submit-return and normal order.
            for(int pass=0;pass<2;++pass){
                {std::lock_guard<std::mutex> l(mu);if((completed%2==0)==(pass==0))callback=true;else submitted=true;}
                cv.notifyCompletion(split);
                std::this_thread::yield();
            }
        }
    });
    std::thread consumer([&]{
        for(;;){
            {
                std::unique_lock<std::mutex> l(mu);
                if(!cv.completionWait(split).wait_for(l,2s,[&]{return (busy&&callback&&submitted)||(stopping&&!busy);})) {failed=true;stopping=true;l.unlock();cv.notifyAll();return;}
                if(stopping&&!busy)return;
                ++completed;busy=false;callback=false;submitted=false;
            }
            cv.notifyDispatch(split);
        }
    });
    producer.join();dispatcher.join();consumer.join();
    return !failed.load()&&completed==n;
}
int main(){
    if(!exercise(false)||!exercise(true)){std::cerr<<"Async wake lifecycle failure\n";return 1;}
    std::cout<<"Async wake lifecycle passed: shared/split, callback order, shutdown\n";return 0;
}
