#include "manual_control_strategy.h"

#include "control_context.h"

#include <algorithm>

namespace lingmu {

Velocity ManualControlStrategy::execute(const ControlContext& context, std::int64_t now_us) {
    const auto& input = context.manual_input;
    if (context.stopped() || !input || input->received_us > now_us ||
        input->received_us < context.input_reset_us() ||
        now_us - input->received_us >= context.parameters.manual_timeout_us)
        return {};

    const auto pan_limit = context.parameters.pan_control.max_speed_deg_s;
    const auto tilt_limit = context.parameters.tilt_control.max_speed_deg_s;
    return {std::clamp(input->pan_deg_s, -pan_limit, pan_limit),
            std::clamp(input->tilt_deg_s, -tilt_limit, tilt_limit)};
}

}  // namespace lingmu
