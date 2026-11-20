#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>
#include <time.h>

namespace lingmu {

inline std::int64_t network_monotonic_us() {
    timespec value{};
    ::clock_gettime(CLOCK_MONOTONIC, &value);
    return std::int64_t(value.tv_sec) * 1000000 + value.tv_nsec / 1000;
}

// 网络库回调只投递任务；服务器线程串行执行，关闭后不再访问业务对象。
class NetworkEvents final {
public:
    void post(std::function<void()> task) noexcept {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!closed_ && tasks_.size() < 256)
            tasks_.push_back(std::move(task));
    }
    void dispatch() {
        // 有界消费，媒体输入不会被持续网络输入饿死。
        for (std::size_t i = 0; i < 256; ++i) {
            std::function<void()> task;
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                if (closed_ || tasks_.empty())
                    return;
                task = std::move(tasks_.front());
                tasks_.pop_front();
            }
            task();
        }
    }
    void close() noexcept {
        std::deque<std::function<void()>> discarded;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            closed_ = true;
            discarded.swap(tasks_);
        }
        // 任务可能持有网络对象，其析构回调也会访问队列，须在锁外释放。
    }
private:
    std::mutex mutex_;
    std::deque<std::function<void()>> tasks_;
    bool closed_ = false;
};

}  // namespace lingmu
