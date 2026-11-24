#include "buffer_monitor.h"

#include <algorithm>
#include <nlohmann/json.hpp>
#include <utility>

namespace lingmu {

std::string PoolMonitor::sample(std::int64_t timestamp_us) const {
    auto consumers = nlohmann::json::array();
    const int count = frames.cnt_consumers();
    int max_frame_level = 0;
    for (int id = 0; id < count; ++id) {
        const int level = frames.water_level(id);
        consumers.push_back({{"id", id}, {"size", level}});
        max_frame_level = std::max(max_frame_level, level);
    }

    std::size_t packet_capacity;
    const int packet_level = rtp_packets.water_level(&packet_capacity);
    return nlohmann::json{
        {"type", "buffer_levels"}, {"version", 1}, {"timestamp_us", timestamp_us},
        {"frame_counts", {{"inference", detections.completed_frames()}}},
        {"buffers", {
            {"frames", {{"size", max_frame_level}, {"capacity", frames.buf_cnt()},
                        {"consumers", std::move(consumers)}}},
            {"rtp_packets", {{"size", packet_level}, {"capacity", packet_capacity}}},
            {"detections", {{"size", detections.size()}, {"capacity", DetectionRetPool::capacity}}},
            {"manual_commands", {{"size", manual_commands.size()},
                                 {"capacity", ManCtlCmdPool::capacity}}}
        }}
    }.dump();
}

}  // namespace lingmu
