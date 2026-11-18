#pragma once
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <optional>
#include <utility>

namespace lingmu {

// 有界 FIFO；满时丢弃最旧项，关闭后唤醒等待者并停止交付旧输入。
template<typename T, std::size_t Capacity = 16>
class Buffer {
public:
    static_assert(Capacity > 0);
    static constexpr std::size_t capacity = Capacity;
    bool publish(T value) {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (closed_)
            return false;
        if (size_ == Capacity) {
            values_[head_].reset();
            head_ = (head_ + 1) % Capacity;
            --size_;
        }
        values_[(head_ + size_) % Capacity].emplace(std::move(value));
        ++size_;
        ready_.notify_one();
        return true;
    }
    std::optional<T> take() {
        const std::lock_guard<std::mutex> lock(mutex_);
        return take_locked();
    }
    std::optional<T> wait() {
        std::unique_lock<std::mutex> lock(mutex_);
        ready_.wait(lock, [this] { return closed_ || size_ != 0; });
        return take_locked();
    }
    template<typename Rep, typename Period>
    std::optional<T> wait_for(std::chrono::duration<Rep, Period> duration) {
        std::unique_lock<std::mutex> lock(mutex_);
        ready_.wait_for(lock, duration, [this] { return closed_ || size_ != 0; });
        return take_locked();
    }
    void close() noexcept {
        const std::lock_guard<std::mutex> lock(mutex_);
        closed_ = true;
        ready_.notify_all();
    }
    std::size_t size() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return size_;
    }
private:
    std::optional<T> take_locked() {
        if (closed_ || size_ == 0)
            return std::nullopt;
        auto result = std::move(values_[head_]);
        values_[head_].reset();
        head_ = (head_ + 1) % Capacity;
        --size_;
        return result;
    }
    std::array<std::optional<T>, Capacity> values_;
    std::size_t head_ = 0;
    std::size_t size_ = 0;
    mutable std::mutex mutex_;
    std::condition_variable ready_;
    bool closed_ = false;
};
}  // namespace lingmu
