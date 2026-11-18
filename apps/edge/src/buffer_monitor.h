#pragma once

#include "detection_buffer.h"
#include "frame_buffer.h"
#include "manual_control_command.h"
#include "rtp_packet.h"
#include <cstdint>
#include <string>

namespace lingmu {

// 监控只读四个缓冲区；每个水位独立加锁采样，不占用或消费数据。
struct BufferMonitor {
    const FrameBuffer& frames;
    const RtpPacketBuffer& rtp_packets;
    const DetectionBuffer& detections;
    const ManualControlCommandBuffer& manual_commands;

    std::string sample(std::int64_t timestamp_us) const;
};

}  // namespace lingmu
