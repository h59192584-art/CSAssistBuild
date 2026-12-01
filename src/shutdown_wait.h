#pragma once
#include <mutex>
#include <condition_variable>

// Caller has published its stop predicate. Acquiring and releasing the
// same mutex used by the wait predicate closes the check-to-sleep gap.
// This function is used at shutdown only.
inline void notifyShutdownWaiter(std::mutex& waiterMutex,std::condition_variable& cv) {
    { std::lock_guard<std::mutex> lock(waiterMutex); }
    cv.notify_all();
}
