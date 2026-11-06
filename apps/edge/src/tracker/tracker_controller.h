#pragma once

#include "DetectionResult.hpp"

#include <cstdint>
#include <optional>

namespace lingmu {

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

// 输入为 detector 已过滤、裁剪并经 NMS 去重的有效检测框。
// 选择最高评分的 person 框，同分取第一个；无人或其他类别返回 nullopt。
// 返回框的副本；图像尺寸不参与选择，不保存历史目标，也不执行通信。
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

enum class TrackerMode { Manual, Auto };

struct TrackerParameters {
    PControlParameters pan_control;
    PControlParameters tilt_control;
    std::int64_t detection_timeout_us;
    std::int64_t manual_timeout_us;
};

// 两轴角速度指令，单位为度 / 秒。
struct TrackerVelocity {
    double pan_deg_s;
    double tilt_deg_s;
};

// 由一个线程串行调用；now_us 为同一板端单调时钟的非负微秒数。
// 所有调用的 now_us 必须非递减；时间用于判断输入时效与先后顺序。
class TrackerController {
public:
    TrackerController(const TrackerParameters& parameters, std::int64_t now_us);

    TrackerMode mode() const noexcept { return mode_; }
    bool stop_active() const noexcept { return stop_active_; }

    // 返回当前参数的副本；修改副本不会改变控制器。
    TrackerParameters parameters() const noexcept { return parameters_; }
    // 两轴参数全部有限且死区、速度上限非负才更新；非法值抛出 invalid_argument。
    // 主循环在 update() 前调用，下一次计算生效，不清除输入或改变模式。
    void set_control_parameters(const PControlParameters& pan_control,
                                const PControlParameters& tilt_control);

    // 切换模式或解除停止时清除旧输入，记录时刻以拒绝旧检测。
    // 同一模式的重复请求不打断控制；显式选择模式可以解除停止。
    void set_mode(TrackerMode mode, std::int64_t now_us);
    void stop(std::int64_t now_us);
    // 执行链路失效或重连时丢弃旧输入，保留模式、参数与显式停止状态。
    void clear_inputs(std::int64_t now_us);

    // 返回是否接纳输入；空框也是有效检测，会清除当前运动输入。
    // 非当前模式、停止期间、过期或乱序检测均被忽略。
    bool submit_detection(const DetectionResult& detection,
                          std::int64_t now_us);
    bool submit_manual_velocity(double pan_deg_s, double tilt_deg_s,
                                std::int64_t now_us);

    // 返回本周期的两轴角速度；无有效输入或显式停止时返回零速度。
    TrackerVelocity update(std::int64_t now_us);

private:
    struct DetectionInput {
        std::optional<PixelError> error;
        std::int64_t capture_timestamp_us;
    };

    struct ManualInput {
        double pan_deg_s;
        double tilt_deg_s;
        std::int64_t received_us;
    };

    void observe_time(std::int64_t now_us);
    void reset_inputs(std::int64_t now_us);
    bool input_is_fresh(std::int64_t now_us) const;

    TrackerParameters parameters_;
    TrackerMode mode_ = TrackerMode::Manual;
    bool stop_active_ = false;
    std::int64_t last_call_us_;
    std::int64_t input_reset_us_;
    std::optional<DetectionInput> detection_input_;
    std::optional<ManualInput> manual_input_;
};

}  // namespace lingmu
