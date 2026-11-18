#pragma once
#include "network_events.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <rtc/websocket.hpp>
#include <rtc/websocketserver.hpp>

namespace lingmu {

// WebSocket 回调投递到服务器事件队列，无额外业务线程。
class ConnectionSignalingServer final {
public:
    ConnectionSignalingServer(std::shared_ptr<NetworkEvents> events,
                              std::function<void()> request,
                              std::function<void(const std::string&)> answer,
                              std::function<void()> closed);
    ~ConnectionSignalingServer();
    ConnectionSignalingServer(const ConnectionSignalingServer&) = delete;
    ConnectionSignalingServer& operator=(const ConnectionSignalingServer&) = delete;
    void listen(const std::string& bind_address, std::uint16_t port);
    std::uint16_t port() const;
    void send_offer(const std::string& sdp);
private:
    void accept(std::shared_ptr<rtc::WebSocket> socket);
    void receive(rtc::message_variant data);
    void finish();
    bool socket_closed() const;
    std::shared_ptr<NetworkEvents> events_;
    std::function<void()> request_;
    std::function<void(const std::string&)> answer_;
    std::function<void()> closed_handler_;
    bool closed_ = false;
    std::unique_ptr<rtc::WebSocketServer> server_;
    std::shared_ptr<rtc::WebSocket> socket_;
};

}  // namespace lingmu
