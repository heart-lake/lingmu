#pragma once

#include "config.h"

#include <cstddef>
#include <cstdint>
#include <linux/videodev2.h>
#include <string>
#include <vector>

namespace lingmu::video {

struct CaptureSettings {
    v4l2_pix_format format{};
    v4l2_fract frame_interval{};

    void log_info() const;
};

// 持有设备和 MMAP 缓冲区，提供采集的启动、取帧和归还操作。
class V4l2Capture {
public:
    explicit V4l2Capture(const std::string& device);
    ~V4l2Capture();
    V4l2Capture(const V4l2Capture&) = delete;
    V4l2Capture& operator=(const V4l2Capture&) = delete;

    v4l2_capability query_capabilities() const;
    void log_capabilities(const v4l2_capability& capability) const;
    CaptureSettings configure(const Config& config);
    void prepare_buffers(std::uint32_t count);
    void log_buffers() const;
    void start();
    v4l2_buffer dequeue_frame();
    // 使用 dequeue_frame() 返回的索引，只在取出后到归还前读取图像。
    const std::uint8_t* frame_data(std::uint32_t index) const;
    void queue_frame(std::uint32_t index);
    void log_frame(const v4l2_buffer& frame) const;

private:
    struct MappedBuffer {
        void* address;
        std::size_t length;
    };

    int fd_;
    std::vector<MappedBuffer> buffers_;
    std::size_t minimum_frame_size_ = 0;
    bool streaming_ = false;
};

}  // namespace lingmu::video
