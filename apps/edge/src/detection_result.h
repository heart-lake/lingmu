#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace lingmu {

struct DetectionBox {
    std::int32_t left = 0;
    std::int32_t top = 0;
    std::int32_t right = 0;
    std::int32_t bottom = 0;
    float score = 0;
};

struct DetectionResult {
    std::uint64_t frame_id = 0;
    // CLOCK_MONOTONIC 微秒；保持采集时刻，不在推理或提交时刷新。
    std::int64_t capture_timestamp_us = 0;
    std::uint32_t image_width = 0;
    std::uint32_t image_height = 0;
    std::string target;
    std::vector<DetectionBox> boxes;
};

}  // namespace lingmu
