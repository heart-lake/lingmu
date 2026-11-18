#pragma once

#include "control_strategy.h"

#include <optional>

namespace lingmu {

struct DetectionInput {
    std::optional<PixelError> error;
    std::int64_t capture_timestamp_us = 0;
};

// 每个 FIFO 结果独立接纳；控制周期使用最后一个有效输入。
class AutoControlStrategy final : public ControlStrategy {
public:
    void consume(const DetectionResult& detection, const ControlContext& context,
                 std::int64_t now_us);
    Velocity execute(const ControlContext& context, std::int64_t now_us) override;
private:
    void synchronize_reset(const ControlContext& context);
    std::int64_t input_reset_us_ = -1;
    std::optional<DetectionInput> detection_input_;
};

}  // namespace lingmu
