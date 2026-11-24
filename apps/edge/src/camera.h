#pragma once

#include "CamFrame.h"
#include "config.h"

#include <cstdint>
#include <linux/videodev2.h>
#include <string>

namespace lingmu {

class Camera {
public:
    explicit Camera(const std::string& device, CamFramePool& pool);
    ~Camera();

    CamFrameMeta apply(const VideoSettings& config);
    void start();
    void output_block();

    Camera(const Camera&) = delete;
    Camera& operator=(const Camera&) = delete;

private:
    void queue_frame(std::uint32_t index, int buffer_fd);
    void queue_recycled_frames();

    int fd_;
    CamFramePool& pool_; /// 输出到 CamFramePool
    v4l2_pix_format format_{};
    std::uint32_t next_recycle_index_ = 0;
    std::uint64_t frame_id_ = 0;
    bool streaming_ = false;
};

}  // namespace lingmu
