#include "rknn_model.h"
#include "yolov8_postprocess.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

namespace {

static_assert(std::is_same_v<decltype(lingmu::detector::DetectionCandidate::left), std::int32_t>);
static_assert(std::is_same_v<decltype(lingmu::detector::DetectionCandidate::top), std::int32_t>);
static_assert(std::is_same_v<decltype(lingmu::detector::DetectionCandidate::right), std::int32_t>);
static_assert(std::is_same_v<decltype(lingmu::detector::DetectionCandidate::bottom), std::int32_t>);
static_assert(std::is_same_v<decltype(lingmu::detector::DetectionCandidate::score), float>);

lingmu::detector::InferenceResult empty_prediction() {
    lingmu::detector::InferenceResult prediction;
    for (const std::uint32_t grid : {80U, 40U, 20U}) {
        for (const std::uint32_t channels : {64U, 80U, 1U}) {
            lingmu::detector::OutputTensor tensor;
            tensor.shape = {1, channels, grid, grid};
            tensor.layout = RKNN_TENSOR_NCHW;
            tensor.values.resize(channels * grid * grid, 0.0F);
            prediction.outputs.push_back(std::move(tensor));
        }
    }
    return prediction;
}

float& value_at(lingmu::detector::OutputTensor& tensor, int channel, int row, int column) {
    const auto height = tensor.shape[2];
    const auto width = tensor.shape[3];
    return tensor.values[channel * height * width + row * width + column];
}

void set_score(lingmu::detector::InferenceResult& prediction, int branch, int row, int column,
               int category, float score) {
    value_at(prediction.outputs[branch * 3 + 1], category, row, column) = score;
}

void set_distances(lingmu::detector::InferenceResult& prediction, int branch, int row, int column,
                   const std::array<int, 4>& distances, float peak = 0.0F) {
    auto& tensor = prediction.outputs[branch * 3];
    // 每边只有目标档位的权重接近 1，使解码距离近似为指定整数。
    for (int side = 0; side < 4; ++side) {
        for (int bin = 0; bin < 16; ++bin)
            value_at(tensor, side * 16 + bin, row, column) =
                bin == distances[side] ? peak : peak - 100.0F;
    }
}

void expect_box(const lingmu::detector::DetectionCandidate& box,
                std::int32_t left, std::int32_t top,
                std::int32_t right, std::int32_t bottom, float score) {
    if (box.left != left || box.top != top || box.right != right || box.bottom != bottom ||
        !std::isfinite(box.score) || std::abs(box.score - score) > 0.001F)
        throw std::runtime_error("candidate coordinates or score differ from the hand calculation");
}

void expect_count(const lingmu::detector::DetectionCandidates& candidates, std::size_t count) {
    if (candidates.boxes.size() != count)
        throw std::runtime_error("unexpected candidate count: " +
                                 std::to_string(candidates.boxes.size()));
}

template <typename Action>
void expect_rejected(const char* reason, Action action) {
    try {
        action();
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error(std::string("invalid input was accepted: ") + reason);
}

void check_distances_and_strides() {
    auto prediction = empty_prediction();
    set_score(prediction, 0, 20, 30, 0, 0.90F);
    set_distances(prediction, 0, 20, 30, {5, 10, 6, 12});
    set_score(prediction, 1, 10, 15, 0, 0.80F);
    set_distances(prediction, 1, 10, 15, {1, 2, 3, 4});
    set_score(prediction, 2, 2, 3, 0, 0.70F);
    set_distances(prediction, 2, 2, 3, {1, 1, 2, 3});

    const auto candidates = lingmu::detector::YoloV8Postprocess("person", 0.25F, 0.45F)
        .decode(prediction, 640, 640, 640, 640, {});
    if (candidates.target != "person")
        throw std::runtime_error("candidate result lost the configured target");
    expect_count(candidates, 3);
    // 网格步长分别为 8、16、32；预期坐标由参考点与四边距离手工计算。
    expect_box(candidates.boxes[0], 204, 84, 292, 260, 0.90F);
    expect_box(candidates.boxes[1], 232, 136, 296, 232, 0.80F);
    expect_box(candidates.boxes[2], 80, 48, 176, 176, 0.70F);
}

void check_weighted_distance() {
    auto prediction = empty_prediction();
    set_score(prediction, 0, 20, 30, 0, 0.90F);
    set_distances(prediction, 0, 20, 30, {3, 3, 3, 3});
    for (int side = 0; side < 4; ++side)
        value_at(prediction.outputs[0], side * 16 + 4, 20, 30) = std::log(3.0F);

    // exp(0):exp(log(3))=1:3，因此距离为 3*0.25+4*0.75=3.75，而非最大分数所在的 4。
    // 参考点 (244,164)，步长 8：四边距离都是 3.75*8=30 像素。
    const auto candidates = lingmu::detector::YoloV8Postprocess("person", 0.25F, 0.45F)
        .decode(prediction, 640, 640, 640, 640, {});
    expect_count(candidates, 1);
    expect_box(candidates.boxes[0], 214, 134, 274, 194, 0.90F);
}

void check_decoded_integer_coordinates() {
    auto prediction = empty_prediction();
    set_score(prediction, 0, 20, 30, 0, 0.90F);
    set_distances(prediction, 0, 20, 30, {5, 10, 6, 12});
    const lingmu::detector::YoloV8Postprocess postprocess("person", 0.25F, 0.45F);
    // 模型框 [204,84,292,260] / 8 = [25.5,10.5,36.5,32.5]，恰好 0.5 进位。
    const auto halves = postprocess.decode(prediction, 640, 640, 80, 80, {8.0F, 0, 0});
    expect_count(halves, 1);
    expect_box(halves.boxes[0], 26, 11, 37, 33, 0.90F);

    // /16 后为 [12.75,5.25,18.25,16.25]，分别覆盖大于和小于 0.5 的情况。
    const auto quarters = postprocess.decode(prediction, 640, 640, 40, 40, {16.0F, 0, 0});
    expect_count(quarters, 1);
    expect_box(quarters.boxes[0], 13, 5, 18, 16, 0.90F);

    auto fractional = empty_prediction();
    set_score(fractional, 0, 25, 25, 0, 0.90F);
    set_distances(fractional, 0, 25, 25, {7, 7, 7, 7});
    for (int side = 0; side < 4; ++side)
        value_at(fractional.outputs[0], side * 16 + 8, 25, 25) = std::log(1.5F);
    // 距离为 (7*1+8*1.5)/2.5=7.6，原图参考点 25.5，边界为 17.9 和 33.1。
    const auto nearest = postprocess.decode(fractional, 640, 640, 80, 80, {8.0F, 0, 0});
    expect_count(nearest, 1);
    expect_box(nearest.boxes[0], 18, 18, 33, 33, 0.90F);
}

void check_rounding_bounds_and_empty_boxes() {
    auto prediction = empty_prediction();
    set_score(prediction, 0, 0, 0, 0, 0.90F);
    set_distances(prediction, 0, 0, 0, {2, 2, 2, 2});
    set_score(prediction, 0, 79, 79, 0, 0.80F);
    set_distances(prediction, 0, 79, 79, {2, 2, 2, 2});
    const lingmu::detector::YoloV8Postprocess postprocess("person", 0.25F, 0.45F);
    const auto edges = postprocess.decode(prediction, 640, 640, 80, 80, {8.0F, 0, 0});
    expect_count(edges, 2);
    // 原图边界分别为 [-1.5,-1.5,2.5,2.5] 和 [77.5,77.5,81.5,81.5]。
    expect_box(edges.boxes[0], 0, 0, 3, 3, 0.90F);
    expect_box(edges.boxes[1], 78, 78, 80, 80, 0.80F);

    // int 最大值转 float 会向上舍入，裁剪时不能因此产生越界整数。
    const auto maximum = std::numeric_limits<int>::max();
    const auto large = postprocess.decode(prediction, 640, 640, maximum, maximum,
                                          {640.0F / maximum, 0, 0});
    expect_count(large, 2);
    if (large.boxes[1].right != maximum || large.boxes[1].bottom != maximum ||
        large.boxes[1].left < 0 || large.boxes[1].top < 0)
        throw std::runtime_error("rounded coordinates exceeded integer image bounds");

    auto thin = empty_prediction();
    set_score(thin, 0, 25, 25, 0, 0.90F);
    set_distances(thin, 0, 25, 25, {1, 8, 1, 8});  // x: 3.0625..3.3125 → 3..3。
    set_score(thin, 0, 50, 50, 0, 0.80F);
    set_distances(thin, 0, 50, 50, {8, 1, 8, 1});  // y: 6.1875..6.4375 → 6..6。
    set_score(thin, 0, 70, 70, 0, 0.70F);
    set_distances(thin, 0, 70, 70, {8, 8, 8, 8});
    const auto nonempty = postprocess.decode(thin, 640, 640, 10, 10, {64.0F, 0, 0});
    expect_count(nonempty, 1);
    expect_box(nonempty.boxes[0], 8, 8, 10, 10, 0.70F);
}

void check_rounding_before_nms() {
    auto prediction = empty_prediction();
    set_score(prediction, 0, 20, 20, 0, 0.90F);
    set_distances(prediction, 0, 20, 20, {4, 4, 7, 7});
    set_score(prediction, 0, 20, 24, 0, 0.80F);
    set_distances(prediction, 0, 20, 24, {4, 4, 7, 7});
    const lingmu::detector::YoloV8Postprocess postprocess("person", 0.25F, 0.45F);
    auto candidates = postprocess.decode(prediction, 640, 640, 100, 100, {6.4F, 0, 0});
    expect_count(candidates, 2);
    expect_box(candidates.boxes[0], 21, 21, 34, 34, 0.90F);
    expect_box(candidates.boxes[1], 26, 21, 39, 34, 0.80F);
    // 浮点框的 IoU=7/15 >0.45；整数框为 4/9 <0.45，NMS 应保留两个。
    postprocess.suppress(candidates);
    expect_count(candidates, 2);
}

void check_target_and_threshold() {
    auto prediction = empty_prediction();
    set_score(prediction, 0, 20, 30, 0, 0.25F);  // 等于门槛，不保留。
    set_score(prediction, 0, 21, 30, 0, 0.60F);
    set_score(prediction, 0, 21, 30, 16, 0.80F);  // dog 更高，不能当作 person。
    set_score(prediction, 0, 22, 30, 0, 0.90F);
    set_distances(prediction, 0, 22, 30, {1, 1, 1, 1});
    set_score(prediction, 0, 23, 30, 5, 0.75F);  // COCO 类别编号 5 是 bus。
    set_distances(prediction, 0, 23, 30, {1, 1, 1, 1});

    const auto people = lingmu::detector::YoloV8Postprocess("person", 0.25F, 0.45F)
        .decode(prediction, 640, 640, 640, 640, {});
    expect_count(people, 1);
    expect_box(people.boxes[0], 236, 172, 252, 188, 0.90F);

    const auto buses = lingmu::detector::YoloV8Postprocess("bus", 0.25F, 0.45F)
        .decode(prediction, 640, 640, 640, 640, {});
    if (buses.target != "bus")
        throw std::runtime_error("configured bus target was not preserved");
    expect_count(buses, 1);
    expect_box(buses.boxes[0], 236, 180, 252, 196, 0.75F);

    expect_rejected("unknown target", [] { lingmu::detector::YoloV8Postprocess("unknown", 0.25F, 0.45F); });
}

void check_early_exit_and_ties() {
    auto prediction = empty_prediction();
    for (int row = 20; row <= 23; ++row)
        set_distances(prediction, 0, row, 30, {1, 1, 1, 1});

    // person 被 bicycle 超过，但尚未扫描到目标 bus，必须继续。
    set_score(prediction, 0, 20, 30, 0, 0.20F);
    set_score(prediction, 0, 20, 30, 1, 0.50F);
    set_score(prediction, 0, 20, 30, 5, 0.90F);

    // 同分时编号较小的类别胜出：person(0) 与 bus(5) 同分，排除。
    set_score(prediction, 0, 21, 30, 0, 0.80F);
    set_score(prediction, 0, 21, 30, 5, 0.80F);

    // bus(5) 与 dog(16) 同分，保留 bus。
    set_score(prediction, 0, 22, 30, 5, 0.70F);
    set_score(prediction, 0, 22, 30, 16, 0.70F);

    // bus 暂时胜出，随后被更高分的 dog 取代，排除。
    set_score(prediction, 0, 23, 30, 5, 0.70F);
    set_score(prediction, 0, 23, 30, 16, 0.80F);

    const auto candidates = lingmu::detector::YoloV8Postprocess("bus", 0.25F, 0.45F)
        .decode(prediction, 640, 640, 640, 640, {});
    expect_count(candidates, 2);
    expect_box(candidates.boxes[0], 236, 156, 252, 172, 0.90F);
    expect_box(candidates.boxes[1], 236, 172, 252, 188, 0.70F);
}

void check_large_logits_and_clipped_coordinates() {
    auto prediction = empty_prediction();
    set_score(prediction, 0, 0, 0, 0, 0.90F);
    // exp(1000) 会溢出；稳定的 Softmax 应先减去最大分数。
    set_distances(prediction, 0, 0, 0, {1, 2, 3, 4}, 1000.0F);
    const auto candidates = lingmu::detector::YoloV8Postprocess("person", 0.25F, 0.45F)
        .decode(prediction, 640, 640, 640, 640, {});
    expect_count(candidates, 1);
    expect_box(candidates.boxes[0], 0, 0, 28, 36, 0.90F);
}

void check_nms_scores_and_greedy_selection() {
    lingmu::detector::DetectionCandidates candidates{"person", {
        {1, 1, 11, 11, 0.80F},
        {100, 100, 110, 110, 0.70F},
        {0, 0, 10, 10, 0.90F},
        {0, 0, 10, 10, 0.60F}
    }};
    lingmu::detector::YoloV8Postprocess("person", 0.25F, 0.45F).suppress(candidates);
    expect_count(candidates, 2);
    if (candidates.target != "person")
        throw std::runtime_error("NMS lost the configured target");
    expect_box(candidates.boxes[0], 0, 0, 10, 10, 0.90F);
    expect_box(candidates.boxes[1], 100, 100, 110, 110, 0.70F);

    // A/B、B/C 的 IoU 都为 3/7，A/C 为 1/9；B 被 A 去除后不能再去除 C。
    lingmu::detector::DetectionCandidates chain{"person", {
        {0, 0, 10, 10, 0.90F},
        {4, 0, 14, 10, 0.80F},
        {8, 0, 18, 10, 0.70F}
    }};
    lingmu::detector::YoloV8Postprocess("person", 0.25F, 0.30F).suppress(chain);
    expect_count(chain, 2);
    expect_box(chain.boxes[0], 0, 0, 10, 10, 0.90F);
    expect_box(chain.boxes[1], 8, 0, 18, 10, 0.70F);

    // 面积超过 int32 范围，IoU 应仍为 3/5，去除低分框。
    lingmu::detector::DetectionCandidates large{"person", {
        {0, 0, 100000, 100000, 0.90F},
        {25000, 0, 125000, 100000, 0.80F}
    }};
    lingmu::detector::YoloV8Postprocess("person", 0.25F, 0.45F).suppress(large);
    expect_count(large, 1);
    expect_box(large.boxes[0], 0, 0, 100000, 100000, 0.90F);
}

void check_nms_threshold_and_ties() {
    // 每个框面积为 6，重叠面积为 4，并集为 8，因此 IoU 恰好等于 0.5。
    const lingmu::detector::DetectionCandidates original{"person", {
        {0, 0, 3, 2, 0.90F}, {1, 0, 4, 2, 0.80F}
    }};
    auto at_threshold = original;
    lingmu::detector::YoloV8Postprocess("person", 0.25F, 0.50F).suppress(at_threshold);
    expect_count(at_threshold, 2);  // 只有严格大于门槛才去除。

    auto above_threshold = original;
    lingmu::detector::YoloV8Postprocess("person", 0.25F, 0.49F).suppress(above_threshold);
    expect_count(above_threshold, 1);
    expect_box(above_threshold.boxes[0], 0, 0, 3, 2, 0.90F);

    lingmu::detector::DetectionCandidates tied{"person", {
        {1, 1, 11, 11, 0.80F}, {0, 0, 10, 10, 0.80F}
    }};
    lingmu::detector::YoloV8Postprocess("person", 0.25F, 0.45F).suppress(tied);
    expect_count(tied, 1);
    expect_box(tied.boxes[0], 1, 1, 11, 11, 0.80F);  // 同分保留原顺序中靠前的框。

    lingmu::detector::DetectionCandidates touching{"person", {
        {0, 0, 10, 10, 0.90F}, {10, 0, 20, 10, 0.80F}
    }};
    lingmu::detector::YoloV8Postprocess("person", 0.25F, 0.0F).suppress(touching);
    expect_count(touching, 2);  // 仅边界接触时 IoU 为 0。

    lingmu::detector::DetectionCandidates identical{"person", {
        {0, 0, 10, 10, 0.90F}, {0, 0, 10, 10, 0.80F}
    }};
    lingmu::detector::YoloV8Postprocess("person", 0.25F, 1.0F).suppress(identical);
    expect_count(identical, 2);  // IoU=1 也没有严格超过门槛 1。
}

void check_decode_clipping_and_empty_results() {
    auto prediction = empty_prediction();
    set_score(prediction, 0, 0, 0, 0, 0.90F);
    set_distances(prediction, 0, 0, 0, {1, 2, 3, 4});
    set_score(prediction, 0, 79, 79, 0, 0.80F);
    set_distances(prediction, 0, 79, 79, {1, 2, 3, 4});
    set_score(prediction, 0, 10, 10, 0, 0.70F);
    set_distances(prediction, 0, 10, 10, {0, 1, 0, 1});  // 宽度为零。
    set_score(prediction, 0, 11, 11, 0, 0.60F);
    set_distances(prediction, 0, 11, 11, {1, 0, 1, 0});  // 高度为零。

    const lingmu::detector::YoloV8Postprocess postprocess("person", 0.25F, 0.45F);
    const auto candidates = postprocess.decode(prediction, 640, 640, 640, 640, {});
    expect_count(candidates, 2);
    expect_box(candidates.boxes[0], 0, 0, 28, 36, 0.90F);
    expect_box(candidates.boxes[1], 628, 620, 640, 640, 0.80F);

    expect_rejected("invalid model size", [&] {
        postprocess.decode(prediction, 0, 640, 640, 640, {});
    });
    expect_rejected("invalid original size", [&] {
        postprocess.decode(prediction, 640, 640, 0, 640, {});
    });
    expect_rejected("invalid letterbox scale", [&] {
        postprocess.decode(prediction, 640, 640, 640, 480, {0.0F, 0, 80});
    });

    lingmu::detector::DetectionCandidates empty{"person", {}};
    postprocess.suppress(empty);
    expect_count(empty, 0);
}

void check_clipping_before_nms() {
    auto prediction = empty_prediction();
    // 原始框分别为 [-116,-116,12,12] 和 [-4,-4,12,12]，IoU 只有 1/64。
    set_score(prediction, 0, 0, 0, 0, 0.90F);
    set_distances(prediction, 0, 0, 0, {15, 15, 1, 1});
    set_score(prediction, 0, 0, 1, 0, 0.80F);
    set_distances(prediction, 0, 0, 1, {2, 1, 0, 1});

    const lingmu::detector::YoloV8Postprocess postprocess("person", 0.25F, 0.45F);
    auto candidates = postprocess.decode(prediction, 640, 640, 640, 640, {});
    expect_count(candidates, 2);
    expect_box(candidates.boxes[0], 0, 0, 12, 12, 0.90F);
    expect_box(candidates.boxes[1], 0, 0, 12, 12, 0.80F);
    // decode 已把两个框裁剪为相同范围，NMS 应据此去重。
    postprocess.suppress(candidates);
    expect_count(candidates, 1);
    expect_box(candidates.boxes[0], 0, 0, 12, 12, 0.90F);
}

void check_letterbox_coordinates_and_scale() {
    auto prediction = empty_prediction();
    set_score(prediction, 0, 20, 30, 0, 0.90F);
    set_distances(prediction, 0, 20, 30, {5, 10, 6, 12});
    const lingmu::detector::YoloV8Postprocess postprocess("person", 0.25F, 0.45F);
    // 模型坐标为 [204,84,292,260]；当前摄像头上下各补 80 行。
    const auto landscape = postprocess.decode(prediction, 640, 640, 640, 480, {1.0F, 0, 80});
    expect_count(landscape, 1);
    expect_box(landscape.boxes[0], 204, 4, 292, 180, 0.90F);

    // 原图缩小一半后进入模型，还原时扣除补边，再把坐标乘二。
    const auto downscaled = postprocess.decode(prediction, 640, 640, 1280, 960, {0.5F, 0, 80});
    expect_count(downscaled, 1);
    expect_box(downscaled.boxes[0], 408, 8, 584, 360, 0.90F);

    const auto upscaled = postprocess.decode(prediction, 640, 640, 320, 240, {2.0F, 0, 80});
    expect_count(upscaled, 1);
    expect_box(upscaled.boxes[0], 102, 2, 146, 90, 0.90F);

    // 竖图左右各补 80 列；横坐标减去左补边，纵坐标不变。
    const auto portrait = postprocess.decode(prediction, 640, 640, 480, 640, {1.0F, 80, 0});
    expect_count(portrait, 1);
    expect_box(portrait.boxes[0], 124, 84, 212, 260, 0.90F);

    // 下一帧无人时返回空结果，不保留前一帧的候选框。
    const auto empty = postprocess.decode(empty_prediction(), 640, 640, 640, 480, {1.0F, 0, 80});
    expect_count(empty, 0);
}

void check_letterbox_clipping_before_nms() {
    auto prediction = empty_prediction();
    // 模型中的两个框：[-116,-44,12,84] 和 [-4,76,12,84]。
    // 扣除上补边 80，再裁剪到原画面，两者均为 [0,0,12,4]。
    set_score(prediction, 0, 9, 0, 0, 0.90F);
    set_distances(prediction, 0, 9, 0, {15, 15, 1, 1});
    set_score(prediction, 0, 10, 1, 0, 0.80F);
    set_distances(prediction, 0, 10, 1, {2, 1, 0, 0});
    // 分别完全落在上、下补边中的框，不应作为有效目标返回。
    set_score(prediction, 0, 0, 30, 0, 0.70F);
    set_distances(prediction, 0, 0, 30, {1, 1, 1, 1});
    set_score(prediction, 0, 79, 30, 0, 0.60F);
    set_distances(prediction, 0, 79, 30, {1, 1, 1, 1});

    const lingmu::detector::YoloV8Postprocess postprocess("person", 0.25F, 0.45F);
    auto candidates = postprocess.decode(prediction, 640, 640, 640, 480, {1.0F, 0, 80});
    expect_count(candidates, 2);
    expect_box(candidates.boxes[0], 0, 0, 12, 4, 0.90F);
    expect_box(candidates.boxes[1], 0, 0, 12, 4, 0.80F);
    postprocess.suppress(candidates);
    expect_count(candidates, 1);
    expect_box(candidates.boxes[0], 0, 0, 12, 4, 0.90F);
}

void check_invalid_outputs() {
    const auto prediction = empty_prediction();
    const lingmu::detector::YoloV8Postprocess decoder("person", 0.25F, 0.45F);
    expect_rejected("output count", [&] {
        auto invalid = prediction;
        invalid.outputs.pop_back();
        decoder.decode(invalid, 640, 640, 640, 640, {});
    });
    expect_rejected("output layout", [&] {
        auto invalid = prediction;
        invalid.outputs[0].layout = RKNN_TENSOR_NHWC;
        decoder.decode(invalid, 640, 640, 640, 640, {});
    });
    expect_rejected("output shape", [&] {
        auto invalid = prediction;
        invalid.outputs[0].shape[1] = 63;
        decoder.decode(invalid, 640, 640, 640, 640, {});
    });
    expect_rejected("output data length", [&] {
        auto invalid = prediction;
        invalid.outputs[0].values.pop_back();
        decoder.decode(invalid, 640, 640, 640, 640, {});
    });
}

}  // namespace

int main() {
    try {
        check_distances_and_strides();
        check_weighted_distance();
        check_decoded_integer_coordinates();
        check_rounding_bounds_and_empty_boxes();
        check_rounding_before_nms();
        check_target_and_threshold();
        check_early_exit_and_ties();
        check_large_logits_and_clipped_coordinates();
        check_nms_scores_and_greedy_selection();
        check_nms_threshold_and_ties();
        check_decode_clipping_and_empty_results();
        check_clipping_before_nms();
        check_letterbox_coordinates_and_scale();
        check_letterbox_clipping_before_nms();
        check_invalid_outputs();
        spdlog::info("yolov8_postprocess: all checks passed");
        return 0;
    } catch (const std::exception& error) {
        spdlog::error("yolov8_postprocess: {}", error.what());
        return 1;
    }
}
