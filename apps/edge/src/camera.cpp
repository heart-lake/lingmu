#include "camera.h"

#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace lingmu {

Camera::Camera(const std::string& device, CamFramePool& pool)
    : fd_(::open(device.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC)), pool_(pool) {}

Camera::~Camera() {
    if (streaming_) {
        const int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        ::ioctl(fd_, VIDIOC_STREAMOFF, &type);
    }
    ::close(fd_);
}

/**
 * @brief 应用视频采集配置
 * 
 * @param config 
 */
CamFrameMeta Camera::apply(const VideoSettings& config) {
    // 配置采集格式和帧率
    v4l2_format format{};
    format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    format.fmt.pix.width = config.width;
    format.fmt.pix.height = config.height;
    format.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
    format.fmt.pix.field = V4L2_FIELD_NONE;
    ::ioctl(fd_, VIDIOC_S_FMT, &format);
    format_ = format.fmt.pix;

    v4l2_streamparm frame_interval{};
    frame_interval.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    frame_interval.parm.capture.timeperframe = {1, config.fps};
    ::ioctl(fd_, VIDIOC_S_PARM, &frame_interval);

    // 禁止自动曝光通过降低采集帧率延长曝光时间。
    v4l2_control dynamic_framerate{V4L2_CID_EXPOSURE_AUTO_PRIORITY, 0};
    ::ioctl(fd_, VIDIOC_S_CTRL, &dynamic_framerate);

    v4l2_requestbuffers buffers{};
    buffers.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buffers.memory = V4L2_MEMORY_DMABUF;
    buffers.count = config.buffers;
    ::ioctl(fd_, VIDIOC_REQBUFS, &buffers);
    const auto capture_fds = pool_.set_pool(
        static_cast<int>(buffers.count), static_cast<int>(format_.sizeimage));
    for (std::uint32_t index = 0; index < capture_fds.size(); ++index)
        queue_frame(index, capture_fds[index]);
    return {0, 0, format_.width, format_.height, format_.bytesperline, format_.sizeimage};
}

/**
 * @brief 开始视频流
 * 
 */
void Camera::start() {
    const int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    ::ioctl(fd_, VIDIOC_STREAMON, &type);
    streaming_ = true;
}

/**
 * @brief 回收已用完的缓冲区，并尝试取一帧发布到 CamFramePool
 * 
 */
void Camera::output_block() {
    queue_recycled_frames();

    v4l2_buffer captured{};
    captured.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    captured.memory = V4L2_MEMORY_DMABUF;
    // 驱动出队时才填入槽位对应的 fd。
    captured.m.fd = -1;
    ::ioctl(fd_, VIDIOC_DQBUF, &captured);
    if (captured.m.fd == -1) {
        ::usleep(1000);
        return;
    }

    if (frame_id_ == 0)
        next_recycle_index_ = captured.index;

    // UVC 驱动提供 CLOCK_MONOTONIC 采集时间戳。
    const auto timestamp = static_cast<std::int64_t>(captured.timestamp.tv_sec) * 1000000 +
                           captured.timestamp.tv_usec;
    const CamFrame frame{{captured.m.fd, nullptr, format_.sizeimage},
                         {++frame_id_, timestamp, format_.width, format_.height,
                          format_.bytesperline, captured.bytesused}};
    pool_.input_put(frame);
}

void Camera::queue_recycled_frames() {
    // 当前采集链路约定槽号循环递增，帧池按发布顺序回收。
    const int count = pool_.cnt_need_to_recycle();
    const auto slot_count = pool_.buf_cnt();
    for (int recycled = 0; recycled < count; ++recycled) {
        queue_frame(next_recycle_index_, pool_.recycle_one().buf.fd_);
        if (++next_recycle_index_ == slot_count)
            next_recycle_index_ = 0;
    }
}

void Camera::queue_frame(std::uint32_t index, int buffer_fd) {
    v4l2_buffer buffer{};
    buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buffer.memory = V4L2_MEMORY_DMABUF;
    buffer.index = index;
    buffer.m.fd = buffer_fd;
    buffer.length = format_.sizeimage;
    ::ioctl(fd_, VIDIOC_QBUF, &buffer);
}

}  // namespace lingmu
