#pragma once

#include "config.h"
#include "detection_result.h"
#include "RtpPacket.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <mpp_buffer.h>
#include <rk_mpi.h>
#include <rk_venc_cfg.h>
#include <vector>

namespace lingmu {

struct CamFrameMeta;

// MPP 直接写入按槽号导入的 DMA-BUF；NALU 引用在该输出槽复用前有效。
class MppEncoder {
public:
    MppEncoder() = default;
    ~MppEncoder();
    MppEncoder(const MppEncoder&) = delete;
    MppEncoder& operator=(const MppEncoder&) = delete;

    static std::size_t output_capacity(const CamFrameMeta& layout);
    void initialize(const VideoSettings& config, const CamFrameMeta& layout,
                    const std::vector<int>& output_fds);
    void log_info() const;
    void request_keyframe();
    // 借用 fd 至本对象析构。取得完整帧后可归还采集槽。
    const std::vector<NALUwithStartCode>& encode_dma_buffer(
        int fd, std::size_t capacity, std::size_t output_slot,
        const std::vector<DetectionBox>& boxes = {});

private:
    RK_S32 get_setting(const char* name) const;

    MppCtx context_ = nullptr;
    MppApi* api_ = nullptr;
    MppEncCfg settings_ = nullptr;
    MppFrame frame_ = nullptr;
    std::map<int, MppBuffer> input_buffers_;
    std::vector<MppBuffer> output_buffers_;
    std::vector<NALUwithStartCode> nals_;
};

}  // namespace lingmu
