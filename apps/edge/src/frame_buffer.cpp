#include "frame_buffer.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstring>
#include <limits>
#include <linux/futex.h>
#include <stdexcept>
#include <sys/syscall.h>
#include <system_error>
#include <unistd.h>

namespace lingmu {

static_assert(std::atomic<std::uint32_t>::is_always_lock_free,
              "frame cursors require lock-free 32-bit atomics");
static_assert(sizeof(std::atomic<std::uint32_t>) == 4 &&
              alignof(std::atomic<std::uint32_t>) >= 4,
              "Linux futex requires an aligned 32-bit word");

// kAccess：当前槽正在写入或读取。kRetreat：游标准备减一，暂时保护前一槽。
static constexpr std::uint32_t kRetreat = std::uint32_t{1} << 29;
static constexpr std::uint32_t kAccess = std::uint32_t{1} << 30;
static constexpr std::uint32_t kPosition = kRetreat - 1;
static constexpr std::uint32_t kClosed = std::uint32_t{1} << 31;
static constexpr std::uint32_t kSelecting = std::uint32_t{1} << 31; // 仅用于读游标。
// 模数是槽位数的整数倍，避免游标回绕时物理槽位不连续。
static constexpr std::uint32_t kCursorModulus = kRetreat / CamFramePool::capacity * CamFramePool::capacity;
static_assert(kCursorModulus > CamFramePool::capacity);

static constexpr std::uint32_t next_cursor(std::uint32_t cursor) noexcept {
    return cursor + 1 == kCursorModulus ? 0 : cursor + 1;
}

static constexpr std::uint32_t previous_cursor(std::uint32_t cursor) noexcept {
    return cursor == 0 ? kCursorModulus - 1 : cursor - 1;
}

static constexpr std::uint32_t cursor_distance(std::uint32_t write, std::uint32_t read) noexcept {
    return write >= read ? write - read : kCursorModulus - read + write;
}

static_assert(next_cursor(kCursorModulus - 1) == 0);
static_assert(previous_cursor(0) == kCursorModulus - 1);
static_assert((kCursorModulus - 1) % CamFramePool::capacity == CamFramePool::capacity - 1);
static_assert(cursor_distance(0, kCursorModulus - CamFramePool::capacity) == CamFramePool::capacity);
static_assert(cursor_distance(1, kCursorModulus - 1) == 2);

// futex只负责休眠和唤醒。三个原子使用顺序一致性，确保竞争槽位时双方不会漏看对方的标志。
static void wait_for_write(std::atomic<std::uint32_t>& write, std::uint32_t observed) {
    const auto result = syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(&write),
                                FUTEX_WAIT_PRIVATE, observed, nullptr, nullptr, 0);
    if (result == -1 && errno != EAGAIN && errno != EINTR)
        throw std::system_error(errno, std::generic_category(), "frame buffer futex wait");
}

static void wake_readers(std::atomic<std::uint32_t>& write) noexcept {
    syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(&write),
            FUTEX_WAKE_PRIVATE, INT_MAX, nullptr, nullptr, 0);
}

CamFramePool::CamFramePool(std::uint32_t width, std::uint32_t height) {
    const auto bytes = std::uint64_t(width) * height * 2;
    if (width == 0 || height == 0 || width % 2 != 0 ||
        width > std::numeric_limits<std::uint32_t>::max() / 2 ||
        bytes > std::numeric_limits<std::size_t>::max())
        throw std::invalid_argument("invalid frame buffer dimensions");
    for (auto& slot : slots_) {
        slot.storage.resize(static_cast<std::size_t>(bytes));
        slot.frame = {slot.storage.data(), {0, 0, width, height, width * 2,
                                           static_cast<std::size_t>(bytes)}};
    }
}

// 回退中的读者同时保护当前槽和前一个槽。
static bool no_space(std::uint32_t write, std::uint32_t reader) noexcept {
    const auto read = reader & kPosition;
    if (cursor_distance(write, read) >= CamFramePool::capacity)
        return true;
    return (reader & kRetreat) &&
           cursor_distance(write, previous_cursor(read)) >= CamFramePool::capacity;
}

bool CamFramePool::write(std::uint64_t frame_id, std::int64_t capture_timestamp_us,
                        const std::uint8_t* pixels, std::size_t size) {
    auto position = write_.load();
    if (position & kClosed)
        return false;
    if (position & kAccess)
        throw std::logic_error("previous frame write still awaits increment_write");
    if (!pixels || size != slots_[0].storage.size() || frame_id <= last_frame_id_ ||
        capture_timestamp_us < 0)
        throw std::invalid_argument("invalid frame data, timestamp or frame index");

    // 先声明本槽正在写，再检查两个读者；尝试回读本槽的读者也会检查写标志。
    if (!write_.compare_exchange_strong(position, position | kAccess))
        return false;
    if (no_space(position, encoder_read_.load()) || no_space(position, detector_read_.load())) {
        write_.fetch_and(~kAccess);
        return false;
    }

    auto& slot = slots_[position % capacity];
    std::memcpy(slot.storage.data(), pixels, size);
    slot.frame.metadata.frame_id = frame_id;
    slot.frame.metadata.capture_timestamp_us = capture_timestamp_us;
    slot.cursor = position;
    return true;
}

