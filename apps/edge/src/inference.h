#pragma once

#include "CamFrame.h"
#include "config.h"
#include "detection_result.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <im2d.hpp>
#include <rknn_api.h>
#include <unordered_map>
#include <vector>

namespace lingmu {

// RKNN Model Zoo YOLOv8 INT8 三个检测尺度，每个尺度输出 DFL、分类和辅助评分。
class YoloDetector final {
public:
    YoloDetector(const CamFrameMeta& layout, const DetectorSettings& config);
    ~YoloDetector();
    YoloDetector(const YoloDetector&) = delete;
    YoloDetector& operator=(const YoloDetector&) = delete;

    // RGA 同步返回后即可回收摄像头帧，NPU 使用独立输入缓冲。
    void prepare(const CamFrameBuf& frame);
    DetectionResult detect(const CamFrameMeta& frame);

private:
    struct Output {
        rknn_tensor_attr attr{};
        rknn_tensor_mem* memory{};
    };
    struct Head {
        Output distances, scores, score_sum;
        std::array<float, 256> weights;
        int threshold;
    };

    void bind_output(Output& output, std::uint32_t index);
    void decode(const Head& head, std::vector<DetectionBox>& candidates) const;

    CamFrameMeta layout_;
    DetectorSettings config_;
    rknn_context context_{};
    rknn_tensor_mem* input_{};
    rga_buffer_t destination_{};
    std::unordered_map<int, rga_buffer_t> sources_;
    im_rect content_{};
    float scale_;
    std::array<Head, 3> heads_;
};

}  // namespace lingmu
