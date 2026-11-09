#pragma once

#include "signaling_client.h"

#include <mutex>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>

namespace lingmu::tracker {

class PeerConnection;

// tracker 的单次浏览器协商；网络线程保存输入，主线程调用 process() 推进。
class TrackerSignalingClient final : public common::SignalingClient {
public:
    // peer_connection 必须比客户端存活更久，并由调用 process() 的主线程管理。
    explicit TrackerSignalingClient(PeerConnection& peer_connection);
    ~TrackerSignalingClient() override;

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

}  // namespace lingmu::tracker