bool CamFramePool::increment_write() {
    auto state = write_.load();
    if (state & kClosed)
        return false;
    if (!(state & kAccess))
        throw std::logic_error("write a frame before increment_write");
    const auto position = state & kPosition;
    const auto frame_id = slots_[position % capacity].frame.metadata.frame_id;
    if (!write_.compare_exchange_strong(state, next_cursor(position)))
        return false;
    last_frame_id_ = frame_id;
    wake_readers(write_);
    return true;
}

bool CamFramePool::decrement_write() {
    auto position = write_.load();
    if (position & (kClosed | kAccess))
        return false;
    if (!write_.compare_exchange_strong(position, position | kRetreat))
        return false;

    const auto tail = previous_cursor(position);
    const auto can_retract = [position, tail](std::uint32_t reader) {
        const auto current = reader & kPosition;
        return !(reader & kSelecting) && current != position &&
               !(current == tail && (reader & kAccess));
    };
    bool retracted = false;
    if (can_retract(encoder_read_.load()) && can_retract(detector_read_.load())) {
        auto expected = position | kRetreat;
        retracted = write_.compare_exchange_strong(expected, tail);
    }
    if (!retracted)
        write_.fetch_and(~kRetreat);
    // 正在等末帧的读者需要重新检查撤回结果。
    wake_readers(write_);
    return retracted;
}

const Frame* CamFramePool::read(FrameConsumer consumer, std::uint32_t max_behind_frames) {
    if (consumer != FrameConsumer::Encoder && consumer != FrameConsumer::Detector)
        throw std::logic_error("unknown frame consumer");
    auto& cursor = consumer == FrameConsumer::Encoder ? encoder_read_ : detector_read_;
    const auto position = cursor.load();
    if (position & kAccess)
        throw std::logic_error("increment the read cursor before requesting another frame");

    const bool may_skip = max_behind_frames < capacity;
    const auto read_state = position | kAccess | (may_skip ? kSelecting : 0);
    for (;;) {
        // 选择跳读位置时，写者仍可发布新帧，但不能撤回快照中的帧。
        cursor.store(read_state);
        const auto state = write_.load();
        const auto behind = cursor_distance(state & kPosition, position);
        if (!(state & kClosed) && behind > 0 &&
            !((state & kRetreat) && (may_skip || behind == 1))) {
            const auto skipped = behind > max_behind_frames ? behind / 2 : 0;
            const auto target = (position + skipped) % kCursorModulus;
            if (may_skip)
                cursor.store(target | kAccess);
            return &slots_[target % capacity].frame;
        }

        cursor.store(position);
        if (state & kClosed)
            return nullptr;
        wait_for_write(write_, state);
    }
}

bool CamFramePool::increment_read(std::atomic<std::uint32_t>& cursor) {
    const auto state = cursor.load();
    if (!(state & kAccess))
        throw std::logic_error("read a frame before incrementing the read cursor");
    cursor.store(next_cursor(state & kPosition));
    return true;
}

bool CamFramePool::decrement_read(std::atomic<std::uint32_t>& cursor) {
    const auto position = cursor.load();
    if (position & kAccess)
        return false;
    const auto target = previous_cursor(position);
    cursor.store(position | kRetreat);
    const auto state = write_.load();
    const auto write = state & kPosition;
    const auto distance = cursor_distance(write, target);
    // 先排除写者正在覆盖目标槽，才可检查该槽中保留的帧。
    const bool retained = !(state & kClosed) && distance > 0 && distance <= capacity &&
                          !((state & kAccess) && write % capacity == target % capacity) &&
                          slots_[target % capacity].cursor == target;
    cursor.store(retained ? target : position);
    return retained;
}

bool CamFramePool::increment_encoder_read() { return increment_read(encoder_read_); }
bool CamFramePool::decrement_encoder_read() { return decrement_read(encoder_read_); }
bool CamFramePool::increment_detector_read() { return increment_read(detector_read_); }
bool CamFramePool::decrement_detector_read() { return decrement_read(detector_read_); }

std::size_t CamFramePool::size() const {
    for (;;) {
        const auto before = write_.load() & kPosition;
        const auto encoder = encoder_read_.load() & kPosition;
        const auto detector = detector_read_.load() & kPosition;
        const auto after = write_.load() & kPosition;
        if (before != after)
            continue;
        const auto encoded = cursor_distance(after, encoder);
        const auto inferred = cursor_distance(after, detector);
        // 并发采样可能观察到新读游标与旧写游标；重取一次有效水位快照。
        if (encoded <= capacity && inferred <= capacity)
            return std::max(encoded, inferred);
    }
}

void CamFramePool::close() noexcept {
    write_.fetch_or(kClosed);
    wake_readers(write_);
}

}  // namespace lingmu
