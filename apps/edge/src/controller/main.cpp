#include "auto_control_strategy.h"
#include "config.h"
#include "control_context.h"
#include "dds_detection_subscriber.h"
#include "logging.h"
#include "manual_control_strategy.h"
#include "peer_connection.h"
#include "signaling_server.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <exception>
#include <memory>
#include <spdlog/spdlog.h>
#include <string>
#include <system_error>
#include <thread>

namespace {

// 日志库已启动后台线程；信号处理器只写无锁原子停止标志。
std::atomic_bool progress_stop_requested{false};
static_assert(std::atomic_bool::is_always_lock_free,
              "signal handling requires a lock-free stop flag");

void request_stop(int) { progress_stop_requested.store(true); }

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

namespace lingmu::controller {
namespace {

// 客户端选择策略，Context 持有它并通过统一接口执行。
void apply_control_command(const ControlCommand& command, ControlContext& context) {
    if (command.type == ControlCommandType::Stop) {
        context.stop_active.store(true);
        context.manual_inputs.clear();
        spdlog::info("Control stop requested; mode stays {}",
                     context.status.mode.load() == ControlStrategy::Mode::Manual
                         ? "MANUAL" : "AUTO");
        context.report_status();
        return;
    }

    if (command.mode == context.status.mode.load()) {
        // 重复模式请求只解除停止并清空旧输入，保留当前策略的算法状态。
        context.stop_active.store(false);
        context.manual_inputs.clear();
        context.report_status();
        return;
    }

    if (command.mode == ControlStrategy::Mode::Manual)
        context.set_strategy(std::make_unique<ManualControlStrategy>());
    else
        context.set_strategy(std::make_unique<AutoControlStrategy>());
    spdlog::info("Control mode switched: mode={}",
                 command.mode == ControlStrategy::Mode::Manual ? "MANUAL" : "AUTO");
    context.report_status();
}

int run() {
    spdlog::info("Controller starting");
    install_stop_handlers();
    const auto& config = Config::instance();
    spdlog::info("Configuration loaded from config/edge.json");
    config.log_info();

    auto& gimbal = Gimbal::instance(config.gimbal);
    gimbal.set_error_callback([](const GimbalError& error) {
        spdlog::warn("Gimbal error: code={}, message={}",
                     static_cast<unsigned>(error.code), error.message);
    });

    // 通信对象先构造，晚于 Context 析构；Context 析构会同步解除三个 Listener。
    lingmu::common::SignalingServer signaling_server;
    PeerConnection peer_connection;
    DDSDetectionSubscriber detection_subscriber;
    ControlContext context{gimbal, signaling_server, peer_connection,
                           detection_subscriber};
    context.configure_parameters(config);
    try {
        signaling_server.listen(config.signaling_bind_address,
                                config.signaling_port);
    } catch (const std::exception& error) {
        spdlog::warn("Controller signaling server failed to listen: {}; "
                     "local tracking continues",
                     error.what());
    }

    detection_subscriber.log_info();

    context.set_strategy(std::make_unique<AutoControlStrategy>());
    context.start();
    spdlog::info("Controller running: initial mode=AUTO; press Ctrl+C to stop.");

    while (!progress_stop_requested.load()) {
        context.consume_message();
        while (const auto command = context.commands.take())
            apply_control_command(*command, context);

        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    context.stop();
    gimbal.stop();
    spdlog::info("Controller stopped: strategies finished, zero velocity requested");
    return 0;
}

}  // namespace
}  // namespace lingmu::controller

int main() {
    int exit_code = 0;
    try {
        // 先初始化日志，再创建业务静态单例，退出时业务单例先析构。
        lingmu::common::init_logging("controller");
        exit_code = lingmu::controller::run();
    } catch (const std::exception& error) {
        spdlog::error("{}", error.what());
        exit_code = 1;
    }
    // Gimbal 静态析构先回收通信线程，随后 spdlog registry 释放日志资源。
    return exit_code;
}
