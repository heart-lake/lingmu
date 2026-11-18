#include "capture_module.h"
#include "config.h"
#include "rga_unit.h"
#include "v4l2_capture.h"

#include <limits>
#include <spdlog/spdlog.h>
#include <stdexcept>

namespace lingmu {

void run_capture(FrameBuffer& frames, Runtime& runtime) {
    const auto& settings = Config::instance().video();
    V4l2Capture camera(settings.device);
    camera.log_capabilities(camera.query_capabilities());
    camera.configure(settings).log_info();
    camera.prepare_buffers(settings.buffers);
    RGAUnit rga(settings.width, settings.height, settings.rotation);
    camera.start();
    std::uint64_t frame_id = 0;
    std::int64_t previous_timestamp = -1;
    while (!runtime.stopping()) {
        const auto captured = camera.dequeue_frame();
        if (runtime.stopping())
            break;
        if (frame_id == std::numeric_limits<std::uint64_t>::max())
            throw std::overflow_error("capture frame index exhausted");
        const auto timestamp = std::int64_t(captured.timestamp.tv_sec) * 1000000 +
                               captured.timestamp.tv_usec;
        if (timestamp <= previous_timestamp)
            throw std::runtime_error("capture timestamp is not increasing");
        previous_timestamp = timestamp;
        rga.copy_frame(camera.frame_data(captured.index));
        camera.queue_frame(captured.index);
        rga.rotate();
        // 满时丢弃本次新帧，采集继续；停止由runtime统一控制。
        if (frames.write(++frame_id, timestamp, rga.data(), rga.size()))
            frames.increment_write();
    }
    spdlog::info("Capture stopped: frames={}", frame_id);
}

}  // namespace lingmu
