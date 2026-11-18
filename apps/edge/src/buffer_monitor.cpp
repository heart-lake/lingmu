#include "buffer_monitor.h"

#include <nlohmann/json.hpp>

namespace lingmu {

std::string BufferMonitor::sample(std::int64_t timestamp_us) const {
    return nlohmann::json{
        {"type", "buffer_levels"}, {"version", 1}, {"timestamp_us", timestamp_us},
        {"buffers", {
            {"frames", {{"size", frames.size()}, {"capacity", FrameBuffer::capacity}}},
            {"rtp_packets", {{"size", rtp_packets.size()}, {"capacity", RtpPacketBuffer::capacity}}},
            {"detections", {{"size", detections.size()}, {"capacity", DetectionBuffer::capacity}}},
            {"manual_commands", {{"size", manual_commands.size()},
                                 {"capacity", ManualControlCommandBuffer::capacity}}}
        }}
    }.dump();
}

}  // namespace lingmu
