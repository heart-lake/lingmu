#pragma once

#include "control_context.h"
#include "control_strategy.h"

#include <atomic>
#include <cstdint>
#include <thread>

namespace lingmu::tracker {

// 策略通用骨架：execute() 持有控制线程，按控制周期调用 compute()。
// 骨架统一处理周期调度、Gimbal 输入版本失效、状态快照、周期状态上报与日志；
// 子类只实现本模式的初始化、收尾与角速度计算。
class ThreadedControlStrategy : public ControlStrategy {
public:
    explicit ThreadedControlStrategy(ControlContext& context);
    ~ThreadedControlStrategy() override;

    ThreadedControlStrategy(const ThreadedControlStrategy&) = delete;
    ThreadedControlStrategy& operator=(const ThreadedControlStrategy&) = delete;

    void start(std::int64_t now_us) final;
    void execute() final;
    void stop() final;

protected:
    virtual void on_start(std::int64_t now_us) = 0;
    virtual void on_stop() = 0;
    // Gimbal 失联恢复或本地故障使旧输入失效时清空本模式输入。
    virtual void on_inputs_invalidated(std::int64_t now_us) = 0;
    virtual Velocity compute(std::int64_t now_us,
                             const GimbalStatus& gimbal_status) = 0;

    ControlContext& context_;

private:
    void run();

    std::thread worker_;
    std::atomic_bool stopping_{false};
    std::atomic_bool running_{false};
    std::uint64_t observed_generation_ = 0;
    bool generation_seen_ = false;
};

}  // namespace lingmu::tracker
