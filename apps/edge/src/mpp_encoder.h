#pragma once

#include "config.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <mpp_buffer.h>
#include <rk_mpi.h>
#include <rk_venc_cfg.h>
#include <vector>

namespace lingmu {

struct CamFrameMeta;

// 逐帧从 DMA-BUF 编码 YUYV，交付完整 Annex-B H.264 帧。
class MppEncoder {
public:
    MppEncoder() = default;
    ~MppEncoder();
    MppEncoder(const MppEncoder&) = delete;
    MppEncoder& operator=(const MppEncoder&) = delete;

    void initialize(const VideoSettings& config, const CamFrameMeta& layout);
    void log_info() const;
    // 借用 fd 至本对象析构。取得完整帧后可归还采集槽。
    void encode_dma_buffer(int fd, std::size_t capacity);
    const std::vector<std::uint8_t>& encoded_frame() const noexcept { return encoded_frame_; }

private:
    RK_S32 get_setting(const char* name) const;

    MppCtx context_ = nullptr;
    MppApi* api_ = nullptr;
    MppEncCfg settings_ = nullptr;
    MppFrame frame_ = nullptr;
    std::map<int, MppBuffer> input_buffers_;
    std::vector<std::uint8_t> encoded_frame_;
};

}  // namespace lingmu
