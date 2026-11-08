#include "dds_frame_publisher.h"
#include "logging.h"
#include "mpp_encoder.h"
#include "rga_unit.h"
#include "shared_frame_buffer.h"
#include "video_config.h"
#include "video_peer_connection.h"
#include "video_signaling_client.h"
#include "v4l2_capture.h"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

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

int run() {
    spdlog::info("Video starting");
    install_stop_handlers();

    const auto config = lingmu::VideoConfig::load("config/video.json");
    spdlog::info("Configuration loaded from config/video.json");
    config.log_info();

    std::atomic_bool preview_requested{false};
    std::mutex answer_mutex;
    std::optional<std::string> pending_answer;
    lingmu::VideoSignalingClient signaling_client(
        [&preview_requested, &answer_mutex, &pending_answer](const nlohmann::json& payload) {
            if (!payload.is_object())
                throw std::invalid_argument("browser signal must be a JSON object");

            const auto type = payload.at("type").get<std::string>();
            if (type == "request")
                preview_requested.store(true);
            else if (type == "answer") {
                auto sdp = payload.at("sdp").get<std::string>();
                if (sdp.find_first_not_of(" \t\r\n") == std::string::npos)
                    throw std::invalid_argument("browser answer SDP must not be empty");

                std::lock_guard<std::mutex> lock(answer_mutex);
                if (pending_answer)
                    throw std::logic_error("a browser answer is already pending");
                pending_answer = std::move(sdp);
            } else
                spdlog::warn("Ignoring unsupported browser signal: {}", type);
        });
    lingmu::VideoPeerConnection peer_connection;
    signaling_client.connect(config.signaling_server_url);

    auto shared_frames = lingmu::SharedFrameBuffer::create(config.shared_memory_name,
        config.shared_memory_slots, config.width, config.height);
    lingmu::DDSFramePublisher frame_publisher;
    frame_publisher.log_info();

    lingmu::V4l2Capture camera(config.device);
    spdlog::info("Camera opened: {}", config.device);
    const auto capability = camera.query_capabilities();
    camera.log_capabilities(capability);
    const auto settings = camera.configure(config);
    settings.log_info();

    lingmu::RGAUnit rga(config.width, config.height, config.rotation);
    rga.log_info();

    std::int64_t capture_timestamp_us = 0;
    lingmu::MppEncoder encoder(config);
    encoder.log_info();
    encoder.set_frame_handler([&peer_connection, &capture_timestamp_us](
        const std::uint8_t* data, std::size_t size) {
        peer_connection.send_frame(data, size, capture_timestamp_us);
    });

    camera.prepare_buffers(config.buffers);
    camera.log_buffers();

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
            try {
                if (preview_requested.exchange(false))
                    peer_connection.request_offer();

                if (const auto offer = peer_connection.take_offer()) {
                    signaling_client.send_signal(*offer);
                    spdlog::info("Video offer sent to browser with complete ICE candidates");
                }

                std::optional<std::string> answer;
                {
                    std::lock_guard<std::mutex> lock(answer_mutex);
                    answer = std::move(pending_answer);
                    pending_answer.reset();
                }
                if (answer)
                    peer_connection.apply_answer(*answer);
                if (peer_connection.take_keyframe_request()) {
                    encoder.request_keyframe();
                    spdlog::info("Requested H.264 IDR for browser video");
                }
            } catch (const std::exception& error) {
                spdlog::error("Video negotiation failed: {}; local capture continues", error.what());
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
