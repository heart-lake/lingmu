#pragma once

#include "video_config.h"

#include <cstddef>
#include <iosfwd>
#include <mpp_buffer.h>
#include <rk_mpi.h>
#include <rk_venc_cfg.h>

namespace lingmu {

// 逐帧编码紧密排列的 YUYV 图像，将 H.264 数据写入调用者提供的输出流。
class MppEncoder {
public:
    explicit MppEncoder(const VideoConfig& config);
    ~MppEncoder();
    MppEncoder(const MppEncoder&) = delete;
    MppEncoder& operator=(const MppEncoder&) = delete;

    void log_info() const;
    void write_header(std::ostream& output);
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
};

}  // namespace lingmu
