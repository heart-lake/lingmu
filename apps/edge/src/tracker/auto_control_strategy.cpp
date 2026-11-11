#include "auto_control_strategy.h"

#include <spdlog/spdlog.h>

namespace lingmu::tracker {

AutoControlStrategy::~AutoControlStrategy() {
    stop();
}

void AutoControlStrategy::on_start(std::int64_t now_us) {
    input_reset_us_ = now_us;
    detection_input_.reset();
    spdlog::info("Auto control strategy started");
}

void AutoControlStrategy::on_stop() {
    detection_input_.reset();
    spdlog::info("Auto control strategy stopped");
}

void AutoControlStrategy::on_inputs_invalidated(std::int64_t now_us) {
    input_reset_us_ = now_us;
    detection_input_.reset();
    spdlog::debug("Auto inputs invalidated by gimbal state change");
}

Velocity AutoControlStrategy::compute(std::int64_t now_us,
                                      const GimbalStatus&) {
    if (const auto detection = context_.detections.latest()) {
        const auto timestamp = detection->capture_timestamp_us();
        const auto timeout = context_.parameters.detection_timeout_us;
        const bool ordered = timestamp >= input_reset_us_ &&
            (!detection_input_ ||
             timestamp > detection_input_->capture_timestamp_us);
        // 采集时间与控制时钟同为 CLOCK_MONOTONIC；未来或乱序样本按无效处理。
        if (timestamp >= 0 && timestamp <= now_us && ordered &&
            now_us - timestamp < timeout) {
            const auto target = select_target(*detection);
            std::optional<PixelError> error;
            if (target)
                error = calculate_pixel_error(*target,
                    detection->image_width(), detection->image_height());
            detection_input_ = DetectionInput{error, timestamp};
            context_.status.detections_accepted.fetch_add(1);
        }
    }

    if (context_.stop_active.load() || !detection_input_)
        return {};

    const auto& input = *detection_input_;
    if (now_us - input.capture_timestamp_us >=
        context_.parameters.detection_timeout_us)
        return {};
    if (!input.error)
        return {};

    return {
        calculate_angular_velocity(input.error->x,
                                   context_.parameters.pan_control),
        calculate_angular_velocity(input.error->y,
                                   context_.parameters.tilt_control)};
}

}  // namespace lingmu::tracker
