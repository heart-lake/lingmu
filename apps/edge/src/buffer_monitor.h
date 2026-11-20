#pragma once

#include "CamFrame.h"
#include "detection_buffer.h"
#include "manual_control_command.h"
#include "rtp_packet.h"
#include <cstdint>
#include <string>

namespace lingmu {

// 读取各缓冲区的水位和累计推理帧数。
struct PoolMonitor {
    CamFramePool& frames;
    const RtpPacketPool& rtp_packets;
    const DetectionRetPool& detections;
    const ManCtlCmdPool& manual_commands;

    std::string sample(std::int64_t timestamp_us) const;
};

}  // namespace lingmu
