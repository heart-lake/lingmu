#include "tracker_signaling_client.h"

#include "peer_connection.h"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <utility>

namespace lingmu::tracker {
namespace {

using Json = nlohmann::json;

std::string read_string(const Json& document, const char* name) {
    const auto field = document.find(name);
    if (field == document.end() || !field->is_string())
        throw std::invalid_argument(std::string(name) + ": must be a string");
    return field->get<std::string>();
}

}  // namespace

TrackerSignalingClient::TrackerSignalingClient(PeerConnection& peer_connection)
    : SignalingClient("tracker"), peer_connection_(peer_connection) {}

TrackerSignalingClient::~TrackerSignalingClient() {
    disconnect();
}

void TrackerSignalingClient::process() {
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
        peer_connection_.apply_offer();
    }

    if (!offer_sent_) {
        if (const auto offer = peer_connection_.take_offer()) {
            send_offer(*offer);
            offer_sent_ = true;
            spdlog::info("Tracker offer sent to browser with complete ICE candidates");
        }
    }

    if (answer)
        peer_connection_.apply_answer(*answer);
}

void TrackerSignalingClient::send_offer(const std::string& sdp) {
    send_signal("browser", Json{{"type", "offer"}, {"sdp", sdp}});
}

void TrackerSignalingClient::handle_payload(const std::string& src, const Json& payload) {
    if (src != "browser")
        throw std::invalid_argument("unexpected tracker signaling sender: " + src);
    if (!payload.is_object())
        throw std::invalid_argument("tracker signal payload must be a JSON object");

    const auto type = read_string(payload, "type");
    if (type == "request") {
        std::lock_guard<std::mutex> lock(mutex_);
        connection_requested_ = true;
        return;
    }
    if (type == "answer") {
        auto sdp = read_string(payload, "sdp");
        if (sdp.find_first_not_of(" \t\r\n") == std::string::npos)
            throw std::invalid_argument("tracker answer SDP must not be empty");

        std::lock_guard<std::mutex> lock(mutex_);
        pending_answer_ = std::move(sdp);
        return;
    }

    spdlog::warn("Ignoring unsupported tracker signal: {}", type);
}

}  // namespace lingmu::tracker
