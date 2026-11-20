#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>

namespace lingmu {

class Runtime {
public:
    bool stopping() const noexcept { return stopping_.load(); }
    void stop() noexcept {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            stopping_.store(true);
        }
        wake_.notify_all();
    }
    template<typename Rep, typename Period>
    bool wait_for(std::chrono::duration<Rep, Period> duration) {
        std::unique_lock<std::mutex> lock(mutex_);
        return wake_.wait_for(lock, duration, [this] { return stopping(); });
    }
private:
    std::atomic_bool stopping_{false};
    std::mutex mutex_;
    std::condition_variable wake_;
};
}  // namespace lingmu
