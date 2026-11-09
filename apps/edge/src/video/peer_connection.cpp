#include "peer_connection.h"

#include <chrono>
#include <exception>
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

PeerConnection::~PeerConnection() {
    if (video_track_) {
        video_track_->resetCallbacks();
        video_track_->setMediaHandler(nullptr);
    }
    if (!peer_)
        return;
    // 先解除并等待 ICE 回调，确保回调不会访问已销毁的完成标志或日志。
    peer_->resetCallbacks();
    try {
        peer_->close();
    } catch (const std::exception& error) {
        spdlog::warn("Closing video PeerConnection failed: {}", error.what());
    }
}

void PeerConnection::apply_offer() {
    if (peer_) {
        spdlog::warn("Ignoring repeated preview request; video PeerConnection already exists");
        return;
    }

    rtc::Configuration config;
    // 当前为局域网直连，不配置外部 STUN/TURN；明确由本流程生成一次 offer。
    config.disableAutoNegotiation = true;
    peer_ = std::make_shared<rtc::PeerConnection>(config);
    peer_->onStateChange([this](rtc::PeerConnection::State state) {
        connected_.store(state == rtc::PeerConnection::State::Connected);
        std::ostringstream text;
        text << state;
        spdlog::info("Video PeerConnection state: {}", text.str());
    });

    rtc::Description::Video video("video", rtc::Description::Direction::SendOnly);
    video.addH264Codec(kVideoPayloadType,
        "profile-level-id=42c01f;packetization-mode=1;level-asymmetry-allowed=1");
    video.addSSRC(kVideoSsrc, kVideoCname, "lingmu-stream", "lingmu-video");
    // 库内部弱引用 Track，需要由业务对象保存它的生命周期。
    video_track_ = peer_->addTrack(video);
    auto rtp_config = std::make_shared<rtc::RtpPacketizationConfig>(
        kVideoSsrc, kVideoCname, kVideoPayloadType, rtc::H264RtpPacketizer::ClockRate);
    auto packetizer = std::make_shared<rtc::H264RtpPacketizer>(
        rtc::NalUnit::Separator::StartSequence, rtp_config);
    packetizer->addToChain(std::make_shared<rtc::RtcpSrReporter>(rtp_config));
    packetizer->addToChain(std::make_shared<rtc::RtcpNackResponder>());
    packetizer->addToChain(std::make_shared<rtc::PliHandler>([flag = keyframe_requested_]() {
        flag->store(true);
    }));
    video_track_->setMediaHandler(packetizer);
    video_track_->onOpen([flag = keyframe_requested_]() { flag->store(true); });

    peer_->onGatheringStateChange([this](rtc::PeerConnection::GatheringState state) {
        if (state == rtc::PeerConnection::GatheringState::Complete)
            gathering_complete_.store(true);
    });
    peer_->setLocalDescription(rtc::Description::Type::Offer);
    spdlog::info("Video PeerConnection created: H.264 sendonly; gathering ICE candidates");
}

std::optional<std::string> PeerConnection::take_offer() {
    if (!gathering_complete_.exchange(false))
        return std::nullopt;
    const auto description = peer_->localDescription();
    if (!description || description->type() != rtc::Description::Type::Offer)
        throw std::runtime_error("video ICE gathering completed without a local offer");
    return std::string(*description);
}

void PeerConnection::apply_answer(const std::string& sdp) {
    if (!peer_ || !peer_->localDescription())
        throw std::logic_error("cannot apply video answer before creating an offer");
    if (peer_->remoteDescription())
        throw std::logic_error("video answer has already been applied");
    if (sdp.empty())
        throw std::invalid_argument("video answer SDP must not be empty");

    peer_->setRemoteDescription(rtc::Description(sdp, rtc::Description::Type::Answer));
    spdlog::info("Video answer applied; waiting for PeerConnection to connect");
}

bool PeerConnection::is_connected() const noexcept {
    return connected_.load();
}

bool PeerConnection::take_keyframe_request() {
    if (!keyframe_requested_->exchange(false))
        return false;

    waiting_for_keyframe_ = true;
    return true;
}

void PeerConnection::send_frame(const std::uint8_t* data, std::size_t size,
                                    std::int64_t timestamp_us) {
    if (!video_track_ || !video_track_->isOpen() || size == 0)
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

    const auto timestamp = std::chrono::duration<double>(
        static_cast<double>(timestamp_us - *timestamp_origin_us_) / 1000000.0);
    try {
        video_track_->sendFrame(reinterpret_cast<const std::byte*>(data), size, timestamp);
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
