#pragma once
#include "CamFrame.h"
#include "RtpPacket.h"
#include "runtime.h"

namespace lingmu {
class MppEncoder;
void run_encoder(MppEncoder& encoder, CamFramePool& frames, int consumer_id,
                 RtpPacketPool& packets, RtpTimeline& timeline, Runtime& runtime);
}  // namespace lingmu
