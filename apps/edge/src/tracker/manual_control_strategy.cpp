#include "manual_control_strategy.h"

#include <algorithm>
#include <spdlog/spdlog.h>

namespace lingmu::tracker {

ManualControlStrategy::~ManualControlStrategy() {
    stop();
}

void ManualControlStrategy::on_start(std::int64_t) {
    context_.manual_inputs.clear();
    spdlog::info("Manual control strategy started");
}

void ManualControlStrategy::on_stop() {
    context_.manual_inputs.clear();
    spdlog::info("Manual control strategy stopped");
}

void ManualControlStrategy::on_inputs_invalidated(std::int64_t) {
    context_.manual_inputs.clear();
    spdlog::debug("Manual inputs invalidated by gimbal state change");
}

Velocity ManualControlStrategy::compute(std::int64_t now_us, const GimbalStatus&) {
    if (context_.stop_active.load())
        return {};

    const auto input = context_.manual_inputs.latest();
    if (!input || now_us - input->received_us >=
        context_.parameters.manual_timeout_us)
        return {};

    const auto pan_limit = context_.parameters.pan_control.max_speed_deg_s;
    const auto tilt_limit = context_.parameters.tilt_control.max_speed_deg_s;
    return {
        std::clamp(input->pan_deg_s, -pan_limit, pan_limit),
        std::clamp(input->tilt_deg_s, -tilt_limit, tilt_limit)};
}

}  // namespace lingmu::tracker
