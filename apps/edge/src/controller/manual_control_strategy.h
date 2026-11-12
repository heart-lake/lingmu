#pragma once

#include "control_strategy.h"

namespace lingmu::controller {

// 手动控制策略：读取 DataChannel 提交的两轴角速度，超时或越限时约束输出。
class ManualControlStrategy final : public ControlStrategy {
public:
    ManualControlStrategy() : ControlStrategy(Mode::Manual) {}

    Velocity execute(ControlContext& context, std::int64_t now_us) override;
};

}  // namespace lingmu::controller
