#pragma once

#include "control_math.h"
#include "DetectionResult.hpp"
#include "gimbal.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <time.h>

namespace lingmu::tracker {

timespec monotonic_time();
std::int64_t to_microseconds(const timespec& time);
void add_period(timespec& time, std::int64_t period_us);

struct ManualInput {
    double pan_deg_s;
    double tilt_deg_s;
    std::int64_t received_us;
};

// DataChannel 线程写入最新手动速度，手动策略的控制线程按周期读取。
class ManualInputBuffer {
public:
    // 速度必须有限；received_us 为接收时刻的单调时钟微秒。
    void submit(double pan_deg_s, double tilt_deg_s, std::int64_t received_us);
    std::optional<ManualInput> latest() const;
    void clear();

private:
    mutable std::mutex mutex_;
    std::optional<ManualInput> input_;
};

enum class ControlCommandType { SetMode, Stop };

struct ControlCommand {
    ControlCommandType type;
    Mode mode = Mode::Auto;
};

// DataChannel 线程提交命令，主线程取出并应用；模式请求覆盖旧请求，停止置位。
class CommandBuffer {
public:
    void request_mode(Mode mode);
    void request_stop();
    std::optional<ControlCommand> take();

private:
    mutable std::mutex mutex_;
    std::optional<Mode> pending_mode_;
    bool pending_stop_ = false;
};

// 主循环发布 DDS 最新检测；AUTO 策略读取用于控制，状态转发读取用于显示。
class DetectionBuffer {
public:
    void publish(const DetectionResult& detection);
    std::optional<DetectionResult> latest() const;

private:
    mutable std::mutex mutex_;
    std::optional<DetectionResult> latest_;
};

// 页面状态快照；各线程以原子量更新，状态发送方组装成 JSON。
struct StatusSnapshot {
    std::atomic<Mode> mode{Mode::Auto};
    std::atomic_bool stop_active{false};
    std::atomic<double> pan_deg_s{0};
    std::atomic<double> tilt_deg_s{0};
    std::atomic_bool gimbal_ready{false};
    std::atomic<double> control_rate_hz{0};
    std::atomic<std::uint64_t> updates{0};
    std::atomic<std::uint64_t> detections_received{0};
    std::atomic<std::uint64_t> detections_accepted{0};
};

// 策略共享的参数、云台、输入与输出环境；生命周期由 tracker 主流程管理。
class ControlContext {
public:
    explicit ControlContext(IGimbal& gimbal);

    ControlParameters parameters;
    std::int64_t control_period_us = 0;
    // 策略通过该抽象访问执行端；生产为串口 Gimbal 单例，测试为 Fake。
    IGimbal& gimbal;
    // 策略控制线程周期调用；未设置时不发送页面状态。
    std::function<void()> report_status;
    ManualInputBuffer manual_inputs;
    DetectionBuffer detections;
    CommandBuffer commands;
    std::atomic_bool stop_active{false};
    StatusSnapshot status;
};

}  // namespace lingmu::tracker
