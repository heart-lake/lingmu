#pragma once

#include <cstdint>
#include <rknn_api.h>
#include <string>
#include <vector>

namespace lingmu::detector {

class RgbImage;

// shape/layout 描述数组如何排列；values 保存 Runtime 转换后的 FP32 数值。
struct OutputTensor {
    std::vector<std::uint32_t> shape;
    rknn_tensor_format layout = RKNN_TENSOR_UNDEFINED;
    std::vector<float> values;
};

// vector 拥有这些输出，不依赖 Runtime 输出缓冲区。
struct InferenceResult {
    std::vector<OutputTensor> outputs;

    void log_debug() const;
};

// 持有已加载的 RKNN 模型；对象销毁时释放 Runtime 为它分配的资源。
class RknnModel {
public:
    explicit RknnModel(std::string path);
    ~RknnModel();
    RknnModel(const RknnModel&) = delete;
    RknnModel& operator=(const RknnModel&) = delete;

    void log_info() const;
    // 查询并校验单张 NHWC RGB 图像输入；dims 为 [1, height, width, 3]。
    rknn_tensor_attr image_input_attribute() const;
    InferenceResult infer(const RgbImage& image);

private:
    void log_tensors(rknn_query_cmd command, std::uint32_t count) const;

    std::string path_;
    rknn_context context_ = 0;
};

}  // namespace lingmu::detector
