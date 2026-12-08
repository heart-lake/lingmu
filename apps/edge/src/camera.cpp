#include "camera.h"

#include <algorithm>
#include <fcntl.h>
#include <im2d.hpp>
#include <linux/dma-heap.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace lingmu {

struct Camera::RotationSlot {
    int capture_fd;
    rga_buffer_t source;
    rga_buffer_t destination;
};

Camera::Camera(const std::string& device, CamFramePool& pool)
    : fd_(::open(device.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC)), pool_(pool) {}

Camera::~Camera() {
    if (streaming_) {
        const int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        ::ioctl(fd_, VIDIOC_STREAMOFF, &type);
    }
    ::close(fd_);
    for (const auto& slot : rotation_slots_) {
        releasebuffer_handle(slot.source.handle);
        releasebuffer_handle(slot.destination.handle);
        ::close(slot.capture_fd);
    }
}

void Camera::prepare_rotation() {
    const auto import = [this](int fd) {
        const auto handle = importbuffer_fd(fd, static_cast<int>(format_.sizeimage));
        // YUYV 的 V4L2 行跨度以字节计，RGA 的行跨度以像素计。
        return wrapbuffer_handle(handle, format_.width, format_.height, RK_FORMAT_YUYV_422,
                                 format_.bytesperline / 2, format_.height);
    };
    const int heap = ::open("/dev/dma_heap/system-uncached", O_RDWR | O_CLOEXEC);
    rotation_slots_.reserve(output_fds_.size());
    for (int output_fd : output_fds_) {
        dma_heap_allocation_data allocation{};
        allocation.len = format_.sizeimage;
        allocation.fd_flags = O_RDWR | O_CLOEXEC;
        ::ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &allocation);
        const int capture_fd = static_cast<int>(allocation.fd);
        rotation_slots_.push_back({capture_fd, import(capture_fd), import(output_fd)});
    }
    ::close(heap);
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
    output_fds_ = pool_.set_pool(
        static_cast<int>(buffers.count), static_cast<int>(format_.sizeimage));
    if (config.rotation == 180)
        prepare_rotation();
    for (std::uint32_t index = 0; index < buffers.count; ++index)
        queue_frame(index);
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

    pollfd camera{fd_, POLLIN, 0};
    ::poll(&camera, 1, 20);
    if (!(camera.revents & POLLIN))
        return;

    v4l2_buffer captured{};
    captured.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    captured.memory = V4L2_MEMORY_DMABUF;
    ::ioctl(fd_, VIDIOC_DQBUF, &captured);

    if (!rotation_slots_.empty()) {
        const auto& slot = rotation_slots_[captured.index];
        imrotate(slot.source, slot.destination, IM_HAL_TRANSFORM_ROT_180);
    }

    // UVC 驱动提供 CLOCK_MONOTONIC 采集时间戳。
    const auto timestamp = static_cast<std::int64_t>(captured.timestamp.tv_sec) * 1000000 +
                           captured.timestamp.tv_usec;
    const CamFrame frame{{output_fds_[captured.index], nullptr, format_.sizeimage},
                         {++frame_id_, timestamp, format_.width, format_.height,
                          format_.bytesperline, captured.bytesused}};
    pool_.input_put(frame);
}

void Camera::queue_recycled_frames() {
    // 消费者读完旋转结果后，才允许相机再次使用配对的采集槽。
    const int count = pool_.cnt_need_to_recycle();
    for (int recycled = 0; recycled < count; ++recycled) {
        const int output_fd = pool_.recycle_one().buf.fd_;
        const auto slot = std::find(output_fds_.begin(), output_fds_.end(), output_fd);
        queue_frame(static_cast<std::uint32_t>(slot - output_fds_.begin()));
    }
}

void Camera::queue_frame(std::uint32_t index) {
    v4l2_buffer buffer{};
    buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buffer.memory = V4L2_MEMORY_DMABUF;
    buffer.index = index;
    buffer.m.fd = rotation_slots_.empty() ? output_fds_[index] : rotation_slots_[index].capture_fd;
    buffer.length = format_.sizeimage;
    ::ioctl(fd_, VIDIOC_QBUF, &buffer);
}

}  // namespace lingmu
