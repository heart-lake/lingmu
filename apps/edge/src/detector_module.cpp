#include "detector_module.h"

#include "config.h"
#include "detection_buffer.h"
#include "frame_buffer.h"
#include "rga_unit.h"
#include "rgb_image.h"
#include "rknn_model.h"
#include "yolov8_postprocess.h"

#include <spdlog/spdlog.h>

namespace lingmu {

void run_inference(FrameBuffer& frames, DetectionBuffer& detection_buffer, Runtime& runtime) {
    spdlog::info("Detector starting");
    const auto& config = Config::instance().detector();
    YoloV8Postprocess postprocess(config.target, config.confidence_threshold,
                                  config.nms_threshold);
    RknnModel model(config.model);
    model.log_info();
    const auto input_attribute = model.image_input_attribute();
    // NHWC 的第 1、2 维分别为高度和宽度；RGB 内存从模型属性确定尺寸。
    RgbImage image(static_cast<int>(input_attribute.dims[2]),
                   static_cast<int>(input_attribute.dims[1]));
    image.log_info();
    spdlog::info("Waiting for in-process frames; press Ctrl+C to stop.");
    const auto* frame = frames.read(FrameConsumer::Detector);
    if (!frame) {
        spdlog::info("Detection complete: processed=0");
        return;
    }

    // video 已完成旋转；image 先创建，确保引用 RGB 内存的 RGA 先销毁。
    RGAUnit rga(frame->metadata.image_width, frame->metadata.image_height, 0);
    rga.prepare_rgb(image.data(), image.width(), image.height());
    rga.log_info();
    std::uint64_t processed = 0;
    std::uint32_t frames_to_skip = 0;
    for (; frame && !runtime.stopping(); frame = frames.read(FrameConsumer::Detector)) {
        if (frames_to_skip > 0) {
            frames.increment_detector_read();
            --frames_to_skip;
            continue;
        }

        const auto metadata = frame->metadata;
        rga.copy_frame(frame->data);
        frames.increment_detector_read();
        rga.convert_to_rgb();
        const auto prediction = model.infer(image);
        auto detections = postprocess.decode(prediction, image.width(), image.height(),
            static_cast<int>(metadata.image_width), static_cast<int>(metadata.image_height),
            rga.letterbox());
        postprocess.suppress(detections);

        DetectionResult result{metadata.frame_id, metadata.capture_timestamp_us,
                               metadata.image_width, metadata.image_height,
                               detections.target, {}};
        result.boxes.reserve(detections.boxes.size());
        for (const auto& box : detections.boxes)
            result.boxes.push_back({box.left, box.top, box.right, box.bottom, box.score});
        detection_buffer.publish(result);
        ++processed;
        detections.log_debug(metadata.frame_id);
        frames_to_skip = config.step;
    }
    spdlog::info("Detection complete: processed={}", processed);
}

}  // namespace lingmu
