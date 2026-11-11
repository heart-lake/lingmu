#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <nlohmann/json_fwd.hpp>
#include <string>

namespace rtc {

class WebSocket;
class WebSocketServer;

}  // namespace rtc

namespace lingmu::common {

// 通用信令服务端：管理浏览器直连的 WebSocket，并按 payload 类型分发事件。
class SignalingServer {
public:
    virtual ~SignalingServer();
    SignalingServer(const SignalingServer&) = delete;
    SignalingServer& operator=(const SignalingServer&) = delete;

    // 开始监听浏览器连接；port 为 0 时由系统分配临时端口。
    void listen(const std::string& bind_address, std::uint16_t port);
    std::uint16_t port() const;
    bool has_browser() const;
    // 由业务主线程定期调用，处理网络线程暂存的输入并推进协商；失败抛出异常。
    virtual void process() = 0;

protected:
    SignalingServer();

    // 通过当前浏览器 WebSocket 直接发送 offer payload。
    void send_offer(const std::string& sdp);
    // 以下三个事件可能在 WebSocket 网络线程中回调，实现须完成线程安全交接。
    virtual void handle_request() = 0;
    virtual void handle_offer(const std::string& sdp) = 0;
    virtual void handle_answer(const std::string& sdp) = 0;
    // 派生类须在析构体开始时调用，等待回调结束后才能销毁事件处理所用成员。
    void shutdown() noexcept;

private:
    void handle_message(const std::string& text);
    void drop_browser(std::uint64_t connection_id);

    std::unique_ptr<rtc::WebSocketServer> ws_server_;
    mutable std::mutex mutex_;
    std::shared_ptr<rtc::WebSocket> socket_;
    std::uint64_t browser_connection_id_ = 0;
    std::uint64_t next_connection_id_ = 0;
    bool shutting_down_ = false;
};

}  // namespace lingmu::common
