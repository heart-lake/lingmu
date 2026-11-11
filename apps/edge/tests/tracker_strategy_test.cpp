#include "auto_control_strategy.h"
#include "control_context.h"
#include "control_math.h"
#include "manual_control_strategy.h"
#include "gimbal.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <mutex>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;
using lingmu::DetectionBox;
using lingmu::DetectionResult;
using lingmu::tracker::AutoControlStrategy;
using lingmu::tracker::ControlContext;
using lingmu::tracker::GimbalStatus;
using lingmu::tracker::ManualControlStrategy;
using lingmu::tracker::Mode;
using lingmu::tracker::Velocity;
using lingmu::tracker::IGimbal;

void expect(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

// 记录输出序列；ready 与 input_generation 可在线程间调整。
class FakeGimbal final : public IGimbal {
public:
    bool set_velocity(double pan, double tilt,
                      std::optional<std::uint64_t>) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        outputs.push_back({pan, tilt});
        signal_.notify_all();
        return true;
    }

    GimbalStatus status() const override {
        const std::lock_guard<std::mutex> lock(mutex_);
        GimbalStatus status;
        status.ready = ready_;
        status.input_generation = generation_;
        return status;
    }

    void set_ready(bool ready) {
        const std::lock_guard<std::mutex> lock(mutex_);
        ready_ = ready;
    }

    void invalidate_inputs() {
        const std::lock_guard<std::mutex> lock(mutex_);
        ++generation_;
    }

    void reset_outputs() {
        const std::lock_guard<std::mutex> lock(mutex_);
        outputs.clear();
    }

    std::vector<Velocity> outputs;
    mutable std::mutex mutex_;
    std::condition_variable signal_;
    bool ready_ = true;
    std::uint64_t generation_ = 0;
};

class Watcher {
public:
    explicit Watcher(FakeGimbal& gimbal) : gimbal_(gimbal) {}

    // 等待出现一条满足条件的输出；超时返回 false。
    bool wait_for(const std::function<bool(const Velocity&)>& condition,
                  std::chrono::milliseconds timeout = 2s) {
        std::unique_lock<std::mutex> lock(gimbal_.mutex_);
        return gimbal_.signal_.wait_for(lock, timeout, [&] {
            return std::any_of(gimbal_.outputs.begin(), gimbal_.outputs.end(),
                               [&](const Velocity& velocity) {
                                   return condition(velocity);
                               });
        });
    }

    Velocity last() {
        const std::lock_guard<std::mutex> lock(gimbal_.mutex_);
        return gimbal_.outputs.back();
    }

private:
    FakeGimbal& gimbal_;
};

void configure_context(ControlContext& context) {
    context.control_period_us = 1000;  // 测试使用 1ms 控制周期。
    context.parameters = {
        {0.4, 5, 60},
        {-0.2, 5, 20},
        200000,   // detection_timeout_us
        100000,   // manual_timeout_us
    };
}

DetectionResult make_detection(std::uint64_t frame_id,
                               std::int64_t capture_timestamp_us,
                               DetectionBox box) {
    DetectionResult detection;
    detection.frame_id(frame_id);
    detection.capture_timestamp_us(capture_timestamp_us);
    detection.image_width(640);
    detection.image_height(480);
    detection.target("person");
    detection.boxes({box});
    return detection;
}

void check_mode_alternation() {
    FakeGimbal gimbal;
    ControlContext context{gimbal};
    configure_context(context);
    Watcher watcher(gimbal);
    AutoControlStrategy auto_strategy{context};
    ManualControlStrategy manual_strategy{context};

    const auto now = lingmu::tracker::to_microseconds(
        lingmu::tracker::monotonic_time());

    // a 开始 执行 结束。
    auto_strategy.start(now);
    auto_strategy.execute();
    context.manual_inputs.submit(20, -20, now);
    std::this_thread::sleep_for(30ms);
    auto_strategy.stop();
    expect(watcher.wait_for([](const Velocity& v) {
        return v.pan_deg_s == 0 && v.tilt_deg_s == 0;
    }), "auto stop did not request zero velocity");

    // b 开始 执行：AUTO 期间提交的手动输入不得生效，进入手动后需重新提交。
    manual_strategy.start(lingmu::tracker::to_microseconds(
        lingmu::tracker::monotonic_time()));
    manual_strategy.execute();
    std::this_thread::sleep_for(30ms);
    context.manual_inputs.submit(20, -20, lingmu::tracker::to_microseconds(
        lingmu::tracker::monotonic_time()));
    expect(watcher.wait_for([](const Velocity& v) {
        return v.pan_deg_s == 20 && v.tilt_deg_s == -20;
    }), "manual strategy did not output the submitted velocity");
    manual_strategy.stop();
    expect(watcher.wait_for([](const Velocity& v) {
        return v.pan_deg_s == 0 && v.tilt_deg_s == 0;
    }), "manual stop did not request zero velocity");

    // 再次 a 开始 执行 结束，验证策略可循环复用。
    auto_strategy.start(lingmu::tracker::to_microseconds(
        lingmu::tracker::monotonic_time()));
    auto_strategy.execute();
    std::this_thread::sleep_for(30ms);
    auto_strategy.stop();
    spdlog::info("tracker strategy: mode alternation passed");
}

