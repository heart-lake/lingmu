#include "yolov8_postprocess.h"

#include "rknn_model.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <utility>

namespace lingmu::detector {
namespace {

// 当前 YOLOv8 模型有三种网格；每种输出定位、分类、辅助评分三组数组。
constexpr std::size_t kGridCount = 3;
constexpr std::size_t kOutputsPerGrid = 3;
constexpr std::size_t kSideCount = 4;  // left、top、right、bottom。
constexpr std::size_t kDistanceBins = 16;  // 每条边用距离 0..15 的分数表示。

std::int32_t round_coordinate(float coordinate, int limit) {
    // 先限制到有效边界，再四舍五入；double 可精确表示 int 范围内的边界。
    const auto bounded = std::clamp(static_cast<double>(coordinate), 0.0,
                                    static_cast<double>(limit));
    return static_cast<std::int32_t>(std::lround(bounded));
}

// 类别顺序来自 RKNN Model Zoo v2.3.0 的 yolov8/model/coco_80_labels_list.txt。
constexpr std::array<const char*, 80> kClassNames = {
    "person", "bicycle", "car", "motorcycle", "airplane", "bus", "train", "truck",
    "boat", "traffic light", "fire hydrant", "stop sign", "parking meter", "bench",
    "bird", "cat", "dog", "horse", "sheep", "cow", "elephant", "bear", "zebra",
    "giraffe", "backpack", "umbrella", "handbag", "tie", "suitcase", "frisbee", "skis",
    "snowboard", "sports ball", "kite", "baseball bat", "baseball glove", "skateboard",
    "surfboard", "tennis racket", "bottle", "wine glass", "cup", "fork", "knife",
    "spoon", "bowl", "banana", "apple", "sandwich", "orange", "broccoli", "carrot",
    "hot dog", "pizza", "donut", "cake", "chair", "couch", "potted plant", "bed",
    "dining table", "toilet", "tv", "laptop", "mouse", "remote", "keyboard",
    "cell phone", "microwave", "oven", "toaster", "sink", "refrigerator", "book",
    "clock", "vase", "scissors", "teddy bear", "hair drier", "toothbrush"
};

}  // namespace

YoloV8Postprocess::YoloV8Postprocess(std::string target, float confidence_threshold,
                                   float nms_threshold)
    : target_(std::move(target)), confidence_threshold_(confidence_threshold),
      nms_threshold_(nms_threshold) {
    const auto found = std::find(kClassNames.begin(), kClassNames.end(), target_);
    if (found == kClassNames.end())
        throw std::invalid_argument("target: unsupported COCO class: " + target_);
    target_class_ = static_cast<std::size_t>(found - kClassNames.begin());
}

float YoloV8Postprocess::decode_distance(const OutputTensor& boxes, std::size_t position,
                                        std::size_t grid_size, std::size_t side) {
    const auto first_channel = side * kDistanceBins;
    float maximum = boxes.values[first_channel * grid_size + position];
    for (std::size_t bin = 1; bin < kDistanceBins; ++bin)
        maximum = std::max(maximum, boxes.values[(first_channel + bin) * grid_size + position]);

    float weight_sum = 0.0F;
    float distance_sum = 0.0F;
    for (std::size_t bin = 0; bin < kDistanceBins; ++bin) {
        // Softmax：指数转为正权重；先减最大值可避免溢出，不改变权重比例。
        const float weight = std::exp(boxes.values[(first_channel + bin) * grid_size + position] -
                                      maximum);
        weight_sum += weight;
        distance_sum += static_cast<float>(bin) * weight;
    }
    return distance_sum / weight_sum;
}

DetectionCandidates YoloV8Postprocess::decode(const InferenceResult& prediction,
                                              int model_width, int model_height,
                                              int image_width, int image_height,
                                              const common::LetterboxTransform& letterbox) const {
    if (prediction.outputs.size() != kGridCount * kOutputsPerGrid ||
        model_width <= 0 || model_height <= 0 || image_width <= 0 || image_height <= 0 ||
        !std::isfinite(letterbox.scale) || letterbox.scale <= 0.0F)
        throw std::invalid_argument("YOLOv8 decoding requires nine outputs, valid sizes and a positive scale");

    DetectionCandidates candidates{target_, {}};
    for (std::size_t grid = 0; grid < kGridCount; ++grid) {
        const auto& boxes = prediction.outputs[grid * kOutputsPerGrid];
        const auto& scores = prediction.outputs[grid * kOutputsPerGrid + 1];
        if (boxes.layout != RKNN_TENSOR_NCHW || scores.layout != RKNN_TENSOR_NCHW ||
            boxes.shape.size() != 4 || scores.shape.size() != 4)
            throw std::invalid_argument("YOLOv8 box and class outputs must have NCHW dimensions");

        const auto grid_height = boxes.shape[2];
        const auto grid_width = boxes.shape[3];
        const auto grid_size = std::size_t(grid_height) * grid_width;
        if (boxes.shape[0] != 1 || scores.shape[0] != 1 ||
            boxes.shape[1] != kSideCount * kDistanceBins || scores.shape[1] != kClassNames.size() ||
            grid_height == 0 || grid_width == 0 || scores.shape[2] != grid_height ||
            scores.shape[3] != grid_width || boxes.values.size() != kSideCount * kDistanceBins * grid_size ||
            scores.values.size() != kClassNames.size() * grid_size)
            throw std::invalid_argument("YOLOv8 box and class output shapes or sizes do not match");

        // 输出网格对应模型输入，不能用去除补边后的原画面尺寸计算步长。
        const float stride_x = static_cast<float>(model_width) / grid_width;
        const float stride_y = static_cast<float>(model_height) / grid_height;
        for (std::size_t position = 0; position < grid_size; ++position) {
            // NCHW：同一类别的所有网格位置连续存放，相邻类别间隔 H*W 个数。
            std::size_t best_class = 0;
            float score = scores.values[position];
            for (std::size_t category = 1; category < kClassNames.size(); ++category) {
                const float value = scores.values[category * grid_size + position];
                if (value > score) {
                    score = value;
                    best_class = category;
                }
                // 已比较过目标类别且目标落败，后续比较无法改变筛选结果。
                if (category >= target_class_ && best_class != target_class_) break;
            }
            if (best_class != target_class_ || score <= confidence_threshold_) continue;

            std::array<float, kSideCount> distances{};
            for (std::size_t side = 0; side < kSideCount; ++side)
                distances[side] = decode_distance(boxes, position, grid_size, side);
            // 参考点在网格中心；0.5 表示向右、向下各移动半个网格。
            const float reference_x = (static_cast<float>(position % grid_width) + 0.5F) * stride_x;
            const float reference_y = (static_cast<float>(position / grid_width) + 0.5F) * stride_y;
            // 先还原到原画面；例如 640×480→640×640 时，纵坐标减去顶部的 80。
            const float left = (reference_x - distances[0] * stride_x - letterbox.left) /
                               letterbox.scale;
            const float top = (reference_y - distances[1] * stride_y - letterbox.top) /
                              letterbox.scale;
            const float right = (reference_x + distances[2] * stride_x - letterbox.left) /
                                letterbox.scale;
            const float bottom = (reference_y + distances[3] * stride_y - letterbox.top) /
                                 letterbox.scale;
            // 非法预测坐标不能转换成整数。
            if (!std::isfinite(left) || !std::isfinite(top) ||
                !std::isfinite(right) || !std::isfinite(bottom)) continue;
            // 分类数组已经过 Sigmoid，score 直接使用，不再变换或乘辅助评分。
            DetectionCandidate box{round_coordinate(left, image_width),
                                   round_coordinate(top, image_height),
                                   round_coordinate(right, image_width),
                                   round_coordinate(bottom, image_height), score};
            // 裁剪、取整后没有面积的框不进入后续 NMS。
            if (box.right > box.left && box.bottom > box.top)
                candidates.boxes.push_back(box);
        }
    }
    return candidates;
}

float YoloV8Postprocess::intersection_over_union(const DetectionCandidate& first,
                                                const DetectionCandidate& second) {
    const auto overlap_width = std::max(0, std::min(first.right, second.right) -
                                         std::max(first.left, second.left));
    const auto overlap_height = std::max(0, std::min(first.bottom, second.bottom) -
                                          std::max(first.top, second.top));
    // 右/下边界不包含在框内，面积不加 1；乘法前转浮点，避免整型溢出。
    const float overlap_area = static_cast<float>(overlap_width) * overlap_height;
    const float first_area = static_cast<float>(first.right - first.left) *
                             (first.bottom - first.top);
    const float second_area = static_cast<float>(second.right - second.left) *
                              (second.bottom - second.top);
    const float union_area = first_area + second_area - overlap_area;
    return union_area > 0.0F ? overlap_area / union_area : 0.0F;
}

void YoloV8Postprocess::suppress(DetectionCandidates& candidates) const {
    // 高分优先；stable_sort 在同分时保留候选框原有的顺序。
    std::stable_sort(candidates.boxes.begin(), candidates.boxes.end(),
                     [](const DetectionCandidate& first, const DetectionCandidate& second) {
                         return first.score > second.score;
                     });
    std::vector<DetectionCandidate> kept;
    kept.reserve(candidates.boxes.size());
    for (const auto& candidate : candidates.boxes) {
        bool duplicate = false;
        for (const auto& box : kept) {
            if (intersection_over_union(candidate, box) > nms_threshold_) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) kept.push_back(candidate);
    }

    candidates.boxes = std::move(kept);
}

void DetectionCandidates::log_debug(std::uint64_t frame_id) const {
    if (!spdlog::should_log(spdlog::level::debug)) return;
    spdlog::debug("Detections: frame_id={}, target={}, count={}",
                  frame_id, target, boxes.size());
    for (std::size_t index = 0; index < boxes.size(); ++index) {
        const auto& box = boxes[index];
        spdlog::debug("Detection: frame_id={}, index={}, score={}, box=[{},{},{},{}]",
                      frame_id, index, box.score,
                      box.left, box.top, box.right, box.bottom);
    }
}

}  // namespace lingmu::detector
