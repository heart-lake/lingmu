#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

namespace lingmu {

inline constexpr std::uint32_t kVideoSsrc = 1;
inline constexpr std::uint8_t kVideoPayloadType = 96;
inline constexpr std::uint32_t kVideoClockRate = 90000;
inline constexpr char kVideoCname[] = "lingmu-video";
inline constexpr std::size_t kPlayoutDelayExtensionSize = 8;
// 分片在协商前产生，给扩展预留空间，RTP 整包仍最多 1212 字节。
inline constexpr std::size_t kRtpPayloadCapacity = 1200 - kPlayoutDelayExtensionSize;

// data 指向映射区内的 RTP 头，payload 指向可选扩展之后的单 NAL 或 FU-A。
// sn、timestamp 和 ssrc 为网络字节序，引用和指针有效至对应的 output_put()。
struct RtpPacket {
    std::uint8_t cc : 4;
    std::uint8_t x : 1;
    std::uint8_t p : 1;
    std::uint8_t v : 2;
    std::uint8_t pt : 7;
    std::uint8_t m : 1;
    std::uint16_t sn;
    std::uint32_t timestamp;
    std::uint32_t ssrc;
    const std::uint8_t* payload;
    const std::byte* data;
    std::size_t size;
    std::int64_t capture_timestamp_us;
    bool keyframe;
    bool frame_start;
};

// data 指向 MPP 映射中的起始码，size 包含起始码。每帧首个 NALU 的
// offset 给出它在 DMA-BUF 中的起点，其余 NALU 可由同一映射的指针差定位。
// 一个 FU-A 使用同一 NALU，fragment_offset 相对一字节 NAL 头之后的正文。
struct NALUwithStartCode {
    void* data;
    std::size_t size;
    std::size_t offset = 0;
    std::uint32_t timestamp = 0;
    std::int64_t capture_timestamp_us = 0;
    bool keyframe = false;
    bool frame_end = true;
    std::size_t fragment_offset = 0;
    std::size_t fragment_size = 0;
    std::uint8_t prefix_size = 4;
    std::uint8_t nal_header = 0;
};

struct RtpAnchor {
    std::uint32_t ssrc = kVideoSsrc;
    std::int64_t capture_timestamp_us = 0;
    std::uint32_t rtp_timestamp = 0;
    std::uint32_t clock_rate = kVideoClockRate;
};

class RtpTimeline {
public:
    void request_keyframe() noexcept { keyframe_requested_.store(true, std::memory_order_relaxed); }
    bool take_keyframe_request() noexcept {
        return keyframe_requested_.exchange(false, std::memory_order_relaxed);
    }
    void initialize(std::int64_t capture_us, std::uint32_t rtp_timestamp) {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!anchor_)
            anchor_ = RtpAnchor{kVideoSsrc, capture_us, rtp_timestamp, kVideoClockRate};
    }
    std::optional<RtpAnchor> anchor() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return anchor_;
    }
private:
    mutable std::mutex mutex_;
    std::optional<RtpAnchor> anchor_;
    std::atomic<bool> keyframe_requested_{false};
};

// 单生产者，各消费者从编号 0 起独立按序读取。未归还的包会占用编码槽。
class RtpPacketPool {
public:
    explicit RtpPacketPool(std::size_t consumers = 1);
    ~RtpPacketPool();
    RtpPacketPool(const RtpPacketPool&) = delete;
    RtpPacketPool& operator=(const RtpPacketPool&) = delete;

    // 启动时调用一次。返回借用的 fd，按下标循环提交给 MPP。
    std::vector<int> set_pool(int buf_cnt, int len);
    // 默认消费者的待取包数，可同时读取以包计数的容量。
    int water_level(std::size_t* capacity = nullptr) const;
    void wait_for_data(std::chrono::milliseconds timeout);
    std::size_t buf_cnt() const noexcept { return slots_.size(); }

    // 编码前等待下一个物理槽。空编码输出沿用本槽。
    void input_get();
    // 每个 RTP 包调用一次。帧末发布整帧，使消费者可直接逐包发送。
    void input_put(const NALUwithStartCode& payload);
    // 每个消费者同时借用一个包。关闭时返回 data 为空的结束标记。
    // playout_delay_id 为协商的单字节扩展编号，0 表示使用基本 RTP 头。
    const RtpPacket& output_get(std::size_t consumer = 0, std::uint8_t playout_delay_id = 0);
    void output_put(std::size_t consumer = 0);
    void close();

private:
    struct Part {
        std::size_t body_offset;
        std::size_t body_size;
        std::uint16_t sequence;
        std::uint8_t fu_indicator;
        std::uint8_t fu_header;
    };
    struct Slot {
        int fd;
        std::uint8_t* mapping;
        std::vector<Part> parts;
        std::uint32_t timestamp;
        std::int64_t capture_timestamp_us;
        std::size_t readers;
        bool keyframe;
        bool borrowed;
    };
    struct Reader {
        std::size_t slot = 0;
        std::size_t part = 0;
        std::size_t pending = 0;
        RtpPacket packet{};
        std::array<std::uint8_t, 14 + kPlayoutDelayExtensionSize> saved{};
    };

    std::vector<Slot> slots_;
    std::vector<Reader> readers_;
    std::size_t page_size_ = 0;
    std::size_t mapping_size_ = 0;
    std::size_t write_slot_ = 0;
    std::uintptr_t producer_base_ = 0;
    std::uint16_t sequence_;
    std::size_t packet_capacity_ = 300;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    bool closed_ = false;
    const RtpPacket end_packet_{};
};

}  // namespace lingmu
