#include "rknn_model.h"

#include "rgb_image.h"

#include <algorithm>
#include <fmt/ranges.h>
#include <limits>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <utility>

namespace lingmu::detector {

RknnModel::RknnModel(std::string path) : path_(std::move(path)) {
    // size=0 表示传入文件路径，由 Runtime 读取模型；flag=0 使用默认初始化选项。
    const int result = rknn_init(&context_, path_.data(), 0, 0, nullptr);
    if (result != RKNN_SUCC)
        throw std::runtime_error("rknn_init failed for " + path_ +
                                 " (code=" + std::to_string(result) + ")");
}

RknnModel::~RknnModel() { rknn_destroy(context_); }

void RknnModel::log_info() const {
    if (!spdlog::should_log(spdlog::level::info)) return;
    rknn_sdk_version version{};
    int result = rknn_query(context_, RKNN_QUERY_SDK_VERSION, &version, sizeof(version));
    if (result != RKNN_SUCC)
        throw std::runtime_error("rknn_query SDK version failed (code=" +
                                 std::to_string(result) + ")");

    rknn_input_output_num counts{};
    result = rknn_query(context_, RKNN_QUERY_IN_OUT_NUM, &counts, sizeof(counts));
    if (result != RKNN_SUCC)
        throw std::runtime_error("rknn_query input/output counts failed (code=" +
                                 std::to_string(result) + ")");

    spdlog::info("RKNN model loaded: path={}, runtime={}, NPU driver={}, inputs={}, outputs={}",
                 path_, version.api_version, version.drv_version,
                 counts.n_input, counts.n_output);
    log_tensors(RKNN_QUERY_INPUT_ATTR, counts.n_input);
    log_tensors(RKNN_QUERY_OUTPUT_ATTR, counts.n_output);
}

void RknnModel::log_tensors(rknn_query_cmd command, std::uint32_t count) const {
    if (!spdlog::should_log(spdlog::level::debug)) return;
    const char* direction = command == RKNN_QUERY_INPUT_ATTR ? "input" : "output";
    for (std::uint32_t index = 0; index < count; ++index) {
        rknn_tensor_attr attribute{};
        // index 指定要查询第几组输入或输出，其余属性由 Runtime 填写。
        attribute.index = index;
        const int result = rknn_query(context_, command, &attribute, sizeof(attribute));
        if (result != RKNN_SUCC)
            throw std::runtime_error("rknn_query tensor attributes failed (code=" +
                                     std::to_string(result) + ")");

        spdlog::debug("RKNN {} tensor: index={}, name={}, shape=[{}], "
                      "layout={}, type={}, elements={}, bytes={}",
                      direction, attribute.index, attribute.name,
                      fmt::join(attribute.dims, attribute.dims + attribute.n_dims, ","),
                      get_format_string(attribute.fmt), get_type_string(attribute.type),
                      attribute.n_elems, attribute.size);
    }
}

rknn_tensor_attr RknnModel::image_input_attribute() const {
    rknn_tensor_attr attribute{};
    const int result = rknn_query(context_, RKNN_QUERY_INPUT_ATTR, &attribute, sizeof(attribute));
    if (result != RKNN_SUCC)
        throw std::runtime_error("rknn_query input attributes failed (code=" +
                                 std::to_string(result) + ")");
    // 当前模型接收单张 NHWC RGB 图像，维度依次为 [1, height, width, 3]。
    if (attribute.fmt != RKNN_TENSOR_NHWC || attribute.n_dims != 4 ||
        attribute.dims[0] != 1 || attribute.dims[3] != 3 ||
        attribute.dims[1] == 0 || attribute.dims[2] == 0 ||
        attribute.dims[1] > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        attribute.dims[2] > static_cast<std::uint32_t>(std::numeric_limits<int>::max()))
        throw std::invalid_argument("model requires a single NHWC RGB image input");
    return attribute;
}

InferenceResult RknnModel::infer(const RgbImage& image) {
    /* 查询输入张量数量和输出张量数量 */
    rknn_input_output_num counts{};
    int result = rknn_query(context_, RKNN_QUERY_IN_OUT_NUM, &counts, sizeof(counts));
    if (result != RKNN_SUCC)
        throw std::runtime_error("rknn_query input/output counts failed (code=" +
                                 std::to_string(result) + ")");
    if (counts.n_input != 1)
        throw std::invalid_argument("inference requires a model with one image input");

    /* 检查输入张量格式 */
    const auto input_attribute = image_input_attribute();
    if (input_attribute.dims[1] != static_cast<std::uint32_t>(image.height()) ||
        input_attribute.dims[2] != static_cast<std::uint32_t>(image.width()))
        throw std::invalid_argument("image dimensions must match the model's single NHWC RGB input");

    /* 开辟保存输出张量所需的内存 */
    InferenceResult prediction;
    prediction.outputs.resize(counts.n_output);
    std::vector<rknn_output> outputs(counts.n_output);
    for (std::uint32_t index = 0; index < counts.n_output; ++index) {
        rknn_tensor_attr attribute{};
        attribute.index = index;
        result = rknn_query(context_, RKNN_QUERY_OUTPUT_ATTR, &attribute, sizeof(attribute));
        if (result != RKNN_SUCC)
            throw std::runtime_error("rknn_query output attributes failed (code=" +
                                     std::to_string(result) + ")");
        // 在取得 Runtime 缓冲区前分配空间；随后复制 float 数值不会再分配内存。
        auto& tensor = prediction.outputs[index];
        tensor.shape.assign(attribute.dims, attribute.dims + attribute.n_dims);
        tensor.layout = attribute.fmt;
        tensor.values.resize(attribute.n_elems);
        outputs[index].index = index;
        outputs[index].want_float = 1;  // 让 Runtime 将输出转换为 C++ float（FP32）。
    }

    /* 输入张量 */
    rknn_input input{};
    input.index = 0;
    // SDK 的 buf 使用 void*；仅为适配接口移除指针的 const 限定，传入现有像素。
    input.buf = const_cast<std::uint8_t*>(image.data());
    input.size = static_cast<std::uint32_t>(image.size());
    input.pass_through = 0;  // 按下面描述的 UINT8/NHWC 输入适配模型，不直接透传。
    input.type = RKNN_TENSOR_UINT8;
    input.fmt = RKNN_TENSOR_NHWC;
    result = rknn_inputs_set(context_, counts.n_input, &input);
    if (result != RKNN_SUCC)
        throw std::runtime_error("rknn_inputs_set failed (code=" + std::to_string(result) + ")");

    result = rknn_run(context_, nullptr);
    if (result != RKNN_SUCC)
        throw std::runtime_error("rknn_run failed (code=" + std::to_string(result) + ")");

    /* 获取输出张量 */
    // is_prealloc 保持零值，由 Runtime 分配输出缓冲区。
    result = rknn_outputs_get(context_, counts.n_output, outputs.data(), nullptr);
    if (result != RKNN_SUCC)
        throw std::runtime_error("rknn_outputs_get failed (code=" + std::to_string(result) + ")");
    for (std::uint32_t index = 0; index < counts.n_output; ++index)
        std::copy_n(static_cast<const float*>(outputs[index].buf),
                    prediction.outputs[index].values.size(), prediction.outputs[index].values.data());
    result = rknn_outputs_release(context_, counts.n_output, outputs.data());
    if (result != RKNN_SUCC)
        throw std::runtime_error("rknn_outputs_release failed (code=" + std::to_string(result) + ")");
    return prediction;
}

void InferenceResult::log_debug() const {
    if (!spdlog::should_log(spdlog::level::debug)) return;
    constexpr std::size_t kPreviewCount = 8;  // 每组只显示前 8 个数值。
    spdlog::debug("Inference completed: {} output tensors (FP32)", outputs.size());
    for (std::size_t index = 0; index < outputs.size(); ++index) {
        const auto& values = outputs[index].values;
        const auto end = values.begin() + std::min(values.size(), kPreviewCount);
        spdlog::debug("Inference output: index={}, elements={}, bytes={}, first=[{}]",
                      index, values.size(), values.size() * sizeof(float),
                      fmt::join(values.begin(), end, ","));
    }
}

}  // namespace lingmu::detector
