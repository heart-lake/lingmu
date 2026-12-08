#include "inference.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <spdlog/spdlog.h>

namespace lingmu {

namespace {

constexpr int kPersonClass = 0;
constexpr int kClassCount = 80;
constexpr int kBins = 16;

float distance(const std::int8_t* logits, const std::array<float, 256>& weights) {
    float sum = 0.0F;
    float weighted_sum = 0.0F;
    for (int bin = 0; bin < kBins; ++bin) {
        const float weight = weights[static_cast<int>(logits[bin]) + 128];
        sum += weight;
        weighted_sum += bin * weight;
    }
    return weighted_sum / sum;
}

int coordinate(float value, int limit) {
    return static_cast<int>(std::lround(std::clamp(value, 0.0F, static_cast<float>(limit))));
}

float intersection_over_union(const DetectionBox& a, const DetectionBox& b) {
    const int width = std::max(0, std::min(a.right, b.right) - std::max(a.left, b.left));
    const int height = std::max(0, std::min(a.bottom, b.bottom) - std::max(a.top, b.top));
    const float intersection = static_cast<float>(width) * height;
    const float area_a = static_cast<float>(a.right - a.left) * (a.bottom - a.top);
    const float area_b = static_cast<float>(b.right - b.left) * (b.bottom - b.top);
    return intersection / (area_a + area_b - intersection);
}

}  // namespace

YoloDetector::YoloDetector(const CamFrameMeta& layout, const DetectorSettings& config)
    : layout_(layout), config_(config) {
    rknn_init(&context_, config_.model.data(), 0, RKNN_FLAG_DISABLE_FLUSH_INPUT_MEM_CACHE, nullptr);
    rknn_set_core_mask(context_, RKNN_NPU_CORE_0_1_2);

    rknn_tensor_attr attr{};
    rknn_query(context_, RKNN_QUERY_NATIVE_NHWC_INPUT_ATTR, &attr, sizeof(attr));
    const int width = static_cast<int>(attr.dims[2]);
    const int height = static_cast<int>(attr.dims[1]);
    input_ = rknn_create_mem(context_, attr.size_with_stride);
    // CPU 只初始化一次补边并刷入内存。此后每帧由 RGA 同步写入，直接交给 NPU。
    std::memset(input_->virt_addr, 114, attr.size_with_stride);
    rknn_mem_sync(context_, input_, RKNN_MEMORY_SYNC_TO_DEVICE);

    const auto handle = importbuffer_fd(input_->fd, static_cast<int>(attr.size_with_stride));
    const int stride = attr.w_stride == 0 ? width : static_cast<int>(attr.w_stride);
    destination_ = wrapbuffer_handle(handle, width, height, RK_FORMAT_RGB_888, stride, height);
    attr.type = RKNN_TENSOR_UINT8;
    attr.fmt = RKNN_TENSOR_NHWC;
    attr.pass_through = 0;
    rknn_set_io_mem(context_, input_, &attr);

    scale_ = std::min(static_cast<float>(width) / layout_.image_width,
                      static_cast<float>(height) / layout_.image_height);
    const int content_width = static_cast<int>(layout_.image_width * scale_);
    const int content_height = static_cast<int>(layout_.image_height * scale_);
    content_ = {(width - content_width) / 2, (height - content_height) / 2,
                content_width, content_height};

    for (std::size_t i = 0; i < heads_.size(); ++i) {
        auto& head = heads_[i];
        bind_output(head.distances, i * 3);
        bind_output(head.scores, i * 3 + 1);
        bind_output(head.score_sum, i * 3 + 2);
        const auto& scores = head.scores.attr;
        head.threshold = static_cast<int>(std::floor(config_.confidence_threshold / scores.scale)) +
                         scores.zp;
        // 256 种 INT8 数值共用指数表。常数偏移会在 softmax 的分子分母中抵消。
        for (int value = -128; value <= 127; ++value)
            head.weights[value + 128] = std::exp((value - 127) * head.distances.attr.scale);
    }
    spdlog::info("Detector ready: model={}, input={}x{}, NPU cores=0,1,2",
                 config_.model, width, height);
}

YoloDetector::~YoloDetector() {
    for (const auto& entry : sources_)
        releasebuffer_handle(entry.second.handle);
    releasebuffer_handle(destination_.handle);
    for (auto& head : heads_) {
        rknn_destroy_mem(context_, head.distances.memory);
        rknn_destroy_mem(context_, head.scores.memory);
        rknn_destroy_mem(context_, head.score_sum.memory);
    }
    rknn_destroy_mem(context_, input_);
    rknn_destroy(context_);
}

void YoloDetector::bind_output(Output& output, std::uint32_t index) {
    output.attr.index = index;
    rknn_query(context_, RKNN_QUERY_NATIVE_OUTPUT_ATTR, &output.attr, sizeof(output.attr));
    output.memory = rknn_create_mem(context_, output.attr.size_with_stride);
    rknn_set_io_mem(context_, output.memory, &output.attr);
}

void YoloDetector::prepare(const CamFrameBuf& frame) {
    const auto [entry, inserted] = sources_.try_emplace(frame.fd_);
    if (inserted) {
        const auto handle = importbuffer_fd(frame.fd_, static_cast<int>(frame.length));
        entry->second = wrapbuffer_handle(handle, layout_.image_width, layout_.image_height,
                                          RK_FORMAT_YUYV_422, layout_.stride / 2, layout_.image_height);
    }
    improcess(entry->second, destination_, {}, {}, content_, {}, IM_SYNC);
}

void YoloDetector::decode(const Head& head, std::vector<DetectionBox>& candidates) const {
    // 原生 NC1HWC2 布局中，每个网格有 16 个相邻通道，每条 DFL 边恰好占一组。
    const auto& score_attr = head.scores.attr;
    const int height = static_cast<int>(score_attr.dims[2]);
    const int width = static_cast<int>(score_attr.dims[3]);
    const int group_size = static_cast<int>(score_attr.dims[4]);
    const int cells = width * height;
    const int group_stride = cells * group_size;
    const float stride_x = static_cast<float>(destination_.width) / width;
    const float stride_y = static_cast<float>(destination_.height) / height;
    const auto* scores = static_cast<const std::int8_t*>(head.scores.memory->virt_addr);
    const auto* dfl = static_cast<const std::int8_t*>(head.distances.memory->virt_addr);

    for (int cell = 0; cell < cells; ++cell) {
        const auto* first_group = scores + cell * group_size;
        const int person = first_group[kPersonClass];
        if (person <= head.threshold)
            continue;
        // 只有 person 评分通过阈值的位置才比较其他分类，维持模型原本的最优类别语义。
        bool best = true;
        for (int group = 0; group < kClassCount / group_size && best; ++group) {
            const auto* start = first_group + group * group_stride;
            best = *std::max_element(start, start + group_size) <= person;
        }
        if (!best)
            continue;

        const auto* left = dfl + cell * kBins;
        const int side_stride = cells * kBins;
        const float x = static_cast<float>(cell % width) + 0.5F;
        const float y = static_cast<float>(cell / width) + 0.5F;
        DetectionBox box{
            coordinate(((x - distance(left, head.weights)) * stride_x - content_.x) / scale_,
                       layout_.image_width),
            coordinate(((y - distance(left + side_stride, head.weights)) * stride_y - content_.y) / scale_,
                       layout_.image_height),
            coordinate(((x + distance(left + 2 * side_stride, head.weights)) * stride_x - content_.x) / scale_,
                       layout_.image_width),
            coordinate(((y + distance(left + 3 * side_stride, head.weights)) * stride_y - content_.y) / scale_,
                       layout_.image_height),
            (person - score_attr.zp) * score_attr.scale};
        if (box.right > box.left && box.bottom > box.top)
            candidates.push_back(box);
    }
}

DetectionResult YoloDetector::detect(const CamFrameMeta& frame) {
    // 默认同步执行并刷新绑定的输出缓存；此处可按本帧原生 NC1HWC2 布局直接读。
    rknn_run(context_, nullptr);
    std::vector<DetectionBox> candidates;
    for (const auto& head : heads_)
        decode(head, candidates);

    DetectionResult result{frame.monotonous_id, frame.capture_timestamp_us,
                           frame.image_width, frame.image_height, "person", {}};
    std::stable_sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
        return a.score > b.score;
    });
    for (const auto& candidate : candidates) {
        const auto overlaps = [&](const auto& kept) {
            return intersection_over_union(candidate, kept) > config_.nms_threshold;
        };
        if (std::none_of(result.boxes.begin(), result.boxes.end(), overlaps))
            result.boxes.push_back(candidate);
    }
    return result;
}

}  // namespace lingmu
