#include "buffer_monitor.h"

#include <nlohmann/json.hpp>

namespace lingmu {

std::string PoolMonitor::sample(std::int64_t timestamp_us) const {
    return nlohmann::json{
        {"type", "buffer_levels"}, {"version", 1}, {"timestamp_us", timestamp_us},
        {"buffers", {
            {"frames", {{"size", frames.size()}, {"capacity", CamFramePool::capacity}}},
            {"rtp_packets", {{"size", rtp_packets.size()}, {"capacity", RtpPacketPool::capacity}}},
            {"detections", {{"size", detections.size()}, {"capacity", DetectionRetPool::capacity}}},
            {"manual_commands", {{"size", manual_commands.size()},
                                 {"capacity", ManCtlCmdPool::capacity}}}
        }}
    }.dump();
}

}  // namespace lingmu
