#pragma once

#include "config.h"

#include <cstddef>
#include <cstdint>
#include <linux/videodev2.h>
#include <string>
#include <vector>

namespace lingmu {

struct CaptureSettings {
    v4l2_pix_format format{};
    v4l2_fract frame_interval{};

    void log_info() const;
};

// 持有设备和 MMAP 缓冲区，提供采集的启动、取帧和归还操作。
struct CamFrameBuf {
    void* address;
    std::size_t length;
};

class Camera {
public:
    explicit Camera(const std::string& device);
    ~Camera();

    v4l2_capability query_capabilities() const;
    void log_capabilities(const v4l2_capability& capability) const;
    CaptureSettings configure(const VideoSettings& config);
    void prepare_buffers(std::uint32_t count);
    void log_buffers() const;
    void start();
    v4l2_buffer dequeue_frame();
    // 使用 dequeue_frame() 返回的索引，只在取出后到归还前读取图像。
    const std::uint8_t* frame_data(std::uint32_t index) const;
    void queue_frame(std::uint32_t index);
    void log_frame(const v4l2_buffer& frame) const;

    Camera(const Camera&) = delete;
    Camera& operator=(const Camera&) = delete;
private:
    int fd_;
    std::vector<CamFrameBuf> buffers_;
    std::size_t minimum_frame_size_ = 0;
    bool streaming_ = false;
};

}  // namespace lingmu
