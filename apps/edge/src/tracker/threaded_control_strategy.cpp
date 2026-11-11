#include "threaded_control_strategy.h"

#include <cerrno>
#include <chrono>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <system_error>

namespace lingmu::tracker {
namespace {

constexpr std::int64_t kStatusIntervalUs = 1000000;

}  // namespace

ThreadedControlStrategy::ThreadedControlStrategy(ControlContext& context)
    : context_(context) {}

ThreadedControlStrategy::~ThreadedControlStrategy() {
    // 析构兜底只回收线程；业务收尾必须由正常流程的 stop() 完成，
    // 此时派生类析构已开始，不能再分派到子类钩子。
    stopping_.store(true);
    if (worker_.joinable())
        worker_.join();
}

void ThreadedControlStrategy::start(std::int64_t now_us) {
    // 每次进入模式都重新观察 Gimbal 输入版本，避免沿用上一次执行的旧状态。
    generation_seen_ = false;
    on_start(now_us);
}

void ThreadedControlStrategy::execute() {
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true))
        return;

    stopping_.store(false);
    worker_ = std::thread([this] { run(); });
}

void ThreadedControlStrategy::stop() {
    const bool was_running = running_.exchange(false);
    stopping_.store(true);
    if (worker_.joinable())
        worker_.join();
    if (!was_running)
        return;

    on_stop();
    // 收尾统一请求零速度；Gimbal 未就绪时该请求由其内部按状态处理。
    context_.gimbal.set_velocity(0.0, 0.0, {});
}

void ThreadedControlStrategy::run() {
    auto next_update = monotonic_time();
    const auto started_us = to_microseconds(next_update);
    std::uint64_t updates = 0;
    std::uint64_t status_updates = 0;
    auto last_status_us = started_us;

    while (!stopping_.load()) {
        add_period(next_update, context_.control_period_us);
        const int result = ::clock_nanosleep(
            CLOCK_MONOTONIC, TIMER_ABSTIME, &next_update, nullptr);
        // 停止信号打断休眠属于正常退出；其余错误立即终止本策略线程。
        if (result == EINTR && stopping_.load())
            break;
        if (result != 0) {
            spdlog::error("Control strategy clock sleep failed: {}",
                          std::system_error(result, std::generic_category())
                              .what());
            break;
        }

        const auto now_us = to_microseconds(monotonic_time());
        const auto gimbal_status = context_.gimbal.status();
        if (!generation_seen_) {
            observed_generation_ = gimbal_status.input_generation;
            generation_seen_ = true;
        } else if (gimbal_status.input_generation != observed_generation_) {
            observed_generation_ = gimbal_status.input_generation;
            on_inputs_invalidated(now_us);
        }

        Velocity velocity{};
        try {
            velocity = compute(now_us, gimbal_status);
        } catch (const std::exception& error) {
            // 单周期计算异常不终止控制；输出零速度并继续下一周期。
            spdlog::warn("Control computation failed: {}", error.what());
        }
        if (gimbal_status.ready)
            context_.gimbal.set_velocity(velocity.pan_deg_s,
                                         velocity.tilt_deg_s,
                                         observed_generation_);

        ++updates;
        ++status_updates;
        context_.status.updates.fetch_add(1);
        context_.status.pan_deg_s.store(velocity.pan_deg_s);
        context_.status.tilt_deg_s.store(velocity.tilt_deg_s);
        context_.status.gimbal_ready.store(gimbal_status.ready);
        context_.status.stop_active.store(context_.stop_active.load());

        const auto status_elapsed_us = now_us - last_status_us;
        if (status_elapsed_us >= kStatusIntervalUs) {
            const auto actual_hz = static_cast<double>(status_updates) *
                1000000.0 / status_elapsed_us;
            context_.status.control_rate_hz.store(actual_hz);
            spdlog::info("Control status: mode={}, stop_active={}, "
                         "pan_deg_s={:.3f}, tilt_deg_s={:.3f}, updates={}, "
                         "rate_hz={:.1f}, gimbal_ready={}",
                         mode() == Mode::Manual ? "MANUAL" : "AUTO",
                         context_.stop_active.load(), velocity.pan_deg_s,
                         velocity.tilt_deg_s, updates, actual_hz,
                         gimbal_status.ready);
            if (context_.report_status)
                context_.report_status();
            last_status_us = now_us;
            status_updates = 0;
        }

        // 落后至少一个周期时从当前时刻继续，跳过错过的更新，避免补跑。
        const auto after_update = monotonic_time();
        if (to_microseconds(after_update) - to_microseconds(next_update) >=
            context_.control_period_us)
            next_update = after_update;
    }

    spdlog::info("Control strategy loop finished: mode={}, updates={}",
                 mode() == Mode::Manual ? "MANUAL" : "AUTO", updates);
}

}  // namespace lingmu::tracker
