#pragma once
#include "frame_buffer.h"
#include "rtp_packet.h"
#include "runtime.h"

namespace lingmu {
void run_encoder(CamFramePool& frames, RtpPacketPool& packets,
                 RtpTimeline& timeline, Runtime& runtime);
}  // namespace lingmu
