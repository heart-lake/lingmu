#include "v4l2_capture.h"

#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <system_error>
#include <unistd.h>

namespace lingmu::video {

void CaptureSettings::log_info() const {
    spdlog::info("Camera configured: {}x{} YUYV, bytes_per_line={}, image_size={}, "
                 "frame_interval={}/{} s, configured_fps={}",
                 format.width, format.height, format.bytesperline, format.sizeimage,
                 frame_interval.numerator, frame_interval.denominator,
                 frame_interval.denominator / frame_interval.numerator);
}

V4l2Capture::V4l2Capture(const std::string& device)
    : fd_(::open(device.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC)) {
    if (fd_ < 0)
        throw std::system_error(errno, std::generic_category(), "open " + device);
}

V4l2Capture::~V4l2Capture() {
    if (streaming_) {
        const int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        ::ioctl(fd_, VIDIOC_STREAMOFF, &type);
    }
    for (const auto& buffer : buffers_)
        ::munmap(buffer.address, buffer.length);
    ::close(fd_);
}

v4l2_capability V4l2Capture::query_capabilities() const {
    v4l2_capability capability{};
    if (::ioctl(fd_, VIDIOC_QUERYCAP, &capability) < 0)
        throw std::system_error(errno, std::generic_category(), "VIDIOC_QUERYCAP");
    const auto required = V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_STREAMING;
    if ((capability.device_caps & required) != required)
        throw std::runtime_error("camera must support single-planar video capture and streaming I/O");
    return capability;
}

void V4l2Capture::log_capabilities(const v4l2_capability& capability) const {
    // V4L2 用字节数组保存名称，按字符文本传给格式化接口。
    spdlog::info("Camera driver: {}, card={}",
                 reinterpret_cast<const char*>(capability.driver),
                 reinterpret_cast<const char*>(capability.card));
    spdlog::info("Camera capabilities: single-planar video capture, streaming I/O");
}

CaptureSettings V4l2Capture::configure(const Config& config) {
    v4l2_format format{};
    format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    format.fmt.pix.width = config.width;
    format.fmt.pix.height = config.height;
    format.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
    format.fmt.pix.field = V4L2_FIELD_NONE;
    if (::ioctl(fd_, VIDIOC_S_FMT, &format) < 0)
        throw std::system_error(errno, std::generic_category(), "VIDIOC_S_FMT");
    const auto& pixel = format.fmt.pix;
    const auto row_bytes = std::uint64_t(config.width) * 2;
    const auto frame_bytes = row_bytes * config.height;
    if (pixel.width != config.width || pixel.height != config.height ||
        pixel.pixelformat != V4L2_PIX_FMT_YUYV || pixel.field != V4L2_FIELD_NONE ||
        pixel.bytesperline != row_bytes || pixel.sizeimage < frame_bytes)
        throw std::runtime_error("camera did not accept tightly packed YUYV at the requested size");

    v4l2_streamparm frame_interval{};
    frame_interval.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    frame_interval.parm.capture.timeperframe = {1, config.fps};
    if (::ioctl(fd_, VIDIOC_S_PARM, &frame_interval) < 0)
        throw std::system_error(errno, std::generic_category(), "VIDIOC_S_PARM");
    const auto interval = frame_interval.parm.capture.timeperframe;
    if (interval.numerator == 0 || interval.denominator == 0 ||
        std::uint64_t(interval.numerator) * config.fps != interval.denominator)
        throw std::runtime_error("camera did not accept the requested frame interval");
    minimum_frame_size_ = static_cast<std::size_t>(frame_bytes);
    return {pixel, interval};
}

void V4l2Capture::prepare_buffers(std::uint32_t count) {
    v4l2_requestbuffers buffers{};
    buffers.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buffers.memory = V4L2_MEMORY_MMAP;
    buffers.count = count;
    if (::ioctl(fd_, VIDIOC_REQBUFS, &buffers) < 0)
        throw std::system_error(errno, std::generic_category(), "VIDIOC_REQBUFS");
    if (buffers.count == 0)
        throw std::runtime_error("camera allocated no MMAP buffers");

    // 先为记录留足空间，避免映射成功后因列表扩容失败而丢失地址。
    buffers_.reserve(buffers.count);
    for (std::uint32_t index = 0; index < buffers.count; ++index) {
        v4l2_buffer buffer{};
        buffer.type = buffers.type;
        buffer.memory = buffers.memory;
        buffer.index = index;
        if (::ioctl(fd_, VIDIOC_QUERYBUF, &buffer) < 0)
            throw std::system_error(errno, std::generic_category(), "VIDIOC_QUERYBUF");
        void* address = ::mmap(nullptr, buffer.length, PROT_READ | PROT_WRITE, MAP_SHARED,
                               fd_, buffer.m.offset);
        if (address == MAP_FAILED)
            throw std::system_error(errno, std::generic_category(), "mmap camera buffer");
        buffers_.push_back({address, buffer.length});
    }
}

void V4l2Capture::log_buffers() const {
    spdlog::info("Camera buffers: mapped={}", buffers_.size());
    for (std::size_t index = 0; index < buffers_.size(); ++index)
        spdlog::debug("Camera buffer: index={}, length={}, address={}",
                      index, buffers_[index].length, buffers_[index].address);
}

void V4l2Capture::start() {
    for (std::uint32_t index = 0; index < buffers_.size(); ++index)
        queue_frame(index);

    const int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (::ioctl(fd_, VIDIOC_STREAMON, &type) < 0)
        throw std::system_error(errno, std::generic_category(), "VIDIOC_STREAMON");
    streaming_ = true;
}

v4l2_buffer V4l2Capture::dequeue_frame() {
    pollfd descriptor{fd_, POLLIN, 0};
    const int result = ::poll(&descriptor, 1, 2000);
    if (result <= 0 || !(descriptor.revents & POLLIN) ||
        (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)))
        throw std::system_error(result < 0 ? errno : EIO, std::generic_category(), "poll camera");

    v4l2_buffer buffer{};
    buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buffer.memory = V4L2_MEMORY_MMAP;
    if (::ioctl(fd_, VIDIOC_DQBUF, &buffer) < 0)
        throw std::system_error(errno, std::generic_category(), "VIDIOC_DQBUF");
    // 帧描述沿用驱动的 CLOCK_MONOTONIC 采集时间戳。
    if (buffer.index >= buffers_.size() || (buffer.flags & V4L2_BUF_FLAG_ERROR) ||
        (buffer.flags & V4L2_BUF_FLAG_TIMESTAMP_MASK) != V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC ||
        buffer.bytesused < minimum_frame_size_ || buffer.bytesused > buffers_[buffer.index].length)
        throw std::runtime_error("camera returned an invalid frame or a non-monotonic timestamp");
    return buffer;
}

const std::uint8_t* V4l2Capture::frame_data(std::uint32_t index) const {
    return static_cast<const std::uint8_t*>(buffers_[index].address);
}

void V4l2Capture::queue_frame(std::uint32_t index) {
    v4l2_buffer buffer{};
    buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buffer.memory = V4L2_MEMORY_MMAP;
    buffer.index = index;
    if (::ioctl(fd_, VIDIOC_QBUF, &buffer) < 0)
        throw std::system_error(errno, std::generic_category(), "VIDIOC_QBUF");
}

void V4l2Capture::log_frame(const v4l2_buffer& frame) const {
    spdlog::debug("Captured frame: buffer_index={}, bytes_used={}, sequence={}",
                  frame.index, frame.bytesused, frame.sequence);
}

}  // namespace lingmu::video
