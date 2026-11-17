#include "peer_connection.h"
#include "time_sync_channel.h"

#include <chrono>
#include <exception>
#include <rtc/datachannel.hpp>
#include <rtc/h264rtppacketizer.hpp>
#include <rtc/peerconnection.hpp>
#include <rtc/plihandler.hpp>
#include <rtc/rtcpnackresponder.hpp>
#include <rtc/rtcpsrreporter.hpp>
#include <spdlog/spdlog.h>
#include <sstream>
#include <stdexcept>
#include <string>

namespace lingmu::video {
namespace {

constexpr std::uint8_t kVideoPayloadType = 96;
constexpr std::uint32_t kVideoSsrc = 1;
constexpr char kVideoCname[] = "lingmu-video";

void write_big_endian(rtc::binary& bytes, std::size_t offset,
                      std::uint64_t value, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i)
        bytes[offset + i] = std::byte((value >> ((count - i - 1) * 8)) & 0xff);
}

struct FrameHeaders {
    bool idr = false;
    bool sps = false;
    bool pps = false;
};

FrameHeaders inspect_frame(const std::uint8_t* data, std::size_t size) {
    FrameHeaders headers;
    for (std::size_t i = 0; i + 3 < size; ++i) {
        if (data[i] != 0 || data[i + 1] != 0)
            continue;

        std::size_t prefix = 0;
        if (data[i + 2] == 1)
            prefix = 3;
        else if (i + 4 < size && data[i + 2] == 0 && data[i + 3] == 1)
            prefix = 4;
        if (prefix == 0)
            continue;

        const auto type = data[i + prefix] & 0x1f;
        headers.idr = headers.idr || type == 5;
        headers.sps = headers.sps || type == 7;
        headers.pps = headers.pps || type == 8;
        i += prefix;
    }
    return headers;
}

}  // namespace

PeerConnection::PeerConnection() = default;

PeerConnection::~PeerConnection() {
    std::shared_ptr<rtc::PeerConnection> peer;
    std::shared_ptr<rtc::Track> track;
    std::unique_ptr<common::TimeSyncChannel> time_sync;
    std::shared_ptr<rtc::DataChannel> video_timing;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        offer_handler_ = nullptr;
        peer = std::move(peer_);
        track = std::move(video_track_);
        time_sync = std::move(time_sync_channel_);
        video_timing = std::move(video_timing_channel_);
    }

    time_sync.reset();
    if (video_timing) {
        video_timing->resetCallbacks();
        try {
            video_timing->close();
        } catch (const std::exception& error) {
            spdlog::warn("Closing video_timing channel failed: {}", error.what());
        }
    }
    if (track) {
        track->resetCallbacks();
        track->setMediaHandler(nullptr);
    }
    if (!peer)
        return;

    // 先解除并等待 ICE 回调，确保回调不会访问已销毁的成员。
    peer->resetCallbacks();
    try {
        peer->close();
    } catch (const std::exception& error) {
        spdlog::warn("Closing video PeerConnection failed: {}", error.what());
    }
}

void PeerConnection::start_offer() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (peer_) {
        spdlog::warn("Ignoring repeated preview request; video PeerConnection already exists");
        return;
    }

    rtc::Configuration config;
    // 当前为局域网直连，不配置外部 STUN/TURN；由会话显式生成一次 offer。
    config.disableAutoNegotiation = true;
    peer_ = std::make_shared<rtc::PeerConnection>(config);
    peer_->onStateChange([this](rtc::PeerConnection::State state) {
        const bool connected = state == rtc::PeerConnection::State::Connected;
        connected_.store(connected);
        std::ostringstream text;
        text << state;
        spdlog::info("Video PeerConnection state: {}", text.str());
    });
    peer_->onGatheringStateChange(
        [this](rtc::PeerConnection::GatheringState state) {
            if (state != rtc::PeerConnection::GatheringState::Complete)
                return;

            std::function<void(const std::string&)> handler;
            std::string sdp;
            {
                std::lock_guard<std::mutex> handler_lock(mutex_);
                handler = offer_handler_;
                if (peer_) {
                    const auto description = peer_->localDescription();
                    if (description &&
                        description->type() == rtc::Description::Type::Offer)
                        sdp = std::string(*description);
                }
            }
            if (sdp.empty()) {
                spdlog::error("Video ICE gathering completed without a local offer");
                return;
            }
            if (handler)
                handler(sdp);
        });

    rtc::Description::Video video("video", rtc::Description::Direction::SendOnly);
    video.addH264Codec(kVideoPayloadType,
        "profile-level-id=42c01f;packetization-mode=1;level-asymmetry-allowed=1");
    video.addSSRC(kVideoSsrc, kVideoCname, "lingmu-stream", "lingmu-video");
    // 库内部弱引用 Track，需要由业务对象保存它的生命周期。
    video_track_ = peer_->addTrack(video);
    auto rtp_config = std::make_shared<rtc::RtpPacketizationConfig>(
        kVideoSsrc, kVideoCname, kVideoPayloadType, rtc::H264RtpPacketizer::ClockRate);
    rtp_start_timestamp_ = rtp_config->startTimestamp;
    auto packetizer = std::make_shared<rtc::H264RtpPacketizer>(
        rtc::NalUnit::Separator::StartSequence, rtp_config);
    packetizer->addToChain(std::make_shared<rtc::RtcpSrReporter>(rtp_config));
    packetizer->addToChain(std::make_shared<rtc::RtcpNackResponder>());
    packetizer->addToChain(std::make_shared<rtc::PliHandler>([flag = keyframe_requested_]() {
        flag->store(true);
    }));
    video_track_->setMediaHandler(packetizer);
    video_track_->onOpen([flag = keyframe_requested_]() { flag->store(true); });

    time_sync_channel_ = std::make_unique<common::TimeSyncChannel>(*peer_);
    video_timing_channel_ = peer_->createDataChannel("video_timing");
    peer_->setLocalDescription(rtc::Description::Type::Offer);
    spdlog::info("Video PeerConnection created: H.264 sendonly, time_sync and video_timing; gathering ICE candidates");
}

