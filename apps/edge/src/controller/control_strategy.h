#pragma once

#include "control_math.h"

#include <cstdint>

namespace lingmu::controller {

class ControlContext;

// 单周期控制算法接口；Context 通过组合替换策略并委派计算。
// 策略不持有线程，调度、输入失效和速度提交统一由 Context 管理。
class ControlStrategy {
public:
    enum class Mode { Manual, Auto };

    virtual ~ControlStrategy() = default;

    Mode mode() const noexcept { return mode_; }
    virtual Velocity execute(ControlContext& context, std::int64_t now_us) = 0;

protected:
    explicit ControlStrategy(Mode mode) : mode_(mode) {}

private:
    const Mode mode_;
};

}  // namespace lingmu::controller