void check_auto_control_and_timeout() {
    FakeGimbal gimbal;
    ControlContext context{gimbal};
    configure_context(context);
    Watcher watcher(gimbal);
    AutoControlStrategy strategy{context};
    strategy.start(lingmu::tracker::to_microseconds(
        lingmu::tracker::monotonic_time()));

    // 框中心向右 40 像素、向下 60 像素：pan=0.4*40=16，tilt=-0.2*60=-12。
    DetectionBox box;
    box.left(320);
    box.top(270);
    box.right(400);
    box.bottom(330);
    const auto fresh = lingmu::tracker::to_microseconds(
        lingmu::tracker::monotonic_time());
    context.detections.publish(make_detection(1, fresh, box));

    strategy.execute();
    expect(watcher.wait_for([](const Velocity& v) {
        return std::abs(v.pan_deg_s - 16) < 1e-6 &&
               std::abs(v.tilt_deg_s + 12) < 1e-6;
    }), "auto strategy did not follow the detection error");

    // 停止更新检测，超过 detection_timeout 后应输出零速度。
    gimbal.reset_outputs();
    std::this_thread::sleep_for(400ms);
    expect(watcher.wait_for([](const Velocity& v) {
        return v.pan_deg_s == 0 && v.tilt_deg_s == 0;
    }), "auto strategy did not stop on stale detection");

    // Gimbal 输入版本变化后，旧采集时间的检测不得继续驱动云台。
    gimbal.invalidate_inputs();
    std::this_thread::sleep_for(50ms);
    const auto reset_us = lingmu::tracker::to_microseconds(
        lingmu::tracker::monotonic_time());
    context.detections.publish(make_detection(2, reset_us, box));
    expect(watcher.wait_for([](const Velocity& v) {
        return std::abs(v.pan_deg_s - 16) < 1e-6;
    }), "auto strategy did not accept detection after gimbal recovery");
    context.detections.publish(make_detection(
        3, reset_us - 1000, box));
    std::this_thread::sleep_for(50ms);
    gimbal.invalidate_inputs();
    gimbal.reset_outputs();
    expect(watcher.wait_for([](const Velocity& v) {
        return v.pan_deg_s == 0 && v.tilt_deg_s == 0;
    }), "auto strategy accepted a detection older than the reset time");
    strategy.stop();
}

void check_manual_limits_stop_and_timeout() {
    FakeGimbal gimbal;
    ControlContext context{gimbal};
    configure_context(context);
    Watcher watcher(gimbal);
    ManualControlStrategy strategy{context};
    strategy.start(lingmu::tracker::to_microseconds(
        lingmu::tracker::monotonic_time()));
    strategy.execute();

    // 手动速度按两轴上限截断：100/60 → 60，-100/-20 → -20。
    context.manual_inputs.submit(100, -100, lingmu::tracker::to_microseconds(
        lingmu::tracker::monotonic_time()));
    expect(watcher.wait_for([](const Velocity& v) {
        return v.pan_deg_s == 60 && v.tilt_deg_s == -20;
    }), "manual strategy did not clamp velocity to the axis limits");

    // 停止后输入缓冲被清空，输出立即归零。
    gimbal.reset_outputs();
    context.stop_active.store(true);
    context.manual_inputs.clear();
    expect(watcher.wait_for([](const Velocity& v) {
        return v.pan_deg_s == 0 && v.tilt_deg_s == 0;
    }), "manual strategy did not stop after the stop command");

    // 新手动输入解除停止并恢复运动。
    context.manual_inputs.submit(20, 20, lingmu::tracker::to_microseconds(
        lingmu::tracker::monotonic_time()));
    context.stop_active.store(false);
    expect(watcher.wait_for([](const Velocity& v) {
        return v.pan_deg_s == 20 && v.tilt_deg_s == 20;
    }), "manual strategy did not resume after new input");

    // 输入停止刷新后超过 manual_timeout，输出超时零速度。
    gimbal.reset_outputs();
    std::this_thread::sleep_for(300ms);
    expect(watcher.wait_for([](const Velocity& v) {
        return v.pan_deg_s == 0 && v.tilt_deg_s == 0;
    }), "manual strategy did not time out without input refresh");
    strategy.stop();
}

void check_gimbal_not_ready() {
    FakeGimbal gimbal;
    ControlContext context{gimbal};
    configure_context(context);
    gimbal.set_ready(false);
    Watcher watcher(gimbal);
    ManualControlStrategy strategy{context};
    strategy.start(lingmu::tracker::to_microseconds(
        lingmu::tracker::monotonic_time()));
    strategy.execute();
    context.manual_inputs.submit(20, 20, lingmu::tracker::to_microseconds(
        lingmu::tracker::monotonic_time()));

    std::this_thread::sleep_for(50ms);
    {
        const std::lock_guard<std::mutex> lock(gimbal.mutex_);
        expect(gimbal.outputs.empty(),
               "strategy sent velocity while the gimbal was not ready");
    }
    gimbal.set_ready(true);
    expect(watcher.wait_for([](const Velocity& v) {
        return v.pan_deg_s == 20 && v.tilt_deg_s == 20;
    }), "strategy did not resume after the gimbal became ready");
    strategy.stop();
}

}  // namespace

int main() {
    try {
        check_mode_alternation();
        check_auto_control_and_timeout();
        check_manual_limits_stop_and_timeout();
        check_gimbal_not_ready();
        spdlog::info("tracker strategy: all checks passed");
        return 0;
    } catch (const std::exception& error) {
        spdlog::error("tracker strategy: {}", error.what());
        return 1;
    }
}