void PeerConnection::apply_answer(const std::string& sdp) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!peer_ || !peer_->localDescription())
        throw std::logic_error("cannot apply video answer before creating an offer");
    if (peer_->remoteDescription())
        throw std::logic_error("video answer has already been applied");
    if (sdp.empty())
        throw std::invalid_argument("video answer SDP must not be empty");

    peer_->setRemoteDescription(rtc::Description(sdp, rtc::Description::Type::Answer));
    spdlog::info("Video answer applied; waiting for PeerConnection to connect");
}

void PeerConnection::set_offer_handler(
    std::function<void(const std::string& sdp)> handler) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (peer_)
        throw std::logic_error("video handlers must be registered before negotiation");
    offer_handler_ = std::move(handler);
}

bool PeerConnection::is_connected() const noexcept {
    return connected_.load();
}

bool PeerConnection::take_keyframe_request() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!time_sync_channel_ || !time_sync_channel_->is_complete())
        return false;

    if (!startup_keyframe_requested_) {
        startup_keyframe_requested_ = true;
        keyframe_requested_->store(true);
    }
    if (!keyframe_requested_->exchange(false))
        return false;

    waiting_for_keyframe_ = true;
    return true;
}

void PeerConnection::send_frame(const std::uint8_t* data, std::size_t size,
                                 std::int64_t timestamp_us) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!connected_.load() || !time_sync_channel_ || !time_sync_channel_->is_complete() ||
        !video_track_ || !video_track_->isOpen() || size == 0)
        return;

    const auto headers = inspect_frame(data, size);
    if (waiting_for_keyframe_ && !(headers.idr && headers.sps && headers.pps))
        return;
    if (last_timestamp_us_ && timestamp_us <= *last_timestamp_us_) {
        waiting_for_keyframe_ = true;
        keyframe_requested_->store(true);
        spdlog::warn("Dropping video frame with a non-increasing capture timestamp");
        return;
    }
    if (!timestamp_origin_us_)
        timestamp_origin_us_ = timestamp_us;

    if (!video_timing_sent_ && video_timing_channel_ && video_timing_channel_->isOpen()) {
        // 固定 24 字节大端：版本、类型、保留 u16、SSRC u32、采集原点 us u64、
        // RTP 随机起始值 u32、时钟频率 u32。可靠有序传输，同一连接只提交一次。
        rtc::binary anchor(24, std::byte{0});
        anchor[0] = std::byte{1};
        anchor[1] = std::byte{1};
        write_big_endian(anchor, 4, kVideoSsrc, 4);
        write_big_endian(anchor, 8, static_cast<std::uint64_t>(*timestamp_origin_us_), 8);
        write_big_endian(anchor, 16, rtp_start_timestamp_, 4);
        write_big_endian(anchor, 20, rtc::H264RtpPacketizer::ClockRate, 4);
        try {
            // send 返回 false 表示已进入发送队列，同样不能重复提交。
            video_timing_channel_->send(anchor);
            video_timing_sent_ = true;
        } catch (const std::exception& error) {
            spdlog::warn("Video timing anchor send failed; retrying on a later frame: {}",
                         error.what());
        }
    }

    const auto timestamp = std::chrono::duration<double>(
        static_cast<double>(timestamp_us - *timestamp_origin_us_) / 1000000.0);
    try {
        video_track_->sendFrame(reinterpret_cast<const std::byte*>(data), size,
                                timestamp);
    } catch (const std::exception& error) {
        waiting_for_keyframe_ = true;
        keyframe_requested_->store(true);
        spdlog::warn("Video frame send failed: {}", error.what());
        return;
    }

    ++frames_sent_;
    last_timestamp_us_ = timestamp_us;
    if (waiting_for_keyframe_) {
        waiting_for_keyframe_ = false;
        spdlog::info("Video streaming started/resumed with IDR, SPS and PPS: bytes={}", size);
    }
    if (frames_sent_ % 300 == 0)
        spdlog::info("Video frames submitted to RTP: {}", frames_sent_);
}

}  // namespace lingmu::video
