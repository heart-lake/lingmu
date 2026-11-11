#pragma once

#include "threaded_control_strategy.h"

namespace lingmu::tracker {

// 手动控制策略：读取 DataChannel 提交的两轴角速度，超时或越限时约束输出。
class ManualControlStrategy final : public ThreadedControlStrategy {
public:
    using ThreadedControlStrategy::ThreadedControlStrategy;

    // 派生类析构先完整停止策略，避免控制线程在派生类销毁后调用其钩子。
    ~ManualControlStrategy() override;

    Mode mode() const noexcept override { return Mode::Manual; }

protected:
    void on_start(std::int64_t now_us) override;
    void on_stop() override;
    void on_inputs_invalidated(std::int64_t now_us) override;
    Velocity compute(std::int64_t now_us,
                     const GimbalStatus& gimbal_status) override;
};

}  // namespace lingmu::tracker
