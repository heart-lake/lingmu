#include "CamFrame.h"

#include <algorithm>
#include <climits>
#include <fcntl.h>
#include <linux/dma-heap.h>
#include <linux/futex.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace lingmu {

static_assert(std::atomic<std::uint32_t>::is_always_lock_free,
              "frame notification requires a lock-free 32-bit atomic");
static_assert(sizeof(std::atomic<std::uint32_t>) == 4 &&
              alignof(std::atomic<std::uint32_t>) >= 4,
              "Linux futex requires an aligned 32-bit word");

CamFramePool::CamFramePool(int consumer_cnt)
    : read_indices_(consumer_cnt) {
    for (auto& read_index : read_indices_)
        std::atomic_init(&read_index, 0);

    fd_heap_ = ::open("/dev/dma_heap/system-uncached", O_RDWR | O_CLOEXEC);
}

CamFramePool::~CamFramePool() {
    for (int fd : buffer_fds_)
        ::close(fd);
    ::close(fd_heap_);
}

std::vector<int> CamFramePool::set_pool(int buf_cnt, int len) {
    buffer_fds_.reserve(buf_cnt);
    container_.resize(buf_cnt);

    // 保持游标模数为槽数的整数倍，回绕前后按槽数取模仍连续。
    const int ring_size = std::max(buf_cnt, 1);
    cursor_modulus_ = INT_MAX / ring_size * ring_size;

    for (int index = 0; index < buf_cnt; ++index) {
        dma_heap_allocation_data allocation{};
        allocation.len = len;
        allocation.fd_flags = O_RDWR | O_CLOEXEC;
        ::ioctl(fd_heap_, DMA_HEAP_IOCTL_ALLOC, &allocation);
        buffer_fds_.push_back(static_cast<int>(allocation.fd));
    }
    return buffer_fds_;
}

int CamFramePool::next_index(int index) const noexcept {
    return index + 1 == cursor_modulus_ ? 0 : index + 1;
}

int CamFramePool::cursor_distance(int end, int begin) const noexcept {
    return end >= begin ? end - begin : cursor_modulus_ - begin + end;
}

int CamFramePool::register_consumer() {
    // 线程启动前完成注册，运行期间参加回收的消费者集合固定。
    const int id = registered_consumer_count_++;
    read_indices_[id].store(write_index_.load(std::memory_order_relaxed), std::memory_order_relaxed);
    return id;
}

int CamFramePool::water_level(int consumer_id) const {
    const int read = read_indices_[consumer_id].load(std::memory_order_acquire);
    const int write = write_index_.load(std::memory_order_acquire);
    return std::min(cursor_distance(write, read), static_cast<int>(buf_cnt()));
}

int CamFramePool::cnt_consumers() {
    return registered_consumer_count_;
}

void CamFramePool::input_put(const CamFrame& frame) {
    if (closed())
        return;

    const int write = write_index_.load(std::memory_order_relaxed);
    container_[write % buf_cnt()] = frame;
    write_index_.store(next_index(write), std::memory_order_release);
    wake_consumers();
}

const CamFrame& CamFramePool::output_get(int consumer_id, std::uint32_t max_behind_frames) {
    auto& read_index = read_indices_[consumer_id];
    int read = read_index.load(std::memory_order_relaxed);
    for (;;) {
        // 先采样通知序号，避免错过检查游标到睡眠之间的发布或关闭。
        const auto observed = notification_.load(std::memory_order_acquire);
        if (closed())
            return end_frame_;
        const int behind = cursor_distance(write_index_.load(std::memory_order_acquire), read);
        if (behind != 0) {
            if (static_cast<std::uint32_t>(behind) > max_behind_frames) {
                const auto advanced = static_cast<std::int64_t>(read) + behind - 1;
                read = static_cast<int>(advanced % cursor_modulus_);
                // 回收方可处理被跳过的帧，当前帧仍由读游标保护。
                read_index.store(read, std::memory_order_release);
            }
            return container_[read % buf_cnt()];
        }

        ::syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(&notification_),
                  FUTEX_WAIT_PRIVATE, observed, nullptr, nullptr, 0);
    }
}

void CamFramePool::output_put(int consumer_id) {
    auto& read = read_indices_[consumer_id];
    read.store(next_index(read.load(std::memory_order_relaxed)), std::memory_order_release);
}

int CamFramePool::cnt_need_to_recycle() {
    const int recycled = recycle_index_.load(std::memory_order_relaxed);
    const int write = write_index_.load(std::memory_order_relaxed);
    int count = cursor_distance(write, recycled);
    for (int id = 0; id < registered_consumer_count_; ++id) {
        const int read = read_indices_[id].load(std::memory_order_acquire);
        count = std::min(count, cursor_distance(read, recycled));
    }
    return count;
}

CamFrame& CamFramePool::recycle_one() {
    const int recycled = recycle_index_.load(std::memory_order_relaxed);
    auto& frame = container_[recycled % buf_cnt()];
    recycle_index_.store(next_index(recycled), std::memory_order_relaxed);
    return frame;
}

bool CamFramePool::closed() const {
    return closed_.load(std::memory_order_acquire);
}

void CamFramePool::close() {
    if (closed_.exchange(true, std::memory_order_acq_rel))
        return;

    wake_consumers();
}

void CamFramePool::wake_consumers() noexcept {
    notification_.fetch_add(1, std::memory_order_release);
    ::syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(&notification_),
              FUTEX_WAKE_PRIVATE, INT_MAX, nullptr, nullptr, 0);
}

}  // namespace lingmu
