#pragma once

#include "buffer.h"
#include "parameter_protocol.h"

#include <cstdint>
#include <string>

namespace lingmu {

enum class ControlMode { Manual, Auto };
enum class ManualControlCommandType { Mode, Stop, Manual, SetParameters };

struct ManualControlCommand {
    ManualControlCommandType type;
    ControlMode mode = ControlMode::Auto;
    double pan_deg_s = 0;
    double tilt_deg_s = 0;
    std::int64_t received_us = 0;
    TunableParameters parameters{};
};

using ManualControlCommandBuffer = Buffer<ManualControlCommand>;

// 网络线程只解码并排队；无效消息抛出异常，由调用者终止整个运行时。
ManualControlCommand parse_control_command(const std::string& text,
                                           std::int64_t received_us);

}  // namespace lingmu
