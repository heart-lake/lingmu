#include "rgb_image.h"

// stb 把实现也放在头文件中；只在这一个 .cpp 定义宏，避免重复编译实现。
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <algorithm>
#include <array>
#include <limits>
#include <memory>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <utility>

namespace lingmu::detector {
namespace {

constexpr int kBoxLineWidth = 2;  // 向框内绘制两像素宽的线条。
constexpr std::array<std::uint8_t, STBI_rgb> kBoxColor{0, 255, 0};  // RGB 纯绿色。

}  // namespace

RgbImage::RgbImage(std::string path) : path_(std::move(path)) {
    // STBI_rgb 强制输出 RGB 三通道；nullptr 表示无需取得文件原本的通道数。
    // 临时接管 stb 的内存，复制到 vector 后自动调用 stbi_image_free。
    const std::unique_ptr<std::uint8_t, decltype(&stbi_image_free)> decoded(
        stbi_load(path_.c_str(), &width_, &height_, nullptr, STBI_rgb), stbi_image_free);
    if (!decoded)
        throw std::runtime_error("stbi_load failed for " + path_ + ": " + stbi_failure_reason());
    const auto bytes = static_cast<std::size_t>(width_) * height_ * STBI_rgb;
    data_.assign(decoded.get(), decoded.get() + bytes);
}

RgbImage::RgbImage(int width, int height) : width_(width), height_(height) {
    if (width <= 0 || height <= 0 || width > std::numeric_limits<int>::max() / STBI_rgb)
        throw std::invalid_argument("RGB dimensions must be positive and fit the PNG row size");
    data_.resize(static_cast<std::size_t>(width) * height * STBI_rgb);
}

std::size_t RgbImage::size() const noexcept {
    return data_.size();
}

void RgbImage::draw_box_pixel(int x, int y) {
    auto* pixel = data_.data() + (static_cast<std::size_t>(y) * width_ + x) * STBI_rgb;
    std::copy(kBoxColor.begin(), kBoxColor.end(), pixel);
}

void RgbImage::draw_box(int left, int top, int right, int bottom) {
    // 右/下边界不属于框内像素，因此绘制时减 1。
    // 例如 right=640 对应最后绘制第 639 列，避免把框边界当作像素索引。
    for (int inset = 0; inset < kBoxLineWidth; ++inset) {
        const int x1 = left + inset;
        const int y1 = top + inset;
        const int x2 = right - 1 - inset;
        const int y2 = bottom - 1 - inset;
        if (x1 > x2 || y1 > y2) break;  // 小框不能继续向内缩进。
        for (int x = x1; x <= x2; ++x) {
            draw_box_pixel(x, y1);
            draw_box_pixel(x, y2);
        }
        for (int y = y1; y <= y2; ++y) {
            draw_box_pixel(x1, y);
            draw_box_pixel(x2, y);
        }
    }
}

void RgbImage::save_png(const std::filesystem::path& path) const {
    const auto directory = path.parent_path();
    if (!directory.empty()) std::filesystem::create_directories(directory);
    if (!stbi_write_png(path.c_str(), width_, height_, STBI_rgb, data_.data(), width_ * STBI_rgb))
        throw std::runtime_error("stbi_write_png failed for " + path.string());
}

void RgbImage::log_info() const {
    spdlog::info("Image: source={}, size={}x{}, format=RGB, bytes_per_pixel={}, bytes={}",
                 path_.empty() ? "RGB memory buffer" : path_,
                 width_, height_, STBI_rgb, size());
}

}  // namespace lingmu::detector
