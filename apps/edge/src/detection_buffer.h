#pragma once

#include "buffer.h"
#include "detection_result.h"

#include <atomic>
#include <cstdint>
#include <utility>

namespace lingmu {

// 预览只消费最新的推理结果，独立于自动跟踪队列。
using DetectionPreviewBuffer = Buffer<DetectionResult, 1>;

class DetectionRetPool final : public Buffer<DetectionResult> {
public:
    bool publish(DetectionResult result) {
        // 每次推理都提交一条结果，未检测到目标也计一帧。
        completed_frames_.fetch_add(1, std::memory_order_relaxed);
        return Buffer<DetectionResult>::publish(std::move(result));
    }

    std::uint64_t completed_frames() const noexcept {
        return completed_frames_.load(std::memory_order_relaxed);
    }

private:
    std::atomic<std::uint64_t> completed_frames_{0};
};

}  // namespace lingmu
