#pragma once
#include "RtpPacket.h"
#include "runtime.h"

namespace lingmu {

void run_server(RtpPacketPool& packets, RtpTimeline& timeline, Runtime& runtime);

}  // namespace lingmu
