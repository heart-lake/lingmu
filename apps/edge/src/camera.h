#pragma once

#include "CamFrame.h"
#include "config.h"

#include <cstdint>
#include <linux/videodev2.h>
#include <string>
#include <vector>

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
    struct RotationSlot;
    void prepare_rotation();
    void queue_frame(std::uint32_t index);
    void queue_recycled_frames();

    int fd_;
    CamFramePool& pool_; /// 输出到 CamFramePool
    v4l2_pix_format format_{};
    std::vector<int> output_fds_;
    std::vector<RotationSlot> rotation_slots_;
    std::uint64_t frame_id_ = 0;
    bool streaming_ = false;
};

}  // namespace lingmu
