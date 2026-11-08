#pragma once

#include "config.h"

#include <cstddef>
#include <functional>
#include <iosfwd>
#include <mpp_buffer.h>
#include <rk_mpi.h>
#include <rk_venc_cfg.h>
#include <vector>

namespace lingmu::video {

// 逐帧编码紧密排列的 YUYV 图像，将 H.264 数据写入调用者提供的输出流。
class MppEncoder {
public:
    using FrameHandler = std::function<void(const std::uint8_t* data, std::size_t size)>;

    explicit MppEncoder(const Config& config);
    ~MppEncoder();
    MppEncoder(const MppEncoder&) = delete;
    MppEncoder& operator=(const MppEncoder&) = delete;

    void log_info() const;
    void write_header(std::ostream& output);
    // 开始编码前设置；在 encode/finish 的调用线程交付完整 Annex-B 帧，指针仅在回调内有效。
    void set_frame_handler(FrameHandler handler);
    void request_keyframe();
    // 先复制，再归还摄像头缓冲区；encode 返回后才能复制下一帧。
    void copy_frame(const std::uint8_t* data);
    void encode(std::ostream& output);
    void finish(std::ostream& output);

private:
    RK_S32 get_setting(const char* name) const;
    void write_packet(std::ostream& output);
    bool receive_packet(std::ostream& output);
    void release() noexcept;

    MppCtx context_ = nullptr;
    MppApi* api_ = nullptr;
    MppEncCfg settings_ = nullptr;
    MppBufferGroup buffer_group_ = nullptr;
    MppBuffer input_buffer_ = nullptr;
    MppFrame frame_ = nullptr;
    MppPacket packet_ = nullptr;
    std::size_t frame_size_ = 0;
    FrameHandler frame_handler_;
    std::vector<std::uint8_t> encoded_frame_;
    bool frame_complete_ = true;
};

}  // namespace lingmu::video
