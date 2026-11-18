#include "capture_module.h"
#include "config.h"
#include "controller_module.h"
#include "detector_module.h"
#include "encoder_module.h"
#include "logging.h"
#include "manual_control_command.h"
#include "server_module.h"

#include <array>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <exception>
#include <pthread.h>
#include <rtc/global.hpp>
#include <spdlog/spdlog.h>
#include <system_error>
#include <thread>

namespace lingmu {

static void run_edge(const sigset_t& signals) {
    auto& config = Config::instance();
    config.log_info();
    FrameBuffer frames(config.video().width, config.video().height);
    DetectionBuffer detections;
    RtpPacketBuffer packets;
    ManualControlCommandBuffer commands;
    const BufferMonitor monitor{frames, packets, detections, commands};
    RtpTimeline timeline;
    Runtime runtime;
    runtime.on_stop([&] {
        frames.close();
        detections.close();
        packets.close();
        commands.close();
    });
    std::array<std::thread, 5> workers;
    const auto launch = [&](std::size_t index, const char* name, auto task) {
        workers[index] = std::thread([&, name, task] {
            pthread_setname_np(pthread_self(), name);
            try {
                if (!runtime.stopping())
                    task();
            } catch (const std::exception& error) {
                runtime.fail(std::string(name) + ": " + error.what());
            } catch (...) {
                runtime.fail(std::string(name) + ": unknown failure");
            }
        });
    };
    try {
        launch(0, "capture", [&] { run_capture(frames, runtime); });
        launch(1, "encoder", [&] { run_encoder(frames, packets, timeline, runtime); });
        launch(2, "inference", [&] { run_inference(frames, detections, runtime); });
        launch(3, "control", [&] { run_control(detections, commands, runtime); });
        launch(4, "server", [&] { run_server(packets, commands, timeline, runtime, monitor); });
        while (!runtime.stopping()) {
            const timespec timeout{0, 100000000};
            const int signal = sigtimedwait(&signals, nullptr, &timeout);
            if (signal >= 0)
                runtime.stop();
            else if (errno != EAGAIN && errno != EINTR)
                throw std::system_error(errno, std::generic_category(), "sigtimedwait");
        }
    } catch (...) {
        runtime.fail(std::current_exception());
    }
    runtime.stop();
    for (auto& worker : workers) {
        if (worker.joinable())
            worker.join();
    }
    runtime.rethrow_failure();
}

}  // namespace lingmu

int main() {
    int result = 0;
    try {
        sigset_t signals;
        sigemptyset(&signals);
        for (const int signal : {SIGINT, SIGTERM, SIGHUP})
            sigaddset(&signals, signal);
        const int error = pthread_sigmask(SIG_BLOCK, &signals, nullptr);
        if (error != 0)
            throw std::system_error(error, std::generic_category(), "pthread_sigmask");
        lingmu::init_logging("edge");
        lingmu::run_edge(signals);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Edge failed: %s\n", error.what());
        result = 1;
    } catch (...) {
        std::fprintf(stderr, "Edge failed with an unknown exception\n");
        result = 1;
    }
    rtc::Cleanup().get();
    spdlog::shutdown();
    return result;
}
