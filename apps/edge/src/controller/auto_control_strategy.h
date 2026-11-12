#pragma once

#include "control_math.h"
#include "control_strategy.h"

#include <cstdint>
#include <optional>

namespace lingmu::controller {

// 自动跟踪策略：选择最新有效 person 检测，按两轴 P 控制输出角速度。
class AutoControlStrategy final : public ControlStrategy {
public:
    AutoControlStrategy() : ControlStrategy(Mode::Auto) {}

    Velocity execute(ControlContext& context, std::int64_t now_us) override;

private:
    struct DetectionInput {
        std::optional<PixelError> error;
        std::int64_t capture_timestamp_us = 0;
    };

    // Context 串行调用 execute；输入边界变化时清除上一阶段的缓存。
    std::int64_t input_reset_us_ = -1;
    std::optional<DetectionInput> detection_input_;
};

}  // namespace lingmu::controller
