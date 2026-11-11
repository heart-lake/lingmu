#include "video_signaling_server.h"

#include "peer_connection.h"

#include <spdlog/spdlog.h>
#include <stdexcept>
#include <utility>

namespace lingmu::video {

SignalingServer::SignalingServer(PeerConnection& peer_connection)
    : external_peer_connection_(peer_connection) {}

SignalingServer::~SignalingServer() {
    shutdown();
}

void SignalingServer::process() {
    bool connection_requested = false;
    std::optional<std::string> answer;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        connection_requested = std::exchange(connection_requested_, false);
        answer = std::move(pending_answer_);
        pending_answer_.reset();
    }

    if (!negotiation_started_ && connection_requested) {
        negotiation_started_ = true;
        external_peer_connection_.apply_offer();
    }

    if (!offer_sent_) {
        if (const auto offer = external_peer_connection_.take_offer()) {
            send_offer(*offer);
            offer_sent_ = true;
            spdlog::info("Video offer sent to browser with complete ICE candidates");
        }
    }

    if (answer)
        external_peer_connection_.apply_answer(*answer);
}

void SignalingServer::handle_request() {
    std::lock_guard<std::mutex> lock(mutex_);
    connection_requested_ = true;
}

void SignalingServer::handle_offer(const std::string&) {
    throw std::invalid_argument("video signaling server expects browser answer");
}

void SignalingServer::handle_answer(const std::string& sdp) {
    std::lock_guard<std::mutex> lock(mutex_);
    pending_answer_ = sdp;
}

}  // namespace lingmu::video
