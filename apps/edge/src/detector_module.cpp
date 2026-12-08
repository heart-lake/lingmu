#include "detector_module.h"

#include "config.h"
#include "inference.h"

#include <algorithm>
#include <chrono>
#include <spdlog/spdlog.h>
#include <utility>
#include <vector>

namespace lingmu {

void run_inference(CamFramePool& frames, int consumer_id, const CamFrameMeta& layout,
                   DetectionRetPool& detections, Runtime& runtime) {
    const auto& config = Config::instance().detector();
    using Clock = std::chrono::steady_clock;
    auto window_start = Clock::now();
    std::uint64_t source_start = 0;
    std::vector<double> processing_ms;
    processing_ms.reserve(1024);
    YoloDetector detector(layout, config);
    while (!runtime.stopping()) {
        const auto& frame = frames.output_get(consumer_id, config.max_behind_frames);
        if (frame.buf.fd_ == -1)
            break;
        const auto meta = frame.meta;
        const auto begin = Clock::now();
        detector.prepare(frame.buf);
        frames.output_put(consumer_id);
        auto result = detector.detect(meta);
        const auto end = Clock::now();
        detections.publish(std::move(result));

        processing_ms.push_back(std::chrono::duration<double, std::milli>(end - begin).count());
        if (end - window_start < std::chrono::seconds(30))
            continue;
        const double seconds = std::chrono::duration<double>(end - window_start).count();
        const auto count = processing_ms.size();
        const auto source_frames = meta.monotonous_id - source_start;
        std::sort(processing_ms.begin(), processing_ms.end());
        spdlog::info("Detector window: elapsed={:.3f}s, processed={}, fps={:.3f}, source_delta={}, "
                     "skipped={}, processing_p50={:.3f}ms, processing_p95={:.3f}ms",
                     seconds, count, count / seconds, source_frames, source_frames - count,
                     processing_ms[count - 1 - count / 2], processing_ms[count - 1 - count / 20]);
        processing_ms.clear();
        window_start = end;
        source_start = meta.monotonous_id;
    }
    spdlog::info("Detector stopped: processed={}", detections.completed_frames());
}

}  // namespace lingmu
