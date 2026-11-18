#include "peer_connection.h"
#include <algorithm>
#include <chrono>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <utility>
#include <variant>

namespace lingmu {

PeerConnection::PeerConnection(std::shared_ptr<NetworkEvents> events,
    std::function<void(const std::string&, std::int64_t)> control)
    : events_(std::move(events)), control_handler_(std::move(control)) {}

PeerConnection::~PeerConnection() {
    events_->close();
    if (peer_)
        peer_->resetCallbacks();
    if (video_track_)
        video_track_->resetCallbacks();
    if (manual_control_channel_)
        manual_control_channel_->resetCallbacks();
    if (performance_monitor_channel_)
        performance_monitor_channel_->resetCallbacks();
    if (time_calculation_channel_)
        time_calculation_channel_->resetCallbacks();
    try {
        if (video_track_)
            video_track_->close();
        if (manual_control_channel_)
            manual_control_channel_->close();
        if (performance_monitor_channel_)
            performance_monitor_channel_->close();
        if (time_calculation_channel_)
            time_calculation_channel_->close();
        if (peer_)
            peer_->close();
    } catch (...) {
        // 关闭事件不生成新的运行错误。
    }
}

void PeerConnection::set_offer_handler(std::function<void(const std::string&)> handler) {
    if (peer_)
        throw std::logic_error("set offer handler before negotiation");
    offer_handler_ = std::move(handler);
}

void PeerConnection::start_offer() {
    if (peer_ || !offer_handler_)
        throw std::logic_error("only one PeerConnection negotiation is supported");
    rtc::Configuration configuration;
    configuration.disableAutoNegotiation = true;
    peer_ = std::make_shared<rtc::PeerConnection>(configuration);
    peer_->onStateChange([this, events = events_](rtc::PeerConnection::State state) {
        events->post([this, state] {
            if (state == rtc::PeerConnection::State::Failed)
                throw std::runtime_error("PeerConnection failed");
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
            const auto description = peer_->localDescription();
            if (!description || description->type() != rtc::Description::Type::Offer)
                throw std::runtime_error("ICE gathering completed without an offer");
            offer_handler_(std::string(*description));
        });
    });
    peer_->onDataChannel([events = events_](std::shared_ptr<rtc::DataChannel>) {
        events->fail("unexpected remote DataChannel");
    });

    rtc::Description::Video video("video", rtc::Description::Direction::SendOnly);
    video.addH264Codec(kVideoPayloadType,
        "profile-level-id=42c01f;packetization-mode=1;level-asymmetry-allowed=1");
    video.addSSRC(kVideoSsrc, kVideoCname, "lingmu-stream", "lingmu-video");
    video_track_ = peer_->addTrack(video);
    // 不设置 RTP packetizer；Track 直接发送编码线程已封装的 RTP/服务器生成的 RTCP。
    video_track_->onMessage([this, events = events_](rtc::message_variant data) {
        events->post([this, data = std::move(data)]() mutable { receive_feedback(std::move(data)); });
    });
    video_track_->onError([events = events_](std::string error) {
        events->fail("video track error: " + error);
    });
    video_track_->onClosed([this, events = events_] { events->post([this] { end_session(); }); });

    manual_control_channel_ = peer_->createDataChannel("control");
    manual_control_channel_->onMessage([this, events = events_](rtc::message_variant data) {
        try {
            const auto received_us = network_monotonic_us();
            events->post([this, data = std::move(data), received_us] {
                if (session_ended_)
                    return;
                const auto* text = std::get_if<std::string>(&data);
                if (!text)
                    throw std::invalid_argument("control requires JSON text");
                control_handler_(*text, received_us);
            });
        } catch (...) {
            events->fail(std::current_exception());
        }
    });
    manual_control_channel_->onError([events = events_](std::string error) {
        events->fail("control channel error: " + error);
    });
    manual_control_channel_->onClosed([this, events = events_] { events->post([this] { end_session(); }); });

    time_calculation_channel_ = peer_->createDataChannel("time_sync");
    time_calculation_channel_->onMessage([this, events = events_](rtc::message_variant data) {
        try {
            const auto received_us = network_monotonic_us();
            events->post([this, data = std::move(data), received_us]() mutable {
                receive_time_calculation(std::move(data), received_us);
            });
        } catch (...) {
            events->fail(std::current_exception());
        }
    });
    time_calculation_channel_->onError([events = events_](std::string error) {
        events->fail("time_sync channel error: " + error);
    });
    time_calculation_channel_->onClosed([this, events = events_] {
        events->post([this] { end_session(); });
    });

    rtc::DataChannelInit performance_options;
    performance_options.reliability.unordered = true;
    performance_options.reliability.maxRetransmits = 0;
    performance_monitor_channel_ = peer_->createDataChannel("性能监控", performance_options);
    performance_monitor_channel_->onMessage([events = events_](rtc::message_variant) {
        events->fail("performance channel only supports server-to-browser messages");
    });
    performance_monitor_channel_->onError([events = events_](std::string error) {
        events->fail("performance channel error: " + error);
    });
    performance_monitor_channel_->onClosed([this, events = events_] { events->post([this] { end_session(); }); });
    peer_->setLocalDescription(rtc::Description::Type::Offer);
    spdlog::info("PeerConnection created: control, H.264 video, time_sync and 性能监控");
}

void PeerConnection::apply_answer(const std::string& sdp) {
    if (!peer_ || !peer_->localDescription() || peer_->remoteDescription() || sdp.empty())
        throw std::logic_error("unexpected signaling answer");
    peer_->setRemoteDescription(rtc::Description(sdp, rtc::Description::Type::Answer));
}

void PeerConnection::end_session() noexcept {
    session_ended_ = true;
    connected_ = false;
}

bool PeerConnection::transport_closed() const {
    if (session_ended_)
        return true;
    if (peer_ && (peer_->state() == rtc::PeerConnection::State::Closed ||
                  peer_->state() == rtc::PeerConnection::State::Disconnected))
        return true;
    return (video_track_ && video_track_->isClosed()) ||
        (manual_control_channel_ && manual_control_channel_->isClosed()) ||
        (time_calculation_channel_ && time_calculation_channel_->isClosed()) ||
        (performance_monitor_channel_ && performance_monitor_channel_->isClosed());
}

bool PeerConnection::send_media(const rtc::binary& packet) {
    if (transport_closed()) {
        end_session();
        return false;
    }
    try {
        video_track_->send(packet);
        return true;
    } catch (...) {
        // 关闭可能发生在检查之后；仅实际关闭的传输可结束会话，其余发送故障继续抛出。
        if (!transport_closed())
            throw;
        end_session();
        return false;
    }
}

bool PeerConnection::send_time_calculation(rtc::binary message) {
    if (transport_closed()) {
        end_session();
        return false;
    }
    try {
        time_calculation_channel_->send(std::move(message));
        return true;
    } catch (...) {
        if (!transport_closed())
            throw;
        end_session();
        return false;
    }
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
        throw std::invalid_argument("invalid time_sync request");
    if (!time_calculation_channel_->isOpen()) {
        if (transport_closed()) {
            end_session();
            return;
        }
        throw std::runtime_error("time_sync request arrived before the channel opened");
    }

    const auto type = std::to_integer<unsigned>((*request)[1]);
    if (type == 3) {
        const auto id = static_cast<std::uint32_t>(read_network_integer(*request, 4, 4));
        if (!time_probe_answered_ || (time_completion_id_ && *time_completion_id_ != id))
            throw std::invalid_argument("invalid time_sync completion");
        auto response = *request;
        response[1] = std::byte{4};
        if (send_time_calculation(std::move(response)))
            time_completion_id_ = id;
        return;
    }
    if (type != 1 || time_completion_id_)
        throw std::invalid_argument("unexpected time_sync request type");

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
    if (anchor.capture_timestamp_us < 0 || anchor.clock_rate == 0)
        throw std::invalid_argument("invalid RTP time anchor");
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

bool PeerConnection::prepare_timing(const RtpTimeline& timeline) {
    if (transport_closed()) {
        end_session();
        return false;
    }
    if (!connected_ || !video_track_ || !video_track_->isOpen() || !time_completion_id_)
        return false;
    const auto anchor = timeline.anchor();
    if (!anchor)
        return false;
    if (!reports_)
        reports_.emplace(*anchor);
    return true;
}

void PeerConnection::consume_packet(RtpPacket packet, const RtpTimeline& timeline) {
    if (!prepare_timing(timeline)) {
        frame_.clear();
        frame_bytes_ = 0;
        expected_sequence_.reset();
        waiting_keyframe_ = true;
        return;
    }
    const auto sequence = rtp_sequence(packet.data);
    if (expected_sequence_ && sequence != *expected_sequence_) {
        frame_.clear();
        frame_bytes_ = 0;
        waiting_keyframe_ = true;
    }
    expected_sequence_ = static_cast<std::uint16_t>(sequence + 1);
    if (packet.frame_start) {
        if (!frame_.empty())
            waiting_keyframe_ = true;
        frame_.clear();
        frame_bytes_ = 0;
    } else if (frame_.empty()) {
        waiting_keyframe_ = true;
        return;
    }
    if (!frame_.empty() && (packet.frame_id != frame_.front().frame_id ||
        packet.keyframe != frame_.front().keyframe ||
        read_network_integer(packet.data, 4, 4) != read_network_integer(frame_.front().data, 4, 4)))
        throw std::invalid_argument("inconsistent RTP frame metadata");
    frame_bytes_ += packet.data.size();
    if (frame_bytes_ > 16 * 1024 * 1024)
        throw std::runtime_error("encoded RTP frame exceeds 16 MiB");
    const bool complete = packet.frame_end;
    frame_.push_back(std::move(packet));
    if (!complete)
        return;
    if (!waiting_keyframe_ || frame_.front().keyframe) {
        if (!sent_video_) {
            // 晚连接也以首个可解码帧为浏览器锚点，避免跨越 RTP 半周期产生歧义。
            auto anchor = *timeline.anchor();
            anchor.capture_timestamp_us = frame_.front().capture_timestamp_us;
            anchor.rtp_timestamp = static_cast<std::uint32_t>(
                read_network_integer(frame_.front().data, 4, 4));
            if (!send_time_anchor(anchor))
                return;
        }
        for (const auto& part : frame_) {
            if (!send_media(part.data))
                return;
            reports_->record_sent(part.data);
        }
        waiting_keyframe_ = false;
        sent_video_ = true;
    }
    frame_.clear();
    frame_bytes_ = 0;
}

void PeerConnection::receive_feedback(rtc::message_variant data) {
    if (session_ended_)
        return;
    const auto* feedback = std::get_if<rtc::binary>(&data);
    if (!feedback)
        throw std::invalid_argument("RTCP feedback must be binary");
    if (!reports_) {
        RtcpReporter(RtpAnchor{}).retransmissions(*feedback);
        return;
    }
    for (const auto& packet : reports_->retransmissions(*feedback)) {
        if (!send_media(packet))
            return;
        reports_->record_sent(packet, false);
    }
}

void PeerConnection::send_buffer_levels(const std::string& message) {
    if (!connected_ || session_ended_ || !performance_monitor_channel_)
        return;
    if (transport_closed()) {
        end_session();
        return;
    }
    if (!performance_monitor_channel_->isOpen() || performance_monitor_channel_->bufferedAmount() != 0)
        return;
    try {
        performance_monitor_channel_->send(message);
    } catch (...) {
        if (!transport_closed())
            throw;
        end_session();
    }
}

void PeerConnection::tick(const RtpTimeline& timeline) {
    if (!prepare_timing(timeline) || !sent_video_)
        return;
    const auto now_us = network_monotonic_us();
    if (last_report_us_ != 0 && now_us - last_report_us_ < 1000000)
        return;
    const auto unix_us = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    if (send_media(reports_->report(now_us, unix_us)))
        last_report_us_ = now_us;
}

}  // namespace lingmu
