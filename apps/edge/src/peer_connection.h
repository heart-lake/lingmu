#pragma once
#include "detection_result.h"
#include "network_events.h"
#include "rtcp_reporter.h"
#include "RtpPacket.h"
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <rtc/peerconnection.hpp>

namespace lingmu {

// 单个连接承载视频 Track、手动控制、时间计算、性能监控和检测结果；所有方法由服务器线程调用。
class PeerConnection final {
public:
    PeerConnection(std::shared_ptr<NetworkEvents> events,
                   std::function<void(const std::string&, std::int64_t)> control);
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
    void consume_packet(const RtpPacket& packet, const RtpTimeline& timeline);
    void tick(const RtpTimeline& timeline);
    // 无序、零重传；尚未发送完的旧采样存在时跳过本次采样。
    void send_buffer_levels(const std::string& message);
    bool can_send_detection() const;
    void send_detection(const DetectionResult& detection);
private:
    bool prepare_timing(const RtpTimeline& timeline);
    bool transport_closed() const;
    bool send_media(const std::byte* data, std::size_t size);
    void receive_feedback(rtc::message_variant data);
    void receive_time_calculation(rtc::message_variant data, std::int64_t received_us);
    bool send_time_calculation(rtc::binary message);
    bool send_time_anchor(const RtpAnchor& anchor);
    std::shared_ptr<NetworkEvents> events_;
    std::function<void(const std::string&)> offer_handler_;
    std::function<void(const std::string&, std::int64_t)> control_handler_;
    std::shared_ptr<rtc::PeerConnection> peer_;
    std::shared_ptr<rtc::Track> video_track_;
    std::uint8_t playout_delay_id_ = 0;
    std::shared_ptr<rtc::DataChannel> manual_control_channel_;
    std::shared_ptr<rtc::DataChannel> performance_monitor_channel_;
    std::shared_ptr<rtc::DataChannel> time_calculation_channel_;
    std::shared_ptr<rtc::DataChannel> detection_channel_;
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
