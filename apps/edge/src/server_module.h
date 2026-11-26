#pragma once
#include "buffer_monitor.h"
#include "detection_buffer.h"
#include "manual_control_command.h"
#include "RtpPacket.h"
#include "runtime.h"

namespace lingmu {

void run_server(RtpPacketPool& packets, ManCtlCmdPool& commands,
                DetectionPreviewBuffer& preview_detections,
                RtpTimeline& timeline, Runtime& runtime, const PoolMonitor& monitor);

}  // namespace lingmu
