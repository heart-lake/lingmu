#include "mpp_encoder.h"
#include "CamFrame.h"

#include <mpp_frame.h>
#include <rk_venc_cmd.h>
#include <rk_venc_rc.h>
#include <spdlog/spdlog.h>

namespace lingmu {

struct EncoderSetting {
    const char* name;
    RK_S32 value;
};

void MppEncoder::initialize(const VideoSettings& config, const CamFrameMeta& layout) {
    mpp_create(&context_, &api_);
    mpp_init(context_, MPP_CTX_ENC, MPP_VIDEO_CodingAVC);
    mpp_enc_cfg_init(&settings_);
    api_->control(context_, MPP_ENC_GET_CFG, settings_);

    // 沿用 MPP 的 CBR 示例，控制范围为目标码率的 93.75% 到 106.25%。
    const auto bitrate = std::uint64_t(config.bitrate);
    const EncoderSetting settings[] = {
        {"prep:width", static_cast<RK_S32>(layout.image_width)},
        {"prep:height", static_cast<RK_S32>(layout.image_height)},
        {"prep:hor_stride", static_cast<RK_S32>(layout.stride)},
        {"prep:ver_stride", static_cast<RK_S32>(layout.image_height)},
        {"prep:format", MPP_FMT_YUV422_YUYV},
        {"rc:mode", MPP_ENC_RC_MODE_CBR},
        {"rc:bps_target", static_cast<RK_S32>(bitrate)},
        {"rc:bps_max", static_cast<RK_S32>(bitrate * 17 / 16)},
        {"rc:bps_min", static_cast<RK_S32>(bitrate * 15 / 16)},
        {"rc:fps_in_flex", 0},
        {"rc:fps_in_num", static_cast<RK_S32>(config.fps)},
        {"rc:fps_in_denom", 1},
        {"rc:fps_out_flex", 0},
        {"rc:fps_out_num", static_cast<RK_S32>(config.fps)},
        {"rc:fps_out_denom", 1},
        {"rc:gop", static_cast<RK_S32>(config.gop)},
        // Baseline / Level 3.1，沿用 MPP 默认的 I/P 参考结构。
        {"h264:profile", 66},
        {"h264:level", 31},
    };
    for (const auto& setting : settings)
        mpp_enc_cfg_set_s32(settings_, setting.name, setting.value);
    api_->control(context_, MPP_ENC_SET_CFG, settings_);
    api_->control(context_, MPP_ENC_GET_CFG, settings_);

    auto header_mode = MPP_ENC_HEADER_MODE_EACH_IDR;
    auto timeout = MPP_POLL_BLOCK;
    api_->control(context_, MPP_ENC_SET_HEADER_MODE, &header_mode);
    api_->control(context_, MPP_SET_OUTPUT_TIMEOUT, &timeout);

    mpp_frame_init(&frame_);
    mpp_frame_set_width(frame_, layout.image_width);
    mpp_frame_set_height(frame_, layout.image_height);
    mpp_frame_set_hor_stride(frame_, layout.stride);
    mpp_frame_set_ver_stride(frame_, layout.image_height);
    mpp_frame_set_fmt(frame_, MPP_FMT_YUV422_YUYV);
}

MppEncoder::~MppEncoder() {
    // 销毁编码上下文后才解除对采集缓冲区的引用。
    if (context_)
        mpp_destroy(context_);
    if (frame_)
        mpp_frame_deinit(&frame_);
    for (const auto& entry : input_buffers_)
        mpp_buffer_put(entry.second);
    if (settings_)
        mpp_enc_cfg_deinit(settings_);
}

void MppEncoder::encode_dma_buffer(int fd, std::size_t capacity) {
    const auto [entry, first_use] = input_buffers_.try_emplace(fd, nullptr);
    if (first_use) {
        MppBufferInfo info{};
        info.type = MPP_BUFFER_TYPE_EXT_DMA;
        info.fd = fd;
        info.size = capacity;
        mpp_buffer_import(&entry->second, &info);
    }

    encoded_frame_.clear();
    mpp_frame_set_buffer(frame_, entry->second);
    api_->encode_put_frame(context_, frame_);
    bool frame_complete = false;
    while (!frame_complete) {
        MppPacket packet = nullptr;
        api_->encode_get_packet(context_, &packet);
        if (!packet)
            continue;
        frame_complete = !mpp_packet_is_partition(packet) || mpp_packet_is_eoi(packet);
        const auto length = mpp_packet_get_length(packet);
        if (length != 0) {
            const auto* data = static_cast<const std::uint8_t*>(mpp_packet_get_pos(packet));
            encoded_frame_.insert(encoded_frame_.end(), data, data + length);
        }
        mpp_packet_deinit(&packet);
    }
    mpp_frame_set_buffer(frame_, nullptr);
}

RK_S32 MppEncoder::get_setting(const char* name) const {
    RK_S32 value = 0;
    mpp_enc_cfg_get_s32(settings_, name, &value);
    return value;
}

void MppEncoder::log_info() const {
    spdlog::info("MPP encoder configured: H.264 Baseline, level=3.1, input=YUYV");
    spdlog::info("MPP input: size={}x{}, horizontal_stride={} bytes, "
                 "vertical_stride={} rows",
                 get_setting("prep:width"), get_setting("prep:height"),
                 get_setting("prep:hor_stride"), get_setting("prep:ver_stride"));
    spdlog::info("MPP rate control: frame_rate={}/{} fps, CBR target={} bit/s, GOP={}",
                 get_setting("rc:fps_in_num"), get_setting("rc:fps_in_denom"),
                 get_setting("rc:bps_target"), get_setting("rc:gop"));
}

}  // namespace lingmu
