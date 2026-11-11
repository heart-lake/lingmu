#pragma once

#include "DetectionResult.hpp"

#include <cstdint>
#include <optional>

namespace lingmu::tracker {

enum class Mode { Manual, Auto };

struct PixelError {
    double x;  // 相对画面中心，向右为正，单位为像素。
    double y;  // 相对画面中心，向下为正，单位为像素。
};

// 单轴参数；横向、纵向分别提供各自的一组数值。
struct PControlParameters {
    double kp;  // 比例系数，单位为度 / (秒 * 像素)；负数反转输出方向。
    double deadzone_pixels;
    double max_speed_deg_s;  // 最大角速度，单位为度 / 秒。
};

struct ControlParameters {
    PControlParameters pan_control;
    PControlParameters tilt_control;
    std::int64_t detection_timeout_us;
    std::int64_t manual_timeout_us;
};

// 两轴角速度指令，单位为度 / 秒。
struct Velocity {
    double pan_deg_s;
    double tilt_deg_s;
};

// 输入为 detector 已过滤、裁剪并经 NMS 去重的有效检测框。
// 选择最高评分的 person 框，同分取第一个；无人或其他类别返回 nullopt。
std::optional<DetectionBox> select_target(const DetectionResult& detections);

// box 已由 detector 裁剪到画面范围；宽高必须为正。
// 返回框中心与画面中心的偏差，保留可能出现的半像素。
PixelError calculate_pixel_error(const DetectionBox& box,
                                 std::uint32_t image_width,
                                 std::uint32_t image_height);

// 输入偏差与三个参数必须有限；死区、速度上限必须非负，否则抛出 invalid_argument。
// 死区包含边界；输出为度 / 秒，方向由 Kp 与像素偏差共同决定。
double calculate_angular_velocity(double error_pixels,
                                  const PControlParameters& parameters);

}  // namespace lingmu::tracker
