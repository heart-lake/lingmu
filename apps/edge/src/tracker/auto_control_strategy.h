#pragma once

#include "control_math.h"
#include "threaded_control_strategy.h"

#include <cstdint>
#include <optional>

namespace lingmu::tracker {

// 自动跟踪策略：选择最新有效 person 检测，按两轴 P 控制输出角速度。
class AutoControlStrategy final : public ThreadedControlStrategy {
public:
    using ThreadedControlStrategy::ThreadedControlStrategy;

    // 派生类析构先完整停止策略，避免控制线程在派生类销毁后调用其钩子。
    ~AutoControlStrategy() override;

    Mode mode() const noexcept override { return Mode::Auto; }

protected:
    void on_start(std::int64_t now_us) override;
    void on_stop() override;
    void on_inputs_invalidated(std::int64_t now_us) override;
    Velocity compute(std::int64_t now_us,
                     const GimbalStatus& gimbal_status) override;

private:
    struct DetectionInput {
        std::optional<PixelError> error;
        std::int64_t capture_timestamp_us = 0;
    };

    // 仅控制线程在两次失效事件之间访问。
    std::int64_t input_reset_us_ = 0;
    std::optional<DetectionInput> detection_input_;
};

}  // namespace lingmu::tracker
