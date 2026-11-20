#include "control_context.h"

#include <algorithm>
#include <chrono>

namespace lingmu {

std::int64_t control_monotonic_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

ControlContext::ControlContext(ControlParameters initial, std::int64_t start_us)
    : parameters(initial), input_reset_us_(start_us) {}

void ControlContext::reset_inputs(std::int64_t now_us) {
    manual_input.reset();
    input_reset_us_ = now_us;
}

void ControlContext::apply_command(const ManualControlCommand& command) {
    switch (command.type) {
    case ManualControlCommandType::Mode:
        if (command.mode != mode_)
            reset_inputs(std::max(input_reset_us_, command.received_us));
        mode_ = command.mode;
        manual_input.reset();
        stopped_ = false;
        break;
    case ManualControlCommandType::Stop:
        manual_input.reset();
        stopped_ = true;
        break;
    case ManualControlCommandType::Manual:
        manual_input = ManualInput{command.pan_deg_s, command.tilt_deg_s, command.received_us};
        stopped_ = false;
        break;
    case ManualControlCommandType::SetParameters:
        // 持久化由控制线程在调用此纯算法对象前完成。
        parameters.pan_control = command.parameters.pan;
        parameters.tilt_control = command.parameters.tilt;
        break;
    }
}

void ControlContext::consume_detection(const DetectionResult& detection, std::int64_t now_us) {
    automatic_.consume(detection, *this, now_us);
}

Velocity ControlContext::execute(std::int64_t now_us) {
    return mode_ == ControlMode::Auto ? automatic_.execute(*this, now_us) :
                                       manual_.execute(*this, now_us);
}

}  // namespace lingmu
