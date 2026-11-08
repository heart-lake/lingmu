#pragma once

#include <atomic>
#include <functional>
#include <nlohmann/json.hpp>
#include <rtc/websocket.hpp>
#include <string>

namespace lingmu {

// video 的信令客户端；连接成功后登记身份，登记完成后才允许发送信令。
// 由主流程持有；信令回调在库线程执行，应短时返回，不在回调中销毁客户端。
class VideoSignalingClient {
public:
    using SignalHandler = std::function<void(const nlohmann::json& payload)>;

    explicit VideoSignalingClient(SignalHandler on_signal);
    ~VideoSignalingClient();
    VideoSignalingClient(const VideoSignalingClient&) = delete;
    VideoSignalingClient& operator=(const VideoSignalingClient&) = delete;

    // 异步连接；登记结果通过日志报告，is_registered() 表示当前是否可发送。
    void connect(const std::string& url);
    bool is_registered() const;
    // 发给 browser；未登记或连接已关闭时抛出异常，不等待重连后重发。
    void send_signal(const nlohmann::json& payload);

private:
    void handle_message(const nlohmann::json& message);

    std::atomic_bool registered_{false};
    SignalHandler on_signal_;
    rtc::WebSocket socket_;
};

}  // namespace lingmu
