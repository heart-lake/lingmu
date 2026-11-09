#pragma once

#include "signaling_client.h"

#include <mutex>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>

namespace lingmu::video {

class PeerConnection;

// video 的单次浏览器协商；网络线程校验并暂存消息，主线程通过 process() 推进。
class VideoSignalingClient final : public common::SignalingClient {
public:
    // peer_connection 必须比客户端存活更久，并由调用 process() 的主线程管理。
    explicit VideoSignalingClient(PeerConnection& peer_connection);
    ~VideoSignalingClient() override;

    void process() override;

private:
    void handle_payload(const std::string& src, const nlohmann::json& payload) override;
    void send_offer(const std::string& sdp);

    PeerConnection& peer_connection_;
    std::mutex mutex_;
    bool connection_requested_ = false;
    std::optional<std::string> pending_answer_;
    // 以下协商状态仅由主线程读写。
    bool negotiation_started_ = false;
    bool offer_sent_ = false;
};

}  // namespace lingmu::video
