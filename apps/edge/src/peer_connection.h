#pragma once
#include "network_events.h"
#include "rtcp_reporter.h"
#include "RtpPacket.h"
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <rtc/peerconnection.hpp>

namespace lingmu {

// 每个浏览器独立协商视频和可选的时间同步；服务器线程串行发送。
class PeerConnection final {
public:
    PeerConnection(std::shared_ptr<NetworkEvents> events, RtpTimeline& timeline);
    ~PeerConnection();
    PeerConnection(const PeerConnection&) = delete;
    PeerConnection& operator=(const PeerConnection&) = delete;
    void set_offer_handler(std::function<void(const std::string&)> handler);
    void start_offer();
    void apply_answer(const std::string& sdp);
    bool is_connected() const noexcept { return connected_; }
    std::uint8_t playout_delay_id() const noexcept { return playout_delay_id_; }
    void end_session() noexcept;
    bool session_ended() const noexcept { return session_ended_; }
    void consume_packet(const RtpPacket& packet);
    void tick();
private:
    bool prepare_timing();
    bool transport_closed() const;
    bool send_media(const std::byte* data, std::size_t size);
    void receive_feedback(rtc::message_variant data);
    void receive_time_calculation(rtc::message_variant data, std::int64_t received_us);
    bool send_time_calculation(rtc::binary message);
    bool send_time_anchor(const RtpAnchor& anchor);
    std::shared_ptr<NetworkEvents> events_;
    std::function<void(const std::string&)> offer_handler_;
    RtpTimeline& timeline_;
    std::shared_ptr<rtc::PeerConnection> peer_;
    std::shared_ptr<rtc::Track> video_track_;
    std::uint8_t playout_delay_id_ = 0;
    std::shared_ptr<rtc::DataChannel> time_calculation_channel_;
    bool time_probe_answered_ = false;
    std::optional<std::uint32_t> time_completion_id_;
    bool time_anchor_sent_ = false;
    std::optional<RtcpReporter> reports_;
    std::optional<std::uint16_t> expected_sequence_;
    bool connected_ = false;
    bool session_ended_ = false;
    bool waiting_keyframe_ = true;
    bool sent_video_ = false;
    std::int64_t last_report_us_ = 0;
};

}  // namespace lingmu
