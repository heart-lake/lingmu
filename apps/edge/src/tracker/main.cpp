#include "dds_detection_subscriber.h"
#include "logging.h"
#include "tracker_config.h"
#include "tracker_controller.h"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <exception>
#include <spdlog/spdlog.h>
#include <system_error>
#include <time.h>

namespace {

constexpr std::int64_t kMicrosecondsPerSecond = 1000000;
constexpr long kNanosecondsPerMicrosecond = 1000;
constexpr long kNanosecondsPerSecond = 1000000000;
constexpr std::int64_t kStatusIntervalUs = kMicrosecondsPerSecond;

// 日志库已启动后台线程；信号处理器只写无锁原子停止标志。
std::atomic_bool stop_requested{false};
static_assert(std::atomic_bool::is_always_lock_free,
              "signal handling requires a lock-free stop flag");

void request_stop(int) { stop_requested.store(true); }

void install_stop_handlers() {
    struct sigaction action{};
    action.sa_handler = request_stop;
    ::sigemptyset(&action.sa_mask);
    if (::sigaction(SIGINT, &action, nullptr) < 0 ||
        ::sigaction(SIGTERM, &action, nullptr) < 0)
        throw std::system_error(errno, std::generic_category(), "sigaction");
}

timespec monotonic_time() {
    timespec now{};
    if (::clock_gettime(CLOCK_MONOTONIC, &now) < 0)
        throw std::system_error(errno, std::generic_category(),
                                "clock_gettime");
    return now;
}

std::int64_t to_microseconds(const timespec& time) {
    return std::int64_t(time.tv_sec) * kMicrosecondsPerSecond +
        time.tv_nsec / kNanosecondsPerMicrosecond;
}

int run() {
    spdlog::info("Tracker starting");
    install_stop_handlers();
    const auto config = lingmu::TrackerConfig::load("config/tracker.json");
    spdlog::info("Configuration loaded from config/tracker.json");
    config.log_info();

    lingmu::DDSDetectionSubscriber detection_subscriber;
    detection_subscriber.log_info();
    auto next_update = monotonic_time();
    const auto started_us = to_microseconds(next_update);
    lingmu::TrackerController controller(config.parameters, started_us);
    lingmu::Gimbal gimbal(config.gimbal);
    // timespec 使用秒和纳秒；先拆开周期，避免把整个微秒值乘成纳秒。
    const timespec period{
        static_cast<time_t>(config.control_period_us / kMicrosecondsPerSecond),
        static_cast<long>((config.control_period_us % kMicrosecondsPerSecond) *
                          kNanosecondsPerMicrosecond)};
    std::uint64_t updates = 0;
    std::uint64_t status_updates = 0;
    std::uint64_t detections_received = 0;
    std::uint64_t detections_accepted = 0;
    auto last_status_us = started_us;
    spdlog::info("Tracker running: mode=MANUAL, gimbal awaits ESP32; "
                 "press Ctrl+C to stop.");

    while (!stop_requested.load()) {
        // 从上一次预定时刻递增周期，计算耗时不会逐轮累加到周期中。
        next_update.tv_sec += period.tv_sec;
        next_update.tv_nsec += period.tv_nsec;
        if (next_update.tv_nsec >= kNanosecondsPerSecond) {
            ++next_update.tv_sec;
            next_update.tv_nsec -= kNanosecondsPerSecond;
        }
        const int result = ::clock_nanosleep(
            CLOCK_MONOTONIC, TIMER_ABSTIME, &next_update, nullptr);
        // 此接口直接返回错误码；停止信号打断休眠属于正常退出。
        if (result == EINTR && stop_requested.load())
            break;
        if (result != 0)
            throw std::system_error(result, std::generic_category(),
                                    "clock_nanosleep");

        const auto io_now_us = to_microseconds(monotonic_time());
        const bool needs_input_reset = gimbal.process_io(io_now_us);
        const auto detection = detection_subscriber.take_latest();
        // 取消息后再采样时间，避免把刚到达消息的采集时间误判为未来。
        const auto now_us = to_microseconds(monotonic_time());
        if (needs_input_reset)
            controller.clear_inputs(now_us);
        if (detection) {
            ++detections_received;
            // 恢复当轮取走但丢弃缓存检测，后续只使用新有效输入。
            const bool accepted = !needs_input_reset &&
                controller.submit_detection(*detection, now_us);
            if (accepted) ++detections_accepted;
            spdlog::debug("Detection received: frame_id={}, boxes={}, "
                          "accepted={}, input_reset={}",
                          detection->frame_id(), detection->boxes().size(),
                          accepted, needs_input_reset);
        }
        const auto velocity = controller.update(now_us);
        if (gimbal.status().ready)
            gimbal.set_velocity(velocity.pan_deg_s, velocity.tilt_deg_s);
        ++updates;
        ++status_updates;
        const auto status_elapsed_us = now_us - last_status_us;
        if (status_elapsed_us >= kStatusIntervalUs) {
            const double actual_hz = static_cast<double>(status_updates) *
                kMicrosecondsPerSecond / status_elapsed_us;
            spdlog::info("Tracker status: mode={}, stop_active={}, "
                         "pan_deg_s={:.3f}, tilt_deg_s={:.3f}, "
                         "updates={}, rate_hz={:.1f}, gimbal_ready={}, "
                         "detections_received={}, detections_accepted={}",
                         controller.mode() == lingmu::TrackerMode::Manual ?
                             "MANUAL" : "AUTO",
                         controller.stop_active(), velocity.pan_deg_s,
                         velocity.tilt_deg_s, updates, actual_hz,
                         gimbal.status().ready, detections_received,
                         detections_accepted);
            const auto execution = gimbal.status().execution;
            if (execution)
                spdlog::info("Gimbal execution: session_id={}, "
                             "last_accepted={}, state={}, reason={}",
                             execution->session_id,
                             execution->last_accepted_sequence,
                             static_cast<unsigned>(execution->state),
                             static_cast<unsigned>(execution->reason));
            last_status_us = now_us;
            status_updates = 0;
        }

        // 落后至少一个周期时，从当前时刻继续，跳过错过的更新，避免补跑。
        const auto after_update = monotonic_time();
        if (to_microseconds(after_update) - to_microseconds(next_update) >=
            config.control_period_us)
            next_update = after_update;
    }

    gimbal.stop();
    spdlog::info("Tracker stopped: updates={}, zero velocity requested",
                 updates);
    return 0;
}

}  // namespace

int main() {
    int exit_code = 0;
    try {
        lingmu::init_logging("tracker");
        exit_code = run();
    } catch (const std::exception& error) {
        spdlog::error("{}", error.what());
        exit_code = 1;
    }
    // 业务对象已释放；提交最终刷新，再等待日志线程结束。
    spdlog::default_logger()->flush();
    spdlog::shutdown();
    return exit_code;
}
