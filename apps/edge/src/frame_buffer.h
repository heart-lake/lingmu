#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace lingmu {

struct FrameMetadata {
    std::uint64_t frame_id = 0;
    std::int64_t capture_timestamp_us = 0;
    std::uint32_t image_width = 0;
    std::uint32_t image_height = 0;
    std::uint32_t stride = 0;
    std::size_t data_size = 0;
};

struct Frame {
    const std::uint8_t* data = nullptr;
    FrameMetadata metadata;
};

enum class FrameConsumer : std::size_t { Encoder = 0, Detector = 1 };

struct FrameSlot {
    std::vector<std::uint8_t> storage;
    Frame frame;
    // 标记哪一次写入占用了该槽位，用于判断旧帧能否回读。
    std::uint32_t cursor = UINT32_MAX;
};

// 单生产者、两个固定消费者，各自只能由一个线程操作；每个消费者最多持有一帧。
// 固定300个预分配YUYV槽位，满时丢弃新帧，两个消费者独立读取。
class CamFramePool {
public:
    static constexpr std::size_t capacity = 300;
    CamFramePool(std::uint32_t width, std::uint32_t height);
    CamFramePool(const CamFramePool&) = delete;
    CamFramePool& operator=(const CamFramePool&) = delete;
    // write只复制数据；满或关闭返回false。成功后由写线程调用increment_write发布。
    bool write(std::uint64_t frame_id, std::int64_t capture_timestamp_us,
               const std::uint8_t* pixels, std::size_t size);
    bool increment_write();
    // 撤回末帧。关闭、写入待提交、任何读者在选择跳读位置或已读到末帧时返回false。
    bool decrement_write();

    // 空时阻塞，关闭返回nullptr；指针有效至对应读游标加一。
    // 已发布的积压超过阈值时，先跳过积压的一半（向下取整）。
    const Frame* read(FrameConsumer consumer, std::uint32_t max_behind_frames = capacity);
    bool increment_encoder_read();
    bool increment_detector_read();
    // 回退一帧。读取中、历史已被覆盖、同槽写入中或关闭时返回false。
    bool decrement_encoder_read();
    bool decrement_detector_read();
    // 监控用水位，分别采样两个读游标，取较大积压；并发回退时是近似值。
    std::size_t size() const;
    void close() noexcept;
private:
    bool increment_read(std::atomic<std::uint32_t>& cursor);
    bool decrement_read(std::atomic<std::uint32_t>& cursor);
    std::array<FrameSlot, capacity> slots_;
    // 高位记录关闭和正在进行的操作，低位记录位置；每个游标由对应线程移动。
    alignas(64) std::atomic<std::uint32_t> write_{0};
    alignas(64) std::atomic<std::uint32_t> encoder_read_{0};
    alignas(64) std::atomic<std::uint32_t> detector_read_{0};
    // 仅由生产者访问。
    std::uint64_t last_frame_id_ = 0;
};

}  // namespace lingmu
