#include "auto_control_strategy.h"
#include "config.h"
#include "control_channel.h"
#include "control_context.h"
#include "dds_detection_subscriber.h"
#include "logging.h"
#include "manual_control_strategy.h"
#include "peer_connection.h"
#include "status_reporter.h"
#include "tracker_signaling_server.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <exception>
#include <spdlog/spdlog.h>
#include <string>
#include <system_error>
#include <thread>

namespace {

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
        throw std::system_error(errno, std::generic_category(),
                                "sigaction");
}

}  // namespace

namespace lingmu::tracker {
namespace {

// 主线程只做 IO 编排：信令、命令应用与检测转发；控制计算在策略线程内。
void apply_control_command(const ControlCommand& command, ControlContext& context,
                           ControlStrategy*& current,
                           AutoControlStrategy& auto_strategy,
                           ManualControlStrategy& manual_strategy,
                           StatusReporter& reporter) {
    if (command.type == ControlCommandType::Stop) {
        context.stop_active.store(true);
        context.manual_inputs.clear();
        spdlog::info("Control stop requested; mode stays {}",
                     current->mode() == Mode::Manual ? "MANUAL" : "AUTO");
        reporter.send_status();
        return;
    }

    ControlStrategy* requested =
        command.mode == Mode::Manual
            ? static_cast<ControlStrategy*>(&manual_strategy)
            : &auto_strategy;
    if (requested == current) {
        // 重复模式请求只解除停止并清空旧输入，不重启策略线程。
        context.stop_active.store(false);
        context.manual_inputs.clear();
        reporter.send_status();
        return;
    }

    // 与模式切换流程一致：完整结束旧策略，再开始并执行新策略。
    current->stop();
    context.stop_active.store(false);
    context.manual_inputs.clear();
    context.status.mode.store(command.mode);
    current = requested;
    const auto now_us = to_microseconds(monotonic_time());
    current->start(now_us);
    current->execute();
    spdlog::info("Control mode switched: mode={}",
                 command.mode == Mode::Manual ? "MANUAL" : "AUTO");
    reporter.send_status();
}

int run() {
    spdlog::info("Tracker starting");
    install_stop_handlers();
    const auto& config = Config::instance();
    spdlog::info("Configuration loaded from config/edge.json");
    config.log_info();

    auto& gimbal = Gimbal::instance(config.gimbal);
    gimbal.set_error_callback([](const GimbalError& error) {
        spdlog::warn("Gimbal error: code={}, message={}",
                     static_cast<unsigned>(error.code), error.message);
    });

    PeerConnection peer_connection;
    TrackerSignalingServer signaling_server{peer_connection};
    try {
        signaling_server.listen(config.signaling_bind_address,
                                config.signaling_port);
    } catch (const std::exception& error) {
        spdlog::warn("Tracker signaling server failed to listen: {}; "
                     "local tracking continues",
                     error.what());
    }

    DDSDetectionSubscriber detection_subscriber;
    detection_subscriber.log_info();

    ControlContext context{gimbal};
    context.parameters = config.parameters;
    context.control_period_us = config.control_period_us;
    AutoControlStrategy auto_strategy{context};
    ManualControlStrategy manual_strategy{context};
    StatusReporter reporter{peer_connection, context.status};
    context.report_status = [&reporter] { reporter.send_status(); };

    ControlChannelHandler control_handler{context.commands,
                                           context.manual_inputs,
                                           context.stop_active};
    peer_connection.set_control_message_handler(
        [&control_handler](const std::string& message) {
            control_handler.handle_message(message);
        });
    peer_connection.set_channel_open_handler([&reporter] {
        // 通道打开即发送状态快照，浏览器重连后立即恢复显示。
        reporter.send_status();
    });

    ControlStrategy* current = &auto_strategy;
    current->start(to_microseconds(monotonic_time()));
    current->execute();
    spdlog::info("Tracker running: initial mode=AUTO; press Ctrl+C to stop.");

    std::uint64_t last_forwarded_frame = 0;
    bool frame_forwarded = false;
    while (!stop_requested.load()) {
        try {
            signaling_server.process();
        } catch (const std::exception& error) {
            spdlog::warn("Tracker negotiation failed: {}; local tracking continues",
                         error.what());
        }

        while (const auto command = context.commands.take())
            apply_control_command(*command, context, current,
                                  auto_strategy, manual_strategy, reporter);

        if (const auto detection = detection_subscriber.take_latest()) {
            context.status.detections_received.fetch_add(1);
            context.detections.publish(*detection);
            if (!frame_forwarded || detection->frame_id() != last_forwarded_frame) {
                reporter.send_detection(*detection);
                last_forwarded_frame = detection->frame_id();
                frame_forwarded = true;
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    current->stop();
    gimbal.stop();
    spdlog::info("Tracker stopped: strategies finished, zero velocity requested");
    return 0;
}

}  // namespace
}  // namespace lingmu::tracker

int main() {
    int exit_code = 0;
    try {
        // 先初始化日志，再创建业务静态单例，退出时业务单例先析构。
        lingmu::common::init_logging("tracker");
        exit_code = lingmu::tracker::run();
    } catch (const std::exception& error) {
        spdlog::error("{}", error.what());
        exit_code = 1;
    }
    // Gimbal 静态析构先回收通信线程，随后 spdlog registry 释放日志资源。
    return exit_code;
}
