#pragma once

#include "control_math.h"

#include <cstdint>

namespace lingmu::tracker {

// 两种控制模式的策略接口。主线程按 开始 → 执行 → 结束 驱动一个策略，
// 切换模式时先完整结束旧策略，再开始并执行新策略；同一时刻只有一个策略执行。
class ControlStrategy {
public:
    virtual ~ControlStrategy() = default;

    // 进入该模式时初始化业务状态；now_us 为板端单调时钟微秒。
    virtual void start(std::int64_t now_us) = 0;
    // 启动持续控制过程；内部持有控制线程，直到 stop() 被调用。
    virtual void execute() = 0;
    // 停止控制线程并执行收尾；返回后该策略不再输出角速度。
    virtual void stop() = 0;

    virtual Mode mode() const noexcept = 0;
};

}  // namespace lingmu::tracker
