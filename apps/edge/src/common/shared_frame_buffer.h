#pragma once

#include "FrameDescriptor.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace lingmu::common {

// 一个创建方、一个读取方；各实例由所属进程的单个线程调用。
// 固定保存紧密排列的 YUYV 图像，槽位访问使用跨进程互斥锁。
class SharedFrameBuffer {
public:
    static SharedFrameBuffer create(const std::string& name, std::uint32_t slot_count,
                                    std::uint32_t width, std::uint32_t height);
    // 必须在 create() 完成后打开；打开方不重新初始化或调整共享对象。
    static SharedFrameBuffer open(const std::string& name);
    ~SharedFrameBuffer();
    SharedFrameBuffer(const SharedFrameBuffer&) = delete;
    SharedFrameBuffer& operator=(const SharedFrameBuffer&) = delete;

    // 仅创建方可写；编号必须非零且递增。槽位全忙时返回 nullopt，不等待读方。
    std::optional<FrameDescriptor> try_write(std::uint64_t frame_id,
        std::int64_t capture_timestamp_us, const std::uint8_t* pixels, std::size_t size);

    // 成功后 pixels 持有独立副本，槽位已解锁；忙、过时或描述不符时返回 false。
    // false 不改写 pixels；同一实例跳过已经读取过或更旧的帧。
    bool try_read(const FrameDescriptor& descriptor, std::vector<std::uint8_t>& pixels);

private:
    struct Header;
    struct Slot;
    class SlotLock;

    SharedFrameBuffer(const std::string& name, bool create, std::uint32_t slot_count,
                      std::uint32_t width, std::uint32_t height);
    std::size_t configure_layout(const Header& header);
    Header& header() const noexcept;
    Slot& slot(std::uint32_t index) const noexcept;
    std::uint8_t* slot_pixels(Slot& current_slot) const noexcept;
    void release() noexcept;

    std::string name_;
    bool owner_ = false;
    int fd_ = -1;
    void* mapping_;
    std::size_t mapping_size_ = 0;
    std::size_t slots_offset_ = 0;
    std::size_t slot_size_ = 0;
    std::uint32_t stride_ = 0;
    std::uint32_t frame_size_ = 0;
    std::uint32_t next_slot_ = 0;
    std::uint64_t last_written_id_ = 0;
    std::uint64_t last_read_id_ = 0;
};

}  // namespace lingmu::common
