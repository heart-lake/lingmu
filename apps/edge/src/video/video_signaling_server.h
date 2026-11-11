#pragma once

#include "signaling_server.h"

#include <mutex>
#include <optional>
#include <string>

namespace lingmu::video {

class PeerConnection;

class SignalingServer final : public common::SignalingServer {
public:
    explicit SignalingServer(PeerConnection& peer_connection);
    ~SignalingServer() override;

    void process() override;

private:
    void handle_request() override;
    void handle_offer(const std::string& sdp) override;
    void handle_answer(const std::string& sdp) override;

    PeerConnection& external_peer_connection_;
    std::mutex mutex_;
    bool connection_requested_ = false;
    std::optional<std::string> pending_answer_;

    bool negotiation_started_ = false;
    bool offer_sent_ = false;
};

}  // namespace lingmu::video
