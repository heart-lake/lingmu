#pragma once
#include "CamFrame.h"
#include "RtpPacket.h"
#include "runtime.h"

namespace lingmu {
class MppEncoder;
class DetectionRetPool;
void run_encoder(MppEncoder& encoder, CamFramePool& frames, int consumer_id,
                 RtpPacketPool& packets, RtpTimeline& timeline, DetectionRetPool& detections,
                 Runtime& runtime);
}  // namespace lingmu
