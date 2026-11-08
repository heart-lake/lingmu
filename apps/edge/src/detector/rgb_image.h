#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace lingmu::detector {

// 持有连续 RGB 像素；每个像素的红、绿、蓝分量各占一个字节。
class RgbImage {
public:
    explicit RgbImage(std::string path);
    // 为实时图像分配固定大小的 RGB 内存，供 RGA 写入。
    RgbImage(int width, int height);
    RgbImage(const RgbImage&) = delete;
    RgbImage& operator=(const RgbImage&) = delete;

    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }
    std::uint8_t* data() noexcept { return data_.data(); }
    const std::uint8_t* data() const noexcept { return data_.data(); }
    std::size_t size() const noexcept;
    void log_info() const;
    // 传入 decode 裁剪后的有效框；绘制绿色边框，坐标单位为图片像素。
    void draw_box(int left, int top, int right, int bottom);
    void save_png(const std::filesystem::path& path) const;

private:
    void draw_box_pixel(int x, int y);

    std::string path_;
    int width_ = 0;
    int height_ = 0;
    std::vector<std::uint8_t> data_;
};

}  // namespace lingmu::detector
