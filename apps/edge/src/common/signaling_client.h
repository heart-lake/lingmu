#pragma once

#include <atomic>
#include <nlohmann/json_fwd.hpp>
#include <rtc/websocket.hpp>
#include <string>

namespace lingmu::common {

// 通用信令客户端：管理 WebSocket、身份登记和消息信封，payload 交给业务实现。
class SignalingClient {
public:
    virtual ~SignalingClient();
    SignalingClient(const SignalingClient&) = delete;
    SignalingClient& operator=(const SignalingClient&) = delete;

    // 异步连接；登记完成后才允许交换业务信令。
    void connect(const std::string& url);
    bool is_registered() const;
    // 由业务主线程定期调用，处理网络线程暂存的输入并推进协商；失败抛出异常。
    virtual void process() = 0;

protected:
    explicit SignalingClient(std::string role);

    // 封装 src/dest 后发送，payload 的格式由业务实现决定；未登记时抛出异常。
    void send_signal(const std::string& dest, const nlohmann::json& payload);
    // 由网络线程调用，业务实现负责校验来源和 payload，并安全交接给主线程。
    virtual void handle_payload(const std::string& src, const nlohmann::json& payload) = 0;
    // 派生类须在析构体开始时调用，等待回调结束后才能销毁 payload 处理所用的成员。
    void disconnect() noexcept;

private:
    void handle_message(const std::string& text);

    std::string role_;
    std::atomic_bool registered_{false};
    rtc::WebSocket socket_;
};

}  // namespace lingmu::common
