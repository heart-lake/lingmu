#include "dds_frame_publisher.h"
#include "logging.h"
#include "mpp_encoder.h"
#include "rga_unit.h"
#include "shared_frame_buffer.h"
#include "config.h"
#include "peer_connection.h"
#include "signaling_client.h"
#include "v4l2_capture.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <exception>
#include <filesystem>
#include <fstream>
#include <thread>
#include <spdlog/spdlog.h>
#include <system_error>

namespace {

// MPP 会启动内部线程，信号处理器与主线程需要安全地共享停止标志。
std::atomic_bool stop_requested{false};
static_assert(std::atomic_bool::is_always_lock_free,
              "signal handling requires a lock-free stop flag");

void request_stop(int) { stop_requested.store(true); }

void install_stop_handlers() {
    struct sigaction action{};
    action.sa_handler = request_stop;
    ::sigemptyset(&action.sa_mask);
    if (::sigaction(SIGINT, &action, nullptr) < 0 || ::sigaction(SIGTERM, &action, nullptr) < 0)
        throw std::system_error(errno, std::generic_category(), "sigaction");
}

// 当前只支持一次浏览器连接；在启动采集前完成协商，避免采集循环同时承担
// 连接建立和帧处理两种职责。
bool establish_browser_connection(lingmu::video::SignalingClient& signaling_client,
                                  lingmu::video::PeerConnection& peer_connection) {
    bool preview_requested = false;
    bool offer_sent = false;

    while (!stop_requested.load()) {
        try {
            if (!preview_requested && signaling_client.take_preview_request()) {
                preview_requested = true;
                peer_connection.apply_offer();
            }

            if (!offer_sent) {
                if (const auto offer = peer_connection.take_offer()) {
                    signaling_client.send_offer(*offer);
                    offer_sent = true;
                    spdlog::info("Video offer sent to browser with complete ICE candidates");
                }
            }

            if (const auto answer = signaling_client.take_answer())
                peer_connection.apply_answer(*answer);
        } catch (const std::exception& error) {
            spdlog::error("Video negotiation failed: {}", error.what());
            return false;
        }

        if (peer_connection.is_connected())
            return true;

        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

int run() {
    spdlog::info("Video starting");
    install_stop_handlers();

    const auto& config = lingmu::video::Config::instance();
    spdlog::info("Configuration loaded from config/edge.json");
    config.log_info();

    lingmu::video::SignalingClient signaling_client;
    lingmu::video::PeerConnection peer_connection;
    signaling_client.connect(config.signaling_server_url);

    auto shared_frames = lingmu::SharedFrameBuffer::create(config.shared_memory_name,
        config.shared_memory_slots, config.width, config.height);
    lingmu::video::DDSFramePublisher frame_publisher;
    frame_publisher.log_info();

    lingmu::video::V4l2Capture camera(config.device);
    spdlog::info("Camera opened: {}", config.device);
    const auto capability = camera.query_capabilities();
    camera.log_capabilities(capability);
    const auto settings = camera.configure(config);
    settings.log_info();

    lingmu::RGAUnit rga(config.width, config.height, config.rotation);
    rga.log_info();

    std::int64_t capture_timestamp_us = 0;
    lingmu::video::MppEncoder encoder(config);
    encoder.log_info();
    encoder.set_frame_handler([&peer_connection, &capture_timestamp_us](
        const std::uint8_t* data, std::size_t size) {
        peer_connection.send_frame(data, size, capture_timestamp_us);
    });

    camera.prepare_buffers(config.buffers);
    camera.log_buffers();

    if (!establish_browser_connection(signaling_client, peer_connection)) {
        spdlog::info("Video stopped before the browser connection was established");
        return 0;
    }

    const auto output_directory = std::filesystem::path(config.output).parent_path();
    if (!output_directory.empty())
        std::filesystem::create_directories(output_directory);
    std::ofstream output;
    output.exceptions(std::ios::failbit | std::ios::badbit);
    output.open(config.output, std::ios::binary | std::ios::trunc);
    encoder.write_header(output);

    camera.start();
    spdlog::info("Recording H.264 and publishing shared frames; press Ctrl+C to stop.");

    std::uint64_t frame_id = 0;
    std::uint64_t encoded = 0;
    std::uint64_t shared = 0;

    try {
        while (!stop_requested.load() && (config.frames == 0 || encoded < config.frames)) {
            if (peer_connection.take_keyframe_request()) {
                encoder.request_keyframe();
                spdlog::info("Requested H.264 IDR for browser video");
            }
            const auto frame = camera.dequeue_frame();
            ++frame_id;
            // timeval 的秒和微秒合并成微秒；保留驱动提供的原始采集时间。
            capture_timestamp_us =
                std::int64_t(frame.timestamp.tv_sec) * 1000000 + frame.timestamp.tv_usec;
            rga.copy_frame(camera.frame_data(frame.index));
            camera.queue_frame(frame.index);
            rga.rotate();
            const auto descriptor = shared_frames.try_write(frame_id, capture_timestamp_us,
                rga.data(), rga.size());
            if (descriptor) {
                frame_publisher.publish(*descriptor);
                ++shared;
            }
            encoder.copy_frame(rga.data());
            encoder.encode(output);
            ++encoded;
        }
    } catch (const std::system_error& error) {
        // 停止信号打断采集时，仍需完成编码器收尾和文件关闭。
        if (!stop_requested.load() || error.code().value() != EINTR)
            throw;
    }
    encoder.finish(output);
    output.close();
    spdlog::info("Recording complete: encoded={}, shared={}, output={}",
                 encoded, shared, config.output);
    return 0;
}

}  // namespace

int main() {
    int exit_code = 0;
    try {
        lingmu::init_logging("video");
        lingmu::video::Config::init("config/edge.json");
        exit_code = run();
    } catch (const std::exception& error) {
        spdlog::error("{}", error.what());
        exit_code = 1;
    }
    // run() 的业务对象已释放；先提交最终刷新，再等待日志线程结束。
    spdlog::default_logger()->flush();
    spdlog::shutdown();
    return exit_code;
}
