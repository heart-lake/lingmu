#include "dds_detection_publisher.h"
#include "dds_frame_subscriber.h"
#include "config.h"
#include "logging.h"
#include "rga_unit.h"
#include "rgb_image.h"
#include "rknn_model.h"
#include "shared_frame_buffer.h"
#include "yolov8_postprocess.h"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <exception>
#include <spdlog/spdlog.h>
#include <system_error>
#include <vector>

namespace {

// DDS 会启动内部线程，信号处理器与主线程通过无锁原子变量共享停止标志。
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
    spdlog::info("Detector starting");
    install_stop_handlers();
    const auto& config = lingmu::detector::Config::instance();
    spdlog::info("Configuration loaded from config/edge.json");
    lingmu::detector::YoloV8Postprocess postprocess(config.target, config.confidence_threshold,
                                                    config.nms_threshold);
    lingmu::detector::RknnModel model(config.model);
    model.log_info();
    const auto input_attribute = model.image_input_attribute();
    // NHWC 的第 1、2 维分别为高度和宽度；RGB 内存从模型属性确定尺寸。
    lingmu::detector::RgbImage image(static_cast<int>(input_attribute.dims[2]),
                                     static_cast<int>(input_attribute.dims[1]));
    image.log_info();
    lingmu::detector::DDSDetectionPublisher publisher;
    publisher.log_info();
    lingmu::detector::DDSFrameSubscriber subscriber;
    subscriber.log_info();
    spdlog::info("Waiting for shared frames; press Ctrl+C to stop.");
    auto frame_desc = subscriber.next_frame(stop_requested);
    if (!frame_desc) {
        spdlog::info("Detection complete: processed=0");
        return 0;
    }

    // 收到通知后创建方已完成初始化；同一次接收过程中复用这份映射。
    auto shared_frames = lingmu::common::SharedFrameBuffer::open(frame_desc->shared_memory_name());
    spdlog::info("Shared memory opened: {}", frame_desc->shared_memory_name());
    // video 已旋转过图像；此处不再旋转。image 先创建，确保 RGA 先销毁。
    lingmu::common::RGAUnit rga(frame_desc->image_width(), frame_desc->image_height(), 0);
    rga.prepare_rgb(image.data(), image.width(), image.height());
    rga.log_info();
    std::vector<std::uint8_t> pixels;
    std::uint64_t processed = 0;
    while (frame_desc) {
        if (shared_frames.try_read(*frame_desc, pixels)) {
            // pixels 已是本进程的副本；转换期间不再占用共享槽位。
            rga.copy_frame(pixels.data());
            rga.convert_to_rgb();
            const auto prediction = model.infer(image);
            auto detections = postprocess.decode(prediction, image.width(), image.height(),
                static_cast<int>(frame_desc->image_width()),
                static_cast<int>(frame_desc->image_height()), rga.letterbox());
            postprocess.suppress(detections);
            publisher.publish(detections, frame_desc->frame_id(),
                frame_desc->capture_timestamp_us(), frame_desc->image_width(),
                frame_desc->image_height());
            ++processed;
            subscriber.log_frame(*frame_desc, pixels.size());
            detections.log_debug(frame_desc->frame_id());
        }
        frame_desc = subscriber.next_frame(stop_requested);
    }
    spdlog::info("Detection complete: processed={}", processed);
    return 0;
}

}  // namespace

int main() {
    int exit_code = 0;
    try {
        lingmu::common::init_logging("detector");
        lingmu::detector::Config::init("config/edge.json");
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
