#include "rga_unit.h"

#include <algorithm>
#include <cstring>
#include <im2d.hpp>
#include <limits>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <string>

namespace lingmu::common {
namespace {

// 与 RKNN Model Zoo 的 YOLOv8 示例 bg_color 一致；RGB 三分量均为 114。
constexpr std::uint8_t kLetterboxGray = 114;

}  // namespace

RGAUnit::RGAUnit(std::uint32_t width, std::uint32_t height, std::uint32_t rotation)
    : width_(width), height_(height), rotation_(rotation) {
    if (width == 0 || height == 0 || width % 2 != 0)
        throw std::invalid_argument("YUYV dimensions must be positive with an even width");
    if (rotation_ != 0 && rotation_ != 180)
        throw std::invalid_argument("RGA rotation must be 0 or 180 degrees");
    // YUYV 每像素占两字节；支持的两个角度均不改变尺寸和格式。
    const auto pixel_count = std::uint64_t(width) * height;
    // librga 的内存登记接口使用 int 表示字节数，分配前检查范围。
    if (pixel_count > static_cast<std::uint64_t>(std::numeric_limits<int>::max()) / 2)
        throw std::invalid_argument("image size exceeds the RGA buffer import range");
    const auto frame_size = pixel_count * 2;
    input_.resize(static_cast<std::size_t>(frame_size));
    // 0° 直接提供输入图像，无需登记 RGA 缓冲区或分配输出图像。
    if (rotation_ == 0) return;
    output_.resize(static_cast<std::size_t>(frame_size));

    try {
        // 登记一次并重复使用；登记不会复制图像，也不会接管内存所有权。
        input_handle_ = importbuffer_virtualaddr(input_.data(), static_cast<int>(frame_size));
        if (!input_handle_)
            throw std::runtime_error("importbuffer_virtualaddr input failed");
        output_handle_ = importbuffer_virtualaddr(output_.data(), static_cast<int>(frame_size));
        if (!output_handle_)
            throw std::runtime_error("importbuffer_virtualaddr output failed");
        source_ = wrapbuffer_handle(input_handle_, width, height, RK_FORMAT_YUYV_422);
        destination_ = wrapbuffer_handle(output_handle_, width, height, RK_FORMAT_YUYV_422);

        const auto status = imcheck_t(source_, destination_, {}, {}, {}, {},
                                      IM_HAL_TRANSFORM_ROT_180);
        if (status != IM_STATUS_NOERROR)
            throw std::runtime_error(std::string("RGA rotation check failed: ") + imStrError_t(status));
    } catch (...) {
        // 构造失败不会调用析构函数，先撤销已完成的登记，再由 vector 释放内存。
        release();
        throw;
    }
}

RGAUnit::~RGAUnit() { release(); }

void RGAUnit::release() noexcept {
    if (rgb_handle_) releasebuffer_handle(rgb_handle_);
    if (output_handle_) releasebuffer_handle(output_handle_);
    if (input_handle_) releasebuffer_handle(input_handle_);
    output_handle_ = 0;
    input_handle_ = 0;
    rgb_handle_ = 0;
}

void RGAUnit::copy_frame(const std::uint8_t* data) {
    std::memcpy(input_.data(), data, input_.size());
}

void RGAUnit::rotate() {
    if (rotation_ == 0) return;
    // 构造时已限制为 0° 或 180°；RGA 接收变换标志，而非角度数值。
    // 默认同步调用，返回成功时输出图像已经就绪。
    const auto status = imrotate(source_, destination_, IM_HAL_TRANSFORM_ROT_180);
    if (status != IM_STATUS_SUCCESS)
        throw std::runtime_error(std::string("RGA rotation failed: ") + imStrError_t(status));
}

const std::uint8_t* RGAUnit::data() const noexcept {
    return rotation_ == 0 ? input_.data() : output_.data();
}

void RGAUnit::prepare_rgb(std::uint8_t* pixels, std::uint32_t width,
                          std::uint32_t height) {
    if (rgb_handle_)
        throw std::logic_error("RGB output is already prepared");
    const auto pixel_count = std::uint64_t(width) * height;
    if (!pixels || width == 0 || height == 0 ||
        pixel_count > static_cast<std::uint64_t>(std::numeric_limits<int>::max()) / 3)
        throw std::invalid_argument("RGB dimensions exceed the RGA buffer import range");
    // RGB888 每像素三个字节；补边只填一次，之后仅覆盖中间的图像区域。
    const auto rgb_size = static_cast<int>(pixel_count * 3);
    std::fill_n(pixels, rgb_size, kLetterboxGray);
    rgb_handle_ = importbuffer_virtualaddr(pixels, rgb_size);
    if (!rgb_handle_)
        throw std::runtime_error("importbuffer_virtualaddr RGB output failed");
    rgb_destination_ = wrapbuffer_handle(rgb_handle_, width, height, RK_FORMAT_RGB_888);

    // 0° 旋转不会登记输入；颜色转换仍需要让 RGA 访问这块 YUYV 内存。
    if (!input_handle_) {
        input_handle_ = importbuffer_virtualaddr(input_.data(), static_cast<int>(input_.size()));
        if (!input_handle_)
            throw std::runtime_error("importbuffer_virtualaddr input failed");
        source_ = wrapbuffer_handle(input_handle_, width_, height_, RK_FORMAT_YUYV_422);
    }

    letterbox_.scale = std::min(static_cast<float>(width) / width_,
                               static_cast<float>(height) / height_);
    rgb_content_.width = static_cast<int>(width_ * letterbox_.scale);
    rgb_content_.height = static_cast<int>(height_ * letterbox_.scale);
    rgb_content_.x = (static_cast<int>(width) - rgb_content_.width) / 2;
    rgb_content_.y = (static_cast<int>(height) - rgb_content_.height) / 2;
    letterbox_.left = rgb_content_.x;
    letterbox_.top = rgb_content_.y;

    const auto& yuyv = rotation_ == 0 ? source_ : destination_;
    const auto status = imcheck_t(yuyv, rgb_destination_, {}, {}, rgb_content_, {}, IM_SYNC);
    if (status != IM_STATUS_NOERROR)
        throw std::runtime_error(std::string("RGA RGB check failed: ") + imStrError_t(status));
}

void RGAUnit::convert_to_rgb() {
    if (!rgb_handle_)
        throw std::logic_error("prepare RGB output before conversion");
    const auto& yuyv = rotation_ == 0 ? source_ : destination_;
    // 不同的输入/输出格式触发颜色转换；目标矩形指定缩放后图像的位置和尺寸。
    // IM_SYNC 等待硬件完成，返回成功后调用方才能读取 RGB 像素。
    const auto status = improcess(yuyv, rgb_destination_, {}, {}, rgb_content_, {}, IM_SYNC);
    if (status != IM_STATUS_SUCCESS)
        throw std::runtime_error(std::string("RGA RGB conversion failed: ") + imStrError_t(status));
}

void RGAUnit::log_info() const {
    spdlog::info("Rotation configured: {} degrees, input=YUYV, output=YUYV, "
                 "image_size={}x{}, frame_bytes={}",
                 rotation_, width_, height_, input_.size());
    if (rgb_handle_) {
        spdlog::info("RGB preprocessing: output={}x{}, format=RGB888, content={}x{}, "
                     "scale={}, left={}, top={}, padding_gray={}",
                     rgb_destination_.width, rgb_destination_.height,
                     rgb_content_.width, rgb_content_.height, letterbox_.scale,
                     letterbox_.left, letterbox_.top, kLetterboxGray);
    }
}

}  // namespace lingmu::common
