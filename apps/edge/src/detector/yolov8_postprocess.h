#pragma once

#include "letterbox_transform.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lingmu::detector {

struct InferenceResult;
struct OutputTensor;

// 四条边为原始画面的整数边界，解码时四舍五入并限制到画面范围。
struct DetectionCandidate {
    std::int32_t left, top, right, bottom;
    float score;
};

struct DetectionCandidates {
    std::string target;
    std::vector<DetectionCandidate> boxes;

    void log_debug(std::uint64_t frame_id) const;
};

class YoloV8Postprocess {
public:
    YoloV8Postprocess(std::string target, float confidence_threshold, float nms_threshold);
    // 按模型尺寸解码，反向还原补边和缩放，再裁剪、四舍五入。
    // 返回有面积、尚未去重的整数候选框。
    DetectionCandidates decode(const InferenceResult& prediction,
                               int model_width, int model_height,
                               int image_width, int image_height,
                               const common::LetterboxTransform& letterbox) const;
    // 对 decode 返回的候选框按评分原地去重。
    void suppress(DetectionCandidates& candidates) const;

private:
    static float decode_distance(const OutputTensor& boxes, std::size_t position,
                                 std::size_t grid_size, std::size_t side);
    static float intersection_over_union(const DetectionCandidate& first,
                                         const DetectionCandidate& second);

    std::string target_;
    std::size_t target_class_;
    float confidence_threshold_;
    float nms_threshold_;
};

}  // namespace lingmu::detector
