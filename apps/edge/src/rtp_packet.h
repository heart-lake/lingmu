#pragma once
#include "buffer.h"
#include <cstdint>
#include <mutex>
#include <optional>
#include <rtc/common.hpp>

namespace lingmu {

inline constexpr std::uint32_t kVideoSsrc = 1;
inline constexpr std::uint8_t kVideoPayloadType = 96;
inline constexpr std::uint32_t kVideoClockRate = 90000;
inline constexpr char kVideoCname[] = "lingmu-video";

struct RtpPacket {
    rtc::binary data;
    std::uint64_t frame_id = 0;
    std::int64_t capture_timestamp_us = 0;
    bool keyframe = false;
    bool frame_start = false;
    bool frame_end = false;
};
using RtpPacketBuffer = Buffer<RtpPacket, 300>;

struct RtpAnchor {
    std::uint32_t ssrc = kVideoSsrc;
    std::int64_t capture_timestamp_us = 0;
    std::uint32_t rtp_timestamp = 0;
    std::uint32_t clock_rate = kVideoClockRate;
};

// 编码线程设置一次，连接状态不改变编码时间轴。
class RtpTimeline {
public:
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
};
}  // namespace lingmu
