#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>

namespace lingmu {

class Runtime {
public:
    // 在线程启动前设置，回调关闭所有线程间缓冲区。
    void on_stop(std::function<void()> handler) { stop_handler_ = std::move(handler); }
    bool stopping() const noexcept { return stopping_.load(); }
    void stop() noexcept {
        if (!stopping_.exchange(true)) {
            if (stop_handler_)
                stop_handler_();
            wake_.notify_all();
        }
    }
    void fail(std::exception_ptr error) noexcept {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (!error_)
                error_ = error;
        }
        stop();
    }
    void fail(const std::string& message) {
        fail(std::make_exception_ptr(std::runtime_error(message)));
    }
    template<typename Rep, typename Period>
    bool wait_for(std::chrono::duration<Rep, Period> duration) {
        std::unique_lock<std::mutex> lock(mutex_);
        return wake_.wait_for(lock, duration, [this] { return stopping(); });
    }
    void rethrow_failure() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (error_)
            std::rethrow_exception(error_);
    }
private:
    std::atomic_bool stopping_{false};
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::exception_ptr error_;
    std::function<void()> stop_handler_;
};
}  // namespace lingmu
