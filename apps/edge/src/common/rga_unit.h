#pragma once

#include "letterbox_transform.h"

#include <cstddef>
#include <cstdint>
#include <im2d_type.h>
#include <vector>

namespace lingmu::common {

// 公共 RGA 图像处理组件；每个实例持有并复用自己的图像缓冲区。
class RGAUnit {
public:
    // 输入为紧密排列的 YUYV；rotation 的单位为度，支持 0 和 180。
    RGAUnit(std::uint32_t width, std::uint32_t height, std::uint32_t rotation);
    ~RGAUnit();
    RGAUnit(const RGAUnit&) = delete;
    RGAUnit& operator=(const RGAUnit&) = delete;

    // 复制完成后即可归还摄像头缓冲区。
    void copy_frame(const std::uint8_t* data);
    void rotate();
    // rotate 返回后可读取结果；下次 copy_frame、rotate 或析构前完成读取。
    const std::uint8_t* data() const noexcept;
    std::size_t size() const noexcept { return input_.size(); }

    // 初始化一次 RGB 输出，内存至少 width*height*3 字节，地址和尺寸保持固定。
    // 内存由调用方持有，必须比本实例更晚销毁。
    // 输出尺寸固定；保持输入比例，居中放置，其余区域填灰色。
    void prepare_rgb(std::uint8_t* pixels, std::uint32_t width, std::uint32_t height);
    // 将当前 YUYV 图像（有旋转时使用旋转结果）同步转换到已登记的 RGB 输出。
    void convert_to_rgb();
    const LetterboxTransform& letterbox() const noexcept { return letterbox_; }
    void log_info() const;

private:
    void release() noexcept;

    std::uint32_t width_;
    std::uint32_t height_;
    std::uint32_t rotation_;
    std::vector<std::uint8_t> input_;
    std::vector<std::uint8_t> output_;
    rga_buffer_handle_t input_handle_ = 0;
    rga_buffer_handle_t output_handle_ = 0;
    rga_buffer_t source_{};
    rga_buffer_t destination_{};
    rga_buffer_handle_t rgb_handle_ = 0;
    rga_buffer_t rgb_destination_{};
    im_rect rgb_content_{};
    LetterboxTransform letterbox_;
};

}  // namespace lingmu::common
