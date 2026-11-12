#include "control_math.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <stdexcept>

namespace lingmu::controller {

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
    const auto width = box.right() - double(box.left());
    const auto height = box.bottom() - double(box.top());
    if (box.left() < 0 || box.top() < 0 || box.right() > std::int64_t(image_width) ||
        box.bottom() > std::int64_t(image_height) || width <= 0 || height <= 0)
        throw std::invalid_argument("detection box must be inside the image");

    const auto center_x = (double(box.left()) + box.right()) / 2;
    const auto center_y = (double(box.top()) + box.bottom()) / 2;
    return {center_x - image_width / 2, center_y - image_height / 2};
}

double calculate_angular_velocity(double error_pixels,
                                  const PControlParameters& parameters) {
    if (!std::isfinite(error_pixels) || !std::isfinite(parameters.kp) ||
        !std::isfinite(parameters.deadzone_pixels) ||
        !std::isfinite(parameters.max_speed_deg_s) ||
        parameters.deadzone_pixels < 0 || parameters.max_speed_deg_s < 0)
        throw std::invalid_argument(
            "P control requires finite values and nonnegative deadzone and speed limit");

    if (std::abs(error_pixels) <= parameters.deadzone_pixels)
        return 0.0;

    return std::clamp(parameters.kp * error_pixels,
                      -parameters.max_speed_deg_s, parameters.max_speed_deg_s);
}

}  // namespace lingmu::controller
