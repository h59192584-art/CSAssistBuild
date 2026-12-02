#pragma once
#include <condition_variable>

// Predicates and state remain guarded by the caller's single mutex.
// Split mode has one dispatch and one completion consumer. Legacy mode
// shares the dispatch condition variable and broadcasts to both predicates.
struct AsyncWakeChannels {
    std::condition_variable dispatch, completion;
    std::condition_variable& completionWait(bool split) noexcept {return split?completion:dispatch;}
    void notifyDispatch(bool split) noexcept {if(split)dispatch.notify_one();else dispatch.notify_all();}
    void notifyCompletion(bool split) noexcept {if(split)completion.notify_one();else dispatch.notify_all();}
    void notifyAll() noexcept {dispatch.notify_all();completion.notify_all();}
};
