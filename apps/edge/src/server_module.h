#pragma once
#include "buffer_monitor.h"
#include "manual_control_command.h"
#include "rtp_packet.h"
#include "runtime.h"

namespace lingmu {

void run_server(RtpPacketBuffer& packets, ManualControlCommandBuffer& commands,
                RtpTimeline& timeline, Runtime& runtime, const BufferMonitor& monitor);

}  // namespace lingmu
