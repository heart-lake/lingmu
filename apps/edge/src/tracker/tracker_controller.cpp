#include "tracker_controller.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <stdexcept>

namespace lingmu {

std::optional<DetectionBox> select_target(const DetectionResult& detections) {
    if (detections.target() != "person" || detections.boxes().empty())
        return std::nullopt;

    const auto& boxes = detections.boxes();
    std::size_t best_index = 0;
    for (std::size_t index = 1; index < boxes.size(); ++index) {
        // 只在分数更高时替换，保留同分时最先出现的框。
        if (boxes[index].score() > boxes[best_index].score())
            best_index = index;
    }

    return boxes[best_index];
}

PixelError calculate_pixel_error(const DetectionBox& box,
                                std::uint32_t image_width,
                                std::uint32_t image_height) {
    if (image_width == 0 || image_height == 0)
        throw std::invalid_argument(
            "pixel error requires positive image dimensions");

    // 先转 double 再相加，避免整数溢出，并保留半像素中心。
    const double center_x =
        (static_cast<double>(box.left()) + box.right()) / 2.0;
    const double center_y =
        (static_cast<double>(box.top()) + box.bottom()) / 2.0;
    return {center_x - image_width / 2.0, center_y - image_height / 2.0};
}

double calculate_angular_velocity(double error_pixels,
                                  const PControlParameters& parameters) {
    if (!std::isfinite(error_pixels) || !std::isfinite(parameters.kp) ||
        !std::isfinite(parameters.deadzone_pixels) ||
        !std::isfinite(parameters.max_speed_deg_s) || parameters.kp < 0 ||
        parameters.deadzone_pixels < 0 || parameters.max_speed_deg_s < 0)
        throw std::invalid_argument(
            "P control requires finite values and nonnegative parameters");

    if (std::abs(error_pixels) <= parameters.deadzone_pixels)
        return 0.0;

    return std::clamp(parameters.kp * error_pixels,
                      -parameters.max_speed_deg_s, parameters.max_speed_deg_s);
}

TrackerController::TrackerController(const TrackerParameters& parameters,
                                     std::int64_t now_us)
    : parameters_(parameters), last_call_us_(now_us), input_reset_us_(now_us) {
    if (now_us < 0 || parameters_.detection_timeout_us <= 0 ||
        parameters_.manual_timeout_us <= 0)
        throw std::invalid_argument("invalid tracker time or timeout");

    // 复用控制计算函数校验两轴参数。
    calculate_angular_velocity(0, parameters_.pan_control);
    calculate_angular_velocity(0, parameters_.tilt_control);
}

void TrackerController::set_control_parameters(
    const PControlParameters& pan_control,
    const PControlParameters& tilt_control) {
    // 复用启动时的校验规则；两轴都通过后再写入，失败时保留整组旧值。
    calculate_angular_velocity(0, pan_control);
    calculate_angular_velocity(0, tilt_control);
    parameters_.pan_control = pan_control;
    parameters_.tilt_control = tilt_control;
}

void TrackerController::observe_time(std::int64_t now_us) {
    if (now_us < last_call_us_)
        throw std::invalid_argument("tracker time must not move backwards");
    last_call_us_ = now_us;
}

void TrackerController::reset_inputs(std::int64_t now_us) {
    detection_input_.reset();
    manual_input_.reset();
    input_reset_us_ = now_us;
}

void TrackerController::set_mode(TrackerMode mode, std::int64_t now_us) {
    observe_time(now_us);
    if (mode != TrackerMode::Manual && mode != TrackerMode::Auto)
        throw std::invalid_argument("invalid tracker mode");
    if (mode == mode_ && !stop_active_)
        return;

    mode_ = mode;
    stop_active_ = false;
    reset_inputs(now_us);
}

void TrackerController::stop(std::int64_t now_us) {
    observe_time(now_us);
    stop_active_ = true;
    reset_inputs(now_us);
}

void TrackerController::clear_inputs(std::int64_t now_us) {
    observe_time(now_us);
    reset_inputs(now_us);
}

bool TrackerController::input_is_fresh(std::int64_t now_us) const {
    if (mode_ == TrackerMode::Auto)
        return detection_input_ && detection_input_->error &&
            now_us - detection_input_->capture_timestamp_us <
                parameters_.detection_timeout_us;
    return manual_input_ && now_us - manual_input_->received_us <
        parameters_.manual_timeout_us;
}

bool TrackerController::submit_detection(const DetectionResult& detection,
                                         std::int64_t now_us) {
    observe_time(now_us);
    if (mode_ != TrackerMode::Auto || stop_active_)
        return false;

    const auto timestamp = detection.capture_timestamp_us();
    if (timestamp < 0 || timestamp > now_us)
        throw std::invalid_argument("invalid detection capture timestamp");
    if (timestamp < input_reset_us_ ||
        (detection_input_ &&
         timestamp <= detection_input_->capture_timestamp_us) ||
        now_us - timestamp >= parameters_.detection_timeout_us)
        return false;

    const auto target = select_target(detection);
    std::optional<PixelError> error;
    if (target)
        error = calculate_pixel_error(*target,
            detection.image_width(), detection.image_height());

    detection_input_ = DetectionInput{error, timestamp};
    return true;
}

bool TrackerController::submit_manual_velocity(double pan_deg_s,
                                               double tilt_deg_s,
                                               std::int64_t now_us) {
    observe_time(now_us);
    if (mode_ != TrackerMode::Manual || stop_active_)
        return false;
    if (!std::isfinite(pan_deg_s) || !std::isfinite(tilt_deg_s))
        throw std::invalid_argument("manual velocity must be finite");

    manual_input_ = ManualInput{pan_deg_s, tilt_deg_s, now_us};
    return true;
}

TrackerVelocity TrackerController::update(std::int64_t now_us) {
    observe_time(now_us);
    if (stop_active_ || !input_is_fresh(now_us))
        return {};

    if (mode_ == TrackerMode::Auto) {
        const auto& error = *detection_input_->error;
        return {
            calculate_angular_velocity(error.x, parameters_.pan_control),
            calculate_angular_velocity(error.y, parameters_.tilt_control)};
    }

    const auto pan_limit = parameters_.pan_control.max_speed_deg_s;
    const auto tilt_limit = parameters_.tilt_control.max_speed_deg_s;
    return {
        std::clamp(manual_input_->pan_deg_s, -pan_limit, pan_limit),
        std::clamp(manual_input_->tilt_deg_s, -tilt_limit, tilt_limit)};
}

}  // namespace lingmu
