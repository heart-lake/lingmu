#pragma once

#include "auto_control_strategy.h"
#include "manual_control_strategy.h"

#include <cstdint>
#include <optional>

namespace lingmu {

std::int64_t control_monotonic_us();

struct ManualInput {
    double pan_deg_s;
    double tilt_deg_s;
    std::int64_t received_us;
};

// 全部状态仅由控制线程访问；没有网络对象或额外控制工作线程。
class ControlContext final {
public:
    explicit ControlContext(ControlParameters parameters, std::int64_t start_us = 0);
    void apply_command(const ManualControlCommand& command, std::int64_t now_us);
    void consume_detection(const DetectionResult& detection, std::int64_t now_us);
    Velocity execute(std::int64_t now_us);
    void reset_inputs(std::int64_t now_us);
    ControlMode mode() const noexcept { return mode_; }
    bool stopped() const noexcept { return stopped_; }
    std::int64_t input_reset_us() const noexcept { return input_reset_us_; }

    ControlParameters parameters;
    std::optional<ManualInput> manual_input;
private:
    ControlMode mode_ = ControlMode::Auto;
    bool stopped_ = false;
    std::int64_t input_reset_us_ = 0;
    AutoControlStrategy automatic_;
    ManualControlStrategy manual_;
};

}  // namespace lingmu
