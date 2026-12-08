#include "camera.h"
#include "capture_module.h"
#include "config.h"
#include "detector_module.h"
#include "encoder_module.h"
#include "logging.h"
#include "mpp_encoder.h"
#include "server_module.h"

#include <array>
#include <csignal>
#include <pthread.h>
#include <rtc/global.hpp>
#include <spdlog/spdlog.h>
#include <thread>

namespace lingmu {

static void run_edge(const sigset_t& signals) {
    auto& config = Config::instance();
    config.log_info();
    CamFramePool frames(2);
    const int encoder_consumer = frames.register_consumer();
    const int detector_consumer = frames.register_consumer();
    Camera camera(config.video().device, frames);
    const auto layout = camera.apply(config.video());
    DetectionRetPool detections;
    RtpPacketPool packets;
    const auto output_fds = packets.set_pool(frames.buf_cnt(), MppEncoder::output_capacity(layout));
    MppEncoder encoder;
    encoder.initialize(config.video(), layout, output_fds);
    encoder.log_info();
    RtpTimeline timeline;
    Runtime runtime;
    const auto launch = [](const char* name, auto task) {
        return std::thread([name, task] {
            pthread_setname_np(pthread_self(), name);
            task();
        });
    };
    std::array workers{
        launch("capture", [&] { run_capture(camera, runtime); }),
        launch("encoder", [&] {
            run_encoder(encoder, frames, encoder_consumer, packets, timeline, detections, runtime);
        }),
        launch("detector", [&] {
            run_inference(frames, detector_consumer, layout, detections, runtime);
        }),
        launch("server", [&] { run_server(packets, timeline, runtime); }),
    };

    int signal;
    sigwait(&signals, &signal);
    runtime.stop();
    frames.close();
    packets.close();
    detections.close();
    for (auto& worker : workers)
        worker.join();
}

}  // namespace lingmu

int main() {
    sigset_t signals;
    sigemptyset(&signals);
    for (const int signal : {SIGINT, SIGTERM, SIGHUP})
        sigaddset(&signals, signal);
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);
    lingmu::init_logging("edge");
    lingmu::run_edge(signals);
    rtc::Cleanup().get();
    spdlog::shutdown();
}
