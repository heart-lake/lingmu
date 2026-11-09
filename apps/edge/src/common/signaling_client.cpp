#include "signaling_client.h"

#include <exception>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <utility>
#include <variant>

namespace lingmu::common {
namespace {

using Json = nlohmann::json;

std::string read_string(const Json& document, const char* name) {
    const auto field = document.find(name);
    if (field == document.end() || !field->is_string())
        throw std::invalid_argument(std::string(name) + ": must be a string");
    return field->get<std::string>();
}

}  // namespace

SignalingClient::SignalingClient(std::string role) : role_(std::move(role)) {
    socket_.onOpen([this]() {
        try {
            socket_.send(Json{{"type", "register"}, {"role", role_}}.dump());
        } catch (const std::exception& error) {
            spdlog::error("Signaling registration failed: {}", error.what());
        }
    });
    socket_.onClosed([this]() {
        registered_.store(false);
        spdlog::info("Signaling WebSocket closed");
    });
    socket_.onError([this](const std::string& error) {
        registered_.store(false);
        spdlog::error("Signaling WebSocket error: {}", error);
    });
    socket_.onMessage([this](rtc::message_variant data) {
        if (!std::holds_alternative<std::string>(data)) {
            spdlog::warn("Ignoring binary signaling message; expected JSON text");
            return;
        }
        try {
            handle_message(std::get<std::string>(data));
        } catch (const std::exception& error) {
            // 外层协议和业务 payload 的异常均不传播到网络库线程。
            spdlog::warn("Signaling message handling failed: {}", error.what());
        }
    });
}

SignalingClient::~SignalingClient() {
    disconnect();
}

void SignalingClient::disconnect() noexcept {
    socket_.resetCallbacks();
    registered_.store(false);
    try {
        socket_.close();
    } catch (const std::exception& error) {
        spdlog::warn("Closing signaling WebSocket failed: {}", error.what());
    }
}

void SignalingClient::connect(const std::string& url) {
    spdlog::info("Connecting signaling WebSocket: {}", url);
    socket_.open(url);
}

bool SignalingClient::is_registered() const {
    return registered_.load() && socket_.isOpen();
}

void SignalingClient::send_signal(const std::string& dest, const Json& payload) {
    if (!is_registered())
        throw std::logic_error("cannot send signal before registration completes");

    // send() 返回 false 表示进入发送缓冲，发送失败由异常报告。
    socket_.send(Json{
        {"type", "signal"}, {"src", role_}, {"dest", dest}, {"payload", payload}
    }.dump());
}

void SignalingClient::handle_message(const std::string& text) {
    const auto message = Json::parse(text);
    if (!message.is_object())
        throw std::invalid_argument("signaling message must be a JSON object");

    const auto type = read_string(message, "type");
    if (type == "registered") {
        if (read_string(message, "role") != role_)
            throw std::invalid_argument("unexpected registration reply");
        if (!socket_.isOpen())
            throw std::invalid_argument("registration reply on a closed socket");

        registered_.store(true);
        spdlog::info("Signaling registered as {}", role_);
        return;
    }
    if (type == "error") {
        spdlog::error("Signaling server error: {}", read_string(message, "message"));
        return;
    }
    if (type != "signal")
        throw std::invalid_argument("unsupported signaling message type: " + type);
    if (!is_registered())
        throw std::invalid_argument("cannot receive signal before registration completes");

    const auto src = read_string(message, "src");
    if (read_string(message, "dest") != role_)
        throw std::invalid_argument("unexpected signaling sender or destination");

    handle_payload(src, message.at("payload"));
}

}  // namespace lingmu::common
