#pragma once

#include "signaling_server.h"

#include <mutex>
#include <optional>
#include <string>

namespace lingmu::tracker {

class PeerConnection;

// tracker 的单次浏览器协商；网络线程保存输入，主线程调用 process() 推进。
class TrackerSignalingServer final : public common::SignalingServer {
public:
    // peer_connection 必须比服务端存活更久，并由调用 process() 的主线程管理。
    explicit TrackerSignalingServer(PeerConnection& peer_connection);
    ~TrackerSignalingServer() override;

    void process() override;

private:
    void handle_request() override;
    void handle_offer(const std::string& sdp) override;
    void handle_answer(const std::string& sdp) override;

    PeerConnection& peer_connection_;
    std::mutex mutex_;
    bool connection_requested_ = false;
    std::optional<std::string> pending_answer_;
    // 以下协商状态仅由主线程读写。
    bool negotiation_started_ = false;
    bool offer_sent_ = false;
};

}  // namespace lingmu::tracker
