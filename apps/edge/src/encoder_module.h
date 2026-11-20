#pragma once
#include "CamFrame.h"
#include "rtp_packet.h"
#include "runtime.h"

namespace lingmu {
void run_encoder(CamFramePool& frames, int consumer_id, RtpPacketPool& packets,
                 RtpTimeline& timeline, Runtime& runtime);
}  // namespace lingmu
