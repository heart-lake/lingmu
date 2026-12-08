#include "mpp_encoder.h"
#include "CamFrame.h"

#include <algorithm>
#include <mpp_frame.h>
#include <mpp_meta.h>
#include <rk_venc_cmd.h>
#include <rk_venc_rc.h>
#include <spdlog/spdlog.h>

namespace lingmu {

struct EncoderSetting {
    const char* name;
    RK_S32 value;
};

std::size_t MppEncoder::output_capacity(const CamFrameMeta& layout) {
    // 与 Rockchip mpi_enc_utils 的 YUYV 输出缓冲区容量相同。
    const auto align64 = [](std::size_t n) { return (n + 63) & ~std::size_t{63}; };
    return align64(layout.stride) * align64(layout.image_height) * 2;
}

static MppBuffer import_dma_buffer(int fd, std::size_t capacity) {
    MppBufferInfo info{};
    info.type = MPP_BUFFER_TYPE_EXT_DMA;
    info.fd = fd;
    info.size = capacity;
    MppBuffer buffer = nullptr;
    mpp_buffer_import(&buffer, &info);
    return buffer;
}

void MppEncoder::initialize(const VideoSettings& config, const CamFrameMeta& layout,
                            const std::vector<int>& output_fds) {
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
        {"split:mode", MPP_ENC_SPLIT_BY_BYTE},
        {"split:arg", 1000},  // 给 RTP 预留空间；发送时按实际 NALU 长度打包。
        {"split:out", MPP_ENC_SPLIT_OUT_SEGMENT},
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

    for (int fd : output_fds)
        output_buffers_.push_back(import_dma_buffer(fd, output_capacity(layout)));
}

MppEncoder::~MppEncoder() {
    // 销毁编码上下文后才解除对采集缓冲区的引用。
    if (context_)
        mpp_destroy(context_);
    if (frame_)
        mpp_frame_deinit(&frame_);
    for (const auto& entry : input_buffers_)
        mpp_buffer_put(entry.second);
    for (auto buffer : output_buffers_)
        mpp_buffer_put(buffer);
    if (settings_)
        mpp_enc_cfg_deinit(settings_);
}

void MppEncoder::request_keyframe() {
    api_->control(context_, MPP_ENC_SET_IDR_FRAME, nullptr);
}

static void draw_person_boxes(MppBuffer buffer, int stride, const std::vector<DetectionBox>& boxes) {
    // YUYV 两个相邻像素共享色度。每个绿色边像素对以一次四字节写入完成。
    constexpr std::uint32_t green = 150u | (64u << 8) | (150u << 16) | (32u << 24);
    mpp_buffer_sync_begin(buffer);
    auto* pixels = static_cast<std::uint8_t*>(mpp_buffer_get_ptr(buffer));
    for (const auto& box : boxes) {
        const int first = box.left / 2;
        const int end = (box.right + 1) / 2;
        for (int y = box.top; y < box.bottom; ++y) {
            auto* row = reinterpret_cast<std::uint32_t*>(pixels + y * stride);
            if (y < box.top + 2 || y >= box.bottom - 2)
                std::fill(row + first, row + end, green);
            else {
                row[first] = green;
                row[end - 1] = green;
            }
        }
    }
    mpp_buffer_sync_end(buffer);
}

const std::vector<NALUwithStartCode>& MppEncoder::encode_dma_buffer(
    int fd, std::size_t capacity, std::size_t output_slot, const std::vector<DetectionBox>& boxes) {
    const auto [entry, first_use] = input_buffers_.try_emplace(fd, nullptr);
    if (first_use)
        entry->second = import_dma_buffer(fd, capacity);

    if (!boxes.empty())
        draw_person_boxes(entry->second, mpp_frame_get_hor_stride(frame_), boxes);

    const auto output = output_buffers_[output_slot];
    MppPacket packet = nullptr;
    mpp_packet_init_with_buffer(&packet, output);
    mpp_packet_set_length(packet, 0);
    mpp_meta_set_packet(mpp_frame_get_meta(frame_), KEY_OUTPUT_PACKET, packet);
    mpp_frame_set_buffer(frame_, entry->second);
    api_->encode_put_frame(context_, frame_);
    api_->encode_get_packet(context_, &packet);
    mpp_frame_set_buffer(frame_, nullptr);

    nals_.clear();
    mpp_buffer_sync_ro_begin(output);
    auto* base = static_cast<std::uint8_t*>(mpp_packet_get_data(packet));
    for (auto* seg = mpp_packet_get_segment_info(packet); seg; seg = seg->next) {
        // VEPU580 有时会在有效码流末尾报告一个零长度 segment。
        if (seg->len == 0)
            continue;
        auto* start = base + seg->offset;
        NALUwithStartCode nal{};
        nal.data = start;
        nal.offset = seg->offset;
        nal.size = seg->len;
        nal.prefix_size = start[2] == 1 ? 3 : 4;
        nal.nal_header = start[nal.prefix_size];
        nals_.push_back(nal);
    }
    mpp_buffer_sync_ro_end(output);
    mpp_packet_deinit(&packet);
    return nals_;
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
