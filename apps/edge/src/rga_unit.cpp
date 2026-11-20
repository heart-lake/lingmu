#include "rga_unit.h"

#include <algorithm>
#include <cstring>
#include <im2d.hpp>
#include <spdlog/spdlog.h>

namespace lingmu {

// 与 RKNN Model Zoo 的 YOLOv8 示例 bg_color 一致；RGB 三分量均为 114。
constexpr std::uint8_t kLetterboxGray = 114;


RGAUnit::RGAUnit(std::uint32_t width, std::uint32_t height, std::uint32_t rotation)
    : width_(width), height_(height), rotation_(rotation) {
    // YUYV 每像素占两字节；支持的两个角度均不改变尺寸和格式。
    const auto frame_size = std::size_t(width) * height * 2;
    input_.resize(frame_size);
    // 0° 直接提供输入图像，无需登记 RGA 缓冲区或分配输出图像。
    if (rotation_ == 0) return;
    output_.resize(frame_size);

    // 登记一次并重复使用；登记不会复制图像，也不会接管内存所有权。
    input_handle_ = importbuffer_virtualaddr(input_.data(), static_cast<int>(frame_size));
    output_handle_ = importbuffer_virtualaddr(output_.data(), static_cast<int>(frame_size));
    source_ = wrapbuffer_handle(input_handle_, width, height, RK_FORMAT_YUYV_422);
    destination_ = wrapbuffer_handle(output_handle_, width, height, RK_FORMAT_YUYV_422);
}

RGAUnit::~RGAUnit() {
    if (rgb_handle_) releasebuffer_handle(rgb_handle_);
    if (output_handle_) releasebuffer_handle(output_handle_);
    if (input_handle_) releasebuffer_handle(input_handle_);
}

void RGAUnit::copy_frame(const std::uint8_t* data) {
    std::memcpy(input_.data(), data, input_.size());
}

void RGAUnit::rotate() {
    if (rotation_ == 0) return;
    // RGA 接收 180° 变换标志，并同步完成旋转。
    imrotate(source_, destination_, IM_HAL_TRANSFORM_ROT_180);
}

const std::uint8_t* RGAUnit::data() const noexcept {
    return rotation_ == 0 ? input_.data() : output_.data();
}

void RGAUnit::prepare_rgb(std::uint8_t* pixels, std::uint32_t width,
                          std::uint32_t height) {
    // RGB888 每像素三个字节；补边只填一次，之后仅覆盖中间的图像区域。
    const auto rgb_size = static_cast<int>(std::size_t(width) * height * 3);
    std::fill_n(pixels, rgb_size, kLetterboxGray);
    rgb_handle_ = importbuffer_virtualaddr(pixels, rgb_size);
    rgb_destination_ = wrapbuffer_handle(rgb_handle_, width, height, RK_FORMAT_RGB_888);

    // 0° 旋转不会登记输入；颜色转换仍需要让 RGA 访问这块 YUYV 内存。
    if (rotation_ == 0) {
        input_handle_ = importbuffer_virtualaddr(input_.data(), static_cast<int>(input_.size()));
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
}

void RGAUnit::convert_to_rgb() {
    const auto& yuyv = rotation_ == 0 ? source_ : destination_;
    // 不同的输入/输出格式触发颜色转换；目标矩形指定缩放后图像的位置和尺寸。
    // IM_SYNC 等待硬件完成，再返回给调用方读取 RGB 像素。
    improcess(yuyv, rgb_destination_, {}, {}, rgb_content_, {}, IM_SYNC);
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

}  // namespace lingmu
