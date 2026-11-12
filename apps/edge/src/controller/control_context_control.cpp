#include "control_context.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <utility>

namespace lingmu::controller {

void ControlContext::set_strategy(std::unique_ptr<ControlStrategy> strategy) {
    if (!strategy)
        throw std::invalid_argument("control strategy must not be null");

    const std::lock_guard<std::mutex> lock(strategy_mutex_);
    // 清零不改变 Gimbal 输入版本，切换后到首个控制周期之间的新输入仍有效。
    gimbal.set_velocity(0.0, 0.0);
    manual_inputs.clear();
    observed_generation_ = gimbal.status().input_generation;
    input_reset_us_.store(to_microseconds(monotonic_time()));
    strategy_ = std::move(strategy);
    stop_active.store(false);
    status.mode.store(strategy_->mode());
    status.stop_active.store(false);
    status.pan_deg_s.store(0.0);
    status.tilt_deg_s.store(0.0);
}

void ControlContext::start() {
    const std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
    if (worker_.joinable())
        return;
    {
        const std::lock_guard<std::mutex> strategy_lock(strategy_mutex_);
        if (!strategy_)
            throw std::logic_error("set a control strategy before starting");
        if (control_period_us <= 0)
            throw std::invalid_argument("control period must be positive");
    }

    stopping_.store(false);
    try {
        worker_ = std::thread([this] { run_control(); });
    } catch (...) {
        stopping_.store(true);
        throw;
    }
}

void ControlContext::stop() {
    const std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
    {
        const std::lock_guard<std::mutex> wait_lock(control_wait_mutex_);
        stopping_.store(true);
    }
    control_wake_.notify_all();
    if (worker_.joinable())
        worker_.join();

    const std::lock_guard<std::mutex> strategy_lock(strategy_mutex_);
    manual_inputs.clear();
    input_reset_us_.store(to_microseconds(monotonic_time()));
    gimbal.set_velocity(0.0, 0.0);
    status.pan_deg_s.store(0.0);
    status.tilt_deg_s.store(0.0);
    status.control_rate_hz.store(0.0);
}

std::int64_t ControlContext::input_reset_us() const noexcept {
    return input_reset_us_.load();
}

Velocity ControlContext::execute_strategy(std::int64_t now_us) {
    // 锁覆盖算法、执行端提交和快照，旧策略结果不会越过 set_strategy。
    const std::lock_guard<std::mutex> lock(strategy_mutex_);
    if (!strategy_)
        throw std::logic_error("no control strategy is installed");

    apply_pending_parameters();

    const auto gimbal_status = gimbal.status();
    if (gimbal_status.input_generation != observed_generation_) {
        observed_generation_ = gimbal_status.input_generation;
        // 等待策略锁期间时间可能已推进，失效边界以实际观察时刻为准。
        const auto reset_us = to_microseconds(monotonic_time());
        input_reset_us_.store(reset_us);
        now_us = std::max(now_us, reset_us);
        manual_inputs.clear();
    }

    Velocity velocity{};
    try {
        velocity = strategy_->execute(*this, now_us);
        if (stop_active.load())
            velocity = {};
        if (gimbal_status.ready)
            gimbal.set_velocity(velocity.pan_deg_s, velocity.tilt_deg_s,
                                observed_generation_);
    } catch (const std::exception& error) {
        velocity = {};
        gimbal.set_velocity(0.0, 0.0, observed_generation_);
        spdlog::warn("Control computation failed: {}", error.what());
    } catch (...) {
        velocity = {};
        gimbal.set_velocity(0.0, 0.0, observed_generation_);
        spdlog::warn("Control computation failed with an unknown exception");
    }

    status.updates.fetch_add(1);
    status.pan_deg_s.store(velocity.pan_deg_s);
    status.tilt_deg_s.store(velocity.tilt_deg_s);
    status.gimbal_ready.store(gimbal_status.ready);
    status.stop_active.store(stop_active.load());
    return velocity;
}

void ControlContext::run_control() {
    using Clock = std::chrono::steady_clock;
    const auto period = std::chrono::microseconds(control_period_us);
    auto next_update = Clock::now();
    auto last_status = next_update;
    std::uint64_t status_updates = 0;
    try {
        while (!stopping_.load()) {
            next_update += period;
            {
                std::unique_lock<std::mutex> lock(control_wait_mutex_);
                if (control_wake_.wait_until(lock, next_update,
                                             [this] { return stopping_.load(); }))
                    break;
            }

            const auto velocity = execute_strategy(to_microseconds(monotonic_time()));
            ++status_updates;
            const auto now = Clock::now();
            if (now - last_status >= std::chrono::seconds(1)) {
                const auto elapsed = std::chrono::duration<double>(now - last_status).count();
                const auto actual_hz = static_cast<double>(status_updates) / elapsed;
                status.control_rate_hz.store(actual_hz);
                spdlog::info("Control status: mode={}, stop_active={}, "
                             "pan_deg_s={:.3f}, tilt_deg_s={:.3f}, updates={}, "
                             "rate_hz={:.1f}, gimbal_ready={}",
                             status.mode.load() == ControlStrategy::Mode::Manual
                                 ? "MANUAL" : "AUTO",
                             stop_active.load(), velocity.pan_deg_s,
                             velocity.tilt_deg_s, status.updates.load(), actual_hz,
                             status.gimbal_ready.load());
                report_status();
                last_status = now;
                status_updates = 0;
            }

            // 严重落后时从当前时刻继续，不补跑错过的历史周期。
            if (now - next_update >= period)
                next_update = now;
        }
    } catch (const std::exception& error) {
        spdlog::error("Control loop failed: {}", error.what());
    } catch (...) {
        spdlog::error("Control loop failed with an unknown exception");
    }

    const std::lock_guard<std::mutex> lock(strategy_mutex_);
    gimbal.set_velocity(0.0, 0.0);
    status.pan_deg_s.store(0.0);
    status.tilt_deg_s.store(0.0);
    spdlog::info("Context control loop finished: updates={}", status.updates.load());
}

}  // namespace lingmu::controller
