#pragma once
#include "peer_connection.h"
#include <list>
#include <rtc/websocket.hpp>
#include <rtc/websocketserver.hpp>

namespace lingmu {

// 每个网页独立维护信令、RTC 状态和回调队列，共享同一条编码视频流。
class ConnectionSignalingServer final {
public:
    ConnectionSignalingServer(const std::string& bind_address, std::uint16_t port, RtpTimeline& timeline);
    ~ConnectionSignalingServer();
    void dispatch();
    std::uint8_t playout_delay_id() const;
    void send(const RtpPacket& packet);

private:
    struct Viewer {
        Viewer(std::shared_ptr<rtc::WebSocket> connection, RtpTimeline& timeline);
        ~Viewer();
        void receive(rtc::message_variant data);
        std::shared_ptr<rtc::WebSocket> socket;
        std::shared_ptr<NetworkEvents> events = std::make_shared<NetworkEvents>();
        PeerConnection peer;
    };

    std::shared_ptr<NetworkEvents> events_ = std::make_shared<NetworkEvents>();
    RtpTimeline& timeline_;
    std::list<Viewer> viewers_;
    rtc::WebSocketServer server_;
};

}  // namespace lingmu
