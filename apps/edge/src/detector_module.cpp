#include "detector_module.h"

#include "config.h"
#include "inference.h"

#include <spdlog/spdlog.h>
#include <utility>

namespace lingmu {

void run_inference(CamFramePool& frames, int consumer_id, const CamFrameMeta& layout,
                   DetectionRetPool& detections, DetectionPreviewBuffer& preview_detections,
                   Runtime& runtime) {
    const auto& config = Config::instance().detector();
    InferThreadPool pool(layout, {config});

    while (!runtime.stopping()) {
        const auto& frame = frames.output_get(consumer_id, config.max_behind_frames);
        if (frame.buf.fd_ == -1)
            break;
        const InferTask task{frame.meta.monotonous_id, frame.buf.fd_,
                             static_cast<int>(frame.buf.length), frame.meta.capture_timestamp_us,
                             0, config.confidence_threshold};
        pool.input(task);
        const auto output = pool.output(task.cam_frame_idx);
        frames.output_put(consumer_id);

        DetectionResult result{output.cam_frame_idx, output.capture_timestamp_us,
                               layout.image_width, layout.image_height, config.target, {}};
        result.boxes.reserve(output.res.size());
        // Rect 以右下像素为闭区间，检测结果使用半开像素边界。
        for (const auto& [category, rect, score] : output.res)
            result.boxes.push_back({rect.left_upper_x, rect.left_upper_y,
                                    rect.right_lower_x + 1, rect.right_lower_y + 1, score});
        detections.publish(result);
        preview_detections.publish(std::move(result));
    }

    spdlog::info("Detector stopped: processed={}", detections.completed_frames());
}

}  // namespace lingmu
