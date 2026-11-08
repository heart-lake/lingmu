#include "video_signaling_protocol_parser.h"

#include <nlohmann/json.hpp>
#include <stdexcept>
#include <utility>

namespace lingmu {

VideoSignalingProtocolParser::Message VideoSignalingProtocolParser::parse(
    const std::string& text) const {
    const auto message = nlohmann::json::parse(text);
    if (!message.is_object())
        throw std::invalid_argument("expected a JSON object");

    const auto type = message.at("type").get<std::string>();
    if (type == "registered") {
        if (message.at("role") != "video")
            throw std::invalid_argument("unexpected registration reply");
        return Registered{};
    }
    if (type == "error")
        return ServerError{message.at("message").get<std::string>()};
    if (type != "signal")
        throw std::invalid_argument("unsupported signaling message type: " + type);

    if (message.at("src") != "browser" || message.at("dest") != "video")
        throw std::invalid_argument("unexpected signaling sender or destination");

    const auto& payload = message.at("payload");
    if (!payload.is_object())
        throw std::invalid_argument("browser signal must be a JSON object");

    const auto signal_type = payload.at("type").get<std::string>();
    if (signal_type == "request")
        return PreviewRequest{};
    if (signal_type == "answer") {
        auto sdp = payload.at("sdp").get<std::string>();
        if (sdp.find_first_not_of(" \t\r\n") == std::string::npos)
            throw std::invalid_argument("browser answer SDP must not be empty");
        return Answer{std::move(sdp)};
    }
    return UnsupportedSignal{signal_type};
}

std::string VideoSignalingProtocolParser::make_registration() const {
    return nlohmann::json{{"type", "register"}, {"role", "video"}}.dump();
}

std::string VideoSignalingProtocolParser::make_offer(const std::string& sdp) const {
    return nlohmann::json{
        {"type", "signal"}, {"src", "video"}, {"dest", "browser"},
        {"payload", {{"type", "offer"}, {"sdp", sdp}}}
    }.dump();
}

}  // namespace lingmu
