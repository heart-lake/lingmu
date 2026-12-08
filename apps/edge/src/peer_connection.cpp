#include "peer_connection.h"
#include <arpa/inet.h>
#include <chrono>
#include <spdlog/spdlog.h>
#include <utility>
#include <variant>

namespace lingmu {
namespace {
constexpr std::uint8_t kPlayoutDelayId = 5;
constexpr char kPlayoutDelayUri[] = "http://www.webrtc.org/experiments/rtp-hdrext/playout-delay";

bool allows_receive(rtc::Description::Direction direction) {
    using Direction = rtc::Description::Direction;
    return direction != Direction::Inactive && direction != Direction::SendOnly;
}

std::uint8_t negotiated_playout_delay(const rtc::Description& answer, const std::string& video_mid) {
    for (int i = 0; i < answer.mediaCount(); ++i) {
        const auto entry = answer.media(i);
        const auto media = std::get_if<const rtc::Description::Media*>(&entry);
        if (!media || (*media)->mid() != video_mid || (*media)->type() != "video" || (*media)->isRemoved())
            continue;

        // 媒体级属性优先，未单列在视频段的 extmap 和方向可以由会话继承。
        auto video = **media;
        const bool inherits_extensions = video.extIds().empty();
        for (const auto& attribute : answer.attributes()) {
            const bool inherits_direction = video.direction() == rtc::Description::Direction::Unknown &&
                (attribute == "sendonly" || attribute == "recvonly" ||
                 attribute == "sendrecv" || attribute == "inactive");
            if (inherits_direction || (inherits_extensions && attribute.rfind("extmap:", 0) == 0))
                video.parseSdpLine("a=" + attribute);
        }
        if (!allows_receive(video.direction()))
            return 0;
        for (const int id : video.extIds()) {
            const auto* extension = video.extMap(id);
            if (id == kPlayoutDelayId && extension->uri == kPlayoutDelayUri &&
                allows_receive(extension->direction))
                return kPlayoutDelayId;
        }
    }
    return 0;
}
}  // namespace

PeerConnection::PeerConnection(std::shared_ptr<NetworkEvents> events, RtpTimeline& timeline)
    : events_(std::move(events)), timeline_(timeline) {}

PeerConnection::~PeerConnection() {
    events_->close();
    if (peer_)
        peer_->resetCallbacks();
    if (video_track_)
        video_track_->resetCallbacks();
    if (time_calculation_channel_)
        time_calculation_channel_->resetCallbacks();
    if (video_track_)
        video_track_->close();
    if (time_calculation_channel_)
        time_calculation_channel_->close();
    if (peer_)
        peer_->close();
}

void PeerConnection::set_offer_handler(std::function<void(const std::string&)> handler) {
    offer_handler_ = std::move(handler);
}

void PeerConnection::start_offer() {
    if (peer_)
        return;
    rtc::Configuration configuration;
    configuration.disableAutoNegotiation = true;
    peer_ = std::make_shared<rtc::PeerConnection>(configuration);
    peer_->onStateChange([this, events = events_](rtc::PeerConnection::State state) {
        events->post([this, state] {
            if (state == rtc::PeerConnection::State::Disconnected ||
                state == rtc::PeerConnection::State::Closed)
                end_session();
            else if (!session_ended_)
                connected_ = state == rtc::PeerConnection::State::Connected;
        });
    });
    peer_->onGatheringStateChange([this, events = events_](rtc::PeerConnection::GatheringState state) {
        if (state != rtc::PeerConnection::GatheringState::Complete)
            return;
        events->post([this] {
            if (session_ended_)
                return;
            if (const auto description = peer_->localDescription())
                offer_handler_(std::string(*description));
        });
    });

    rtc::Description::Video video("video", rtc::Description::Direction::SendOnly);
    video.addH264Codec(kVideoPayloadType,
        "profile-level-id=42c01f;packetization-mode=1;level-asymmetry-allowed=1");
    video.addExtMap({kPlayoutDelayId, kPlayoutDelayUri});
    video.addSSRC(kVideoSsrc, kVideoCname, "lingmu-stream", "lingmu-video");
    video_track_ = peer_->addTrack(video);
    // 不设置 RTP packetizer；Track 直接发送编码线程已封装的 RTP/服务器生成的 RTCP。
    video_track_->onMessage([this, events = events_](rtc::message_variant data) {
        events->post([this, data = std::move(data)]() mutable { receive_feedback(std::move(data)); });
    });
    video_track_->onClosed([this, events = events_] { events->post([this] { end_session(); }); });

    time_calculation_channel_ = peer_->createDataChannel("time_sync");
    time_calculation_channel_->onMessage([this, events = events_](rtc::message_variant data) {
        const auto received_us = network_monotonic_us();
        events->post([this, data = std::move(data), received_us]() mutable {
            receive_time_calculation(std::move(data), received_us);
        });
    });
    peer_->setLocalDescription(rtc::Description::Type::Offer);
    spdlog::info("Browser requested live preview");
}

void PeerConnection::apply_answer(const std::string& sdp) {
    if (peer_ && !session_ended_ && peer_->localDescription() && !peer_->remoteDescription()) {
        rtc::Description answer(sdp, rtc::Description::Type::Answer);
        playout_delay_id_ = negotiated_playout_delay(answer, video_track_->mid());
        peer_->setRemoteDescription(std::move(answer));
    }
}

void PeerConnection::end_session() noexcept {
    session_ended_ = true;
    connected_ = false;
    playout_delay_id_ = 0;
}

bool PeerConnection::transport_closed() const {
    if (session_ended_)
        return true;
    if (peer_ && (peer_->state() == rtc::PeerConnection::State::Closed ||
                  peer_->state() == rtc::PeerConnection::State::Disconnected))
        return true;
    return video_track_ && video_track_->isClosed();
}

bool PeerConnection::send_media(const std::byte* data, std::size_t size) {
    if (transport_closed()) {
        end_session();
        return false;
    }
    return video_track_->send(data, size);
}

bool PeerConnection::send_time_calculation(rtc::binary message) {
    if (transport_closed()) {
        end_session();
        return false;
    }
    time_calculation_channel_->send(std::move(message));
    return true;
}

// time_sync 可靠有序，所有整数大端。v1/type1 请求 8 字节，type2 响应 24 字节
// （头部、t2_us:u64、t3_us:u64），type3/type4 为 8 字节完成握手。
void PeerConnection::receive_time_calculation(rtc::message_variant data, std::int64_t received_us) {
    if (transport_closed()) {
        end_session();
        return;
    }
    const auto* request = std::get_if<rtc::binary>(&data);
    if (!request || request->size() != 8 || (*request)[0] != std::byte{1} ||
        (*request)[2] != std::byte{0} || (*request)[3] != std::byte{0})
        return;
    if (!time_calculation_channel_->isOpen())
        return;

    const auto type = std::to_integer<unsigned>((*request)[1]);
    if (type == 3) {
        const auto id = static_cast<std::uint32_t>(read_network_integer(*request, 4, 4));
        if (!time_probe_answered_ || (time_completion_id_ && *time_completion_id_ != id))
            return;
        auto response = *request;
        response[1] = std::byte{4};
        if (send_time_calculation(std::move(response)))
            time_completion_id_ = id;
        return;
    }
    if (type != 1 || time_completion_id_)
        return;

    rtc::binary response(24, std::byte{0});
    std::copy(request->begin(), request->end(), response.begin());
    response[1] = std::byte{2};
    write_network_integer(response, 8, static_cast<std::uint64_t>(received_us), 8);
    write_network_integer(response, 16, static_cast<std::uint64_t>(network_monotonic_us()), 8);
    if (send_time_calculation(std::move(response)))
        time_probe_answered_ = true;
}

// type5 为 24 字节：头部 4 字节、SSRC:u32、采集原点 us:u64、RTP 原点:u32、频率:u32。
bool PeerConnection::send_time_anchor(const RtpAnchor& anchor) {
    if (!time_completion_id_ || !time_calculation_channel_->isOpen())
        return false;
    if (time_anchor_sent_)
        return true;
    rtc::binary message(24, std::byte{0});
    message[0] = std::byte{1};
    message[1] = std::byte{5};
    write_network_integer(message, 4, anchor.ssrc, 4);
    write_network_integer(message, 8, static_cast<std::uint64_t>(anchor.capture_timestamp_us), 8);
    write_network_integer(message, 16, anchor.rtp_timestamp, 4);
    write_network_integer(message, 20, anchor.clock_rate, 4);
    if (!send_time_calculation(std::move(message)))
        return false;
    time_anchor_sent_ = true;
    return true;
}

bool PeerConnection::prepare_timing() {
    if (transport_closed()) {
        end_session();
        return false;
    }
    if (!connected_ || !video_track_ || !video_track_->isOpen())
        return false;
    if (reports_)
        return true;
    const auto anchor = timeline_.anchor();
    if (!anchor)
        return false;
    reports_.emplace(*anchor);
    timeline_.request_keyframe();
    return true;
}

void PeerConnection::consume_packet(const RtpPacket& packet) {
    if (!prepare_timing()) {
        expected_sequence_.reset();
        waiting_keyframe_ = true;
        return;
    }
    const auto sequence = ntohs(packet.sn);
    if (expected_sequence_ && sequence != *expected_sequence_)
        waiting_keyframe_ = true;
    expected_sequence_ = static_cast<std::uint16_t>(sequence + 1);

    // 池在帧尾发布整帧；首个可解码帧从它的第一个包开始发送。
    if (waiting_keyframe_) {
        if (!packet.frame_start || !packet.keyframe)
            return;
        waiting_keyframe_ = false;
    }
    if (packet.frame_start && time_completion_id_ && !time_anchor_sent_)
        send_time_anchor({kVideoSsrc, packet.capture_timestamp_us, ntohl(packet.timestamp), kVideoClockRate});
    if (!send_media(packet.data, packet.size)) {
        waiting_keyframe_ = true;
        return;
    }
    reports_->record_sent(packet.data, packet.size);
    if (packet.m)
        sent_video_ = true;
}

void PeerConnection::receive_feedback(rtc::message_variant data) {
    if (session_ended_)
        return;
    const auto* feedback = std::get_if<rtc::binary>(&data);
    if (!feedback || !reports_)
        return;
    bool refresh = false;
    const auto retransmissions = reports_->retransmissions(*feedback, refresh);
    if (refresh)
        timeline_.request_keyframe();
    for (const auto* packet : retransmissions) {
        if (!send_media(packet->data(), packet->size()))
            return;
        reports_->record_sent(packet->data(), packet->size(), false);
    }
}

void PeerConnection::tick() {
    if (!prepare_timing() || !sent_video_)
        return;
    const auto now_us = network_monotonic_us();
    if (last_report_us_ != 0 && now_us - last_report_us_ < 1000000)
        return;
    const auto unix_us = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto report = reports_->report(now_us, unix_us);
    if (send_media(report.data(), report.size()))
        last_report_us_ = now_us;
}

}  // namespace lingmu
