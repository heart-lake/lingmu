#include "mpp_encoder.h"

#include <array>
#include <cstring>
#include <limits>
#include <mpp_frame.h>
#include <ostream>
#include <rk_venc_cmd.h>
#include <rk_venc_rc.h>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <string>
#include <utility>

namespace lingmu::video {
namespace {

constexpr std::size_t kMaxEncodedFrameSize = 16 * 1024 * 1024;

}  // namespace

MppEncoder::MppEncoder(const Config& config) {
    // 沿用 MPP 的 CBR 示例：上限为目标码率的 106.25%，留出 6.25% 控制余量。
    const auto bitrate_max = std::uint64_t(config.bitrate) * 17 / 16;
    if (bitrate_max > std::numeric_limits<RK_S32>::max())
        throw std::invalid_argument("bitrate: CBR upper bound exceeds the MPP 32-bit range");

    try {
        if (mpp_create(&context_, &api_) != MPP_OK)
            throw std::runtime_error("mpp_create failed");
        if (mpp_init(context_, MPP_CTX_ENC, MPP_VIDEO_CodingAVC) != MPP_OK)
            throw std::runtime_error("mpp_init H.264 encoder failed");
        if (mpp_enc_cfg_init(&settings_) != MPP_OK)
            throw std::runtime_error("mpp_enc_cfg_init failed");
        if (api_->control(context_, MPP_ENC_GET_CFG, settings_) != MPP_OK)
            throw std::runtime_error("MPP_ENC_GET_CFG failed");

        const struct {
            const char* name;
            RK_S32 value;
        } settings[] = {
            {"prep:width", static_cast<RK_S32>(config.width)},
            {"prep:height", static_cast<RK_S32>(config.height)},
            {"prep:hor_stride", static_cast<RK_S32>(config.width * 2)},
            {"prep:ver_stride", static_cast<RK_S32>(config.height)},
            {"prep:format", MPP_FMT_YUV422_YUYV},
            {"rc:mode", MPP_ENC_RC_MODE_CBR},
            {"rc:bps_target", static_cast<RK_S32>(config.bitrate)},
            {"rc:bps_max", static_cast<RK_S32>(bitrate_max)},
            // 下限为目标码率的 93.75%，与上限形成上下各 6.25% 的控制余量。
            {"rc:bps_min", static_cast<RK_S32>(std::uint64_t(config.bitrate) * 15 / 16)},
            {"rc:fps_in_flex", 0},
            {"rc:fps_in_num", static_cast<RK_S32>(config.fps)},
            {"rc:fps_in_denom", 1},
            {"rc:fps_out_flex", 0},
            {"rc:fps_out_num", static_cast<RK_S32>(config.fps)},
            {"rc:fps_out_denom", 1},
            {"rc:gop", static_cast<RK_S32>(config.gop)},
            // Baseline / Level 3.1；沿用 MPP 默认的 I/P 参考结构，不使用 B 帧。
            {"h264:profile", 66},
            {"h264:level", 31},
        };
        for (const auto& setting : settings)
            if (mpp_enc_cfg_set_s32(settings_, setting.name, setting.value) != MPP_OK)
                throw std::runtime_error(std::string("MPP setting failed: ") + setting.name);
        if (api_->control(context_, MPP_ENC_SET_CFG, settings_) != MPP_OK)
            throw std::runtime_error("MPP_ENC_SET_CFG failed");
        if (api_->control(context_, MPP_ENC_GET_CFG, settings_) != MPP_OK)
            throw std::runtime_error("MPP_ENC_GET_CFG failed");
        for (const auto& setting : settings)
            if (get_setting(setting.name) != setting.value)
                throw std::runtime_error(std::string("MPP did not accept setting: ") + setting.name);

        auto header_mode = MPP_ENC_HEADER_MODE_EACH_IDR;
        if (api_->control(context_, MPP_ENC_SET_HEADER_MODE, &header_mode) != MPP_OK)
            throw std::runtime_error("MPP_ENC_SET_HEADER_MODE failed");

        // 取得编码结果最多等待两秒，与摄像头的等待上限一致。
        auto timeout = static_cast<MppPollType>(2000);
        if (api_->control(context_, MPP_SET_OUTPUT_TIMEOUT, &timeout) != MPP_OK)
            throw std::runtime_error("MPP_SET_OUTPUT_TIMEOUT failed");

        if (mpp_buffer_group_get_internal(&buffer_group_,
                                         MPP_BUFFER_TYPE_DRM | MPP_BUFFER_FLAGS_CACHABLE) != MPP_OK)
            throw std::runtime_error("mpp_buffer_group_get_internal failed");
        // YUYV 每像素占两字节，摄像头已保证各行紧密排列。
        frame_size_ = std::size_t(config.width) * config.height * 2;
        if (mpp_buffer_get(buffer_group_, &input_buffer_, frame_size_) != MPP_OK)
            throw std::runtime_error("mpp_buffer_get input frame failed");
        if (mpp_frame_init(&frame_) != MPP_OK)
            throw std::runtime_error("mpp_frame_init failed");
        mpp_frame_set_width(frame_, config.width);
        mpp_frame_set_height(frame_, config.height);
        mpp_frame_set_hor_stride(frame_, config.width * 2);
        mpp_frame_set_ver_stride(frame_, config.height);
        mpp_frame_set_fmt(frame_, MPP_FMT_YUV422_YUYV);
        mpp_frame_set_buffer(frame_, input_buffer_);
    } catch (...) {
        // 构造抛出异常时不会调用本对象的析构函数，需要释放已创建的资源。
        release();
        throw;
    }
}

MppEncoder::~MppEncoder() { release(); }

void MppEncoder::release() noexcept {
    // 输出包可能引用编码器内部的内存，必须先释放包，再销毁编码器。
    if (packet_)
        mpp_packet_deinit(&packet_);
    if (context_)
        mpp_destroy(context_);
    if (frame_)
        mpp_frame_deinit(&frame_);
    if (input_buffer_)
        mpp_buffer_put(input_buffer_);
    if (buffer_group_)
        mpp_buffer_group_put(buffer_group_);
    if (settings_)
        mpp_enc_cfg_deinit(settings_);
    context_ = nullptr;
    api_ = nullptr;
    settings_ = nullptr;
    input_buffer_ = nullptr;
    buffer_group_ = nullptr;
}

void MppEncoder::write_header(std::ostream& output) {
    // MPP 1.1.0 的 H.264 编码器以 1 KiB 保存 SPS/PPS，见 h264e_api_v2.c。
    std::array<std::uint8_t, 1024> header{};
    if (mpp_packet_init(&packet_, header.data(), header.size()) != MPP_OK)
        throw std::runtime_error("mpp_packet_init header failed");
    mpp_packet_set_length(packet_, 0);
    if (api_->control(context_, MPP_ENC_GET_HDR_SYNC, packet_) != MPP_OK)
        throw std::runtime_error("MPP_ENC_GET_HDR_SYNC failed");
    write_packet(output);
}

void MppEncoder::set_frame_handler(FrameHandler handler) {
    frame_handler_ = std::move(handler);
}

void MppEncoder::request_keyframe() {
    if (api_->control(context_, MPP_ENC_SET_IDR_FRAME, nullptr) != MPP_OK)
        throw std::runtime_error("MPP_ENC_SET_IDR_FRAME failed");
}

void MppEncoder::copy_frame(const std::uint8_t* data) {
    void* destination = mpp_buffer_get_ptr(input_buffer_);
    if (!destination)
        throw std::runtime_error("mpp_buffer_get_ptr input frame failed");
    // CPU 访问前后同步缓存，保证编码硬件能够读到本次复制的图像。
    if (mpp_buffer_sync_begin(input_buffer_) != MPP_OK)
        throw std::runtime_error("mpp_buffer_sync_begin failed");
    std::memcpy(destination, data, frame_size_);
    if (mpp_buffer_sync_end(input_buffer_) != MPP_OK)
        throw std::runtime_error("mpp_buffer_sync_end failed");
}

void MppEncoder::encode(std::ostream& output) {
    if (api_->encode_put_frame(context_, frame_) != MPP_OK)
        throw std::runtime_error("encode_put_frame failed");
    do {
        receive_packet(output);
    } while (!frame_complete_);
}

bool MppEncoder::receive_packet(std::ostream& output) {
    if (api_->encode_get_packet(context_, &packet_) != MPP_OK || !packet_)
        throw std::runtime_error("encode_get_packet failed or timed out");
    const bool eos = mpp_packet_get_eos(packet_) != 0;
    frame_complete_ = !mpp_packet_is_partition(packet_) || mpp_packet_is_eoi(packet_);
    const auto length = mpp_packet_get_length(packet_);
    if (frame_handler_ && length != 0) {
        if (length > kMaxEncodedFrameSize - encoded_frame_.size())
            throw std::runtime_error("encoded H.264 frame exceeds the 16 MiB limit");
        const auto* data = static_cast<const std::uint8_t*>(mpp_packet_get_pos(packet_));
        encoded_frame_.insert(encoded_frame_.end(), data, data + length);
    }

    write_packet(output);
    if (frame_complete_ && frame_handler_ && !encoded_frame_.empty()) {
        try {
            frame_handler_(encoded_frame_.data(), encoded_frame_.size());
        } catch (...) {
            encoded_frame_.clear();
            throw;
        }
        encoded_frame_.clear();
    }
    return eos;
}

void MppEncoder::write_packet(std::ostream& output) {
    const auto length = mpp_packet_get_length(packet_);
    if (length != 0)
        output.write(static_cast<const char*>(mpp_packet_get_pos(packet_)),
                     static_cast<std::streamsize>(length));
    if (!output)
        throw std::runtime_error("write H.264 output failed");
    mpp_packet_deinit(&packet_);
}

void MppEncoder::finish(std::ostream& output) {
    // 空图像加 EOS 表示没有后续输入，读到输出 EOS 后才结束。
    mpp_frame_set_buffer(frame_, nullptr);
    mpp_frame_set_eos(frame_, 1);
    if (api_->encode_put_frame(context_, frame_) != MPP_OK)
        throw std::runtime_error("encode_put_frame EOS failed");
    bool eos = false;
    do {
        eos = receive_packet(output) || eos;
    } while (!eos || !frame_complete_);
}

RK_S32 MppEncoder::get_setting(const char* name) const {
    RK_S32 value = 0;
    if (mpp_enc_cfg_get_s32(settings_, name, &value) != MPP_OK)
        throw std::runtime_error(std::string("MPP setting read failed: ") + name);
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

}  // namespace lingmu::video
