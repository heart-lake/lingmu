#pragma once

#include "video_signaling_protocol_parser.h"

#include <atomic>
#include <mutex>
#include <optional>
#include <rtc/websocket.hpp>
#include <string>

namespace lingmu {

// video 的信令客户端；连接成功后登记身份，登记完成后才允许发送信令。
// 网络回调只解析并保存消息，主线程取出后操作 PeerConnection。
class VideoSignalingClient {
public:
    VideoSignalingClient();
    ~VideoSignalingClient();
    VideoSignalingClient(const VideoSignalingClient&) = delete;
    VideoSignalingClient& operator=(const VideoSignalingClient&) = delete;

    // 异步连接；登记结果通过日志报告，is_registered() 表示当前是否可发送。
    void connect(const std::string& url);
    bool is_registered() const;
    // 主线程取走待处理输入；多次预览请求合并，answer 保留最近收到的一份。
    bool take_preview_request();
    std::optional<std::string> take_answer();
    // 发给 browser；未登记或连接已关闭时抛出异常，不等待重连后重发。
    void send_offer(const std::string& sdp);

private:
    void handle_message(const std::string& text);

    std::atomic_bool registered_{false};
    std::atomic_bool preview_requested_{false};
    std::mutex answer_mutex_;
    std::optional<std::string> pending_answer_;
    VideoSignalingProtocolParser protocol_parser_;
    rtc::WebSocket socket_;
};

}  // namespace lingmu
