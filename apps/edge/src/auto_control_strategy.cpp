#include "auto_control_strategy.h"

#include "control_context.h"

namespace lingmu {

void AutoControlStrategy::synchronize_reset(const ControlContext& context) {
    if (input_reset_us_ != context.input_reset_us()) {
        input_reset_us_ = context.input_reset_us();
        detection_input_.reset();
    }
}

void AutoControlStrategy::consume(const DetectionResult& detection,
                                  const ControlContext& context, std::int64_t now_us) {
    synchronize_reset(context);
    const auto timestamp = detection.capture_timestamp_us;
    const bool ordered = timestamp >= input_reset_us_ &&
        (!detection_input_ || timestamp > detection_input_->capture_timestamp_us);
    if (timestamp < 0 || timestamp > now_us || !ordered ||
        now_us - timestamp >= context.parameters.detection_timeout_us)
        return;

    const auto target = select_target(detection);
    std::optional<PixelError> error;
    if (target)
        error = calculate_pixel_error(*target, detection.image_width, detection.image_height);
    detection_input_ = DetectionInput{error, timestamp};
}

Velocity AutoControlStrategy::execute(const ControlContext& context, std::int64_t now_us) {
    synchronize_reset(context);
    if (context.stopped() || !detection_input_ || !detection_input_->error ||
        now_us - detection_input_->capture_timestamp_us >= context.parameters.detection_timeout_us)
        return {};

    return {
        calculate_angular_velocity(detection_input_->error->x, context.parameters.pan_control),
        calculate_angular_velocity(detection_input_->error->y, context.parameters.tilt_control)};
}

}  // namespace lingmu
