#include "video_signaling_client.h"

#include <exception>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <utility>
#include <variant>

namespace lingmu {

VideoSignalingClient::VideoSignalingClient(SignalHandler on_signal)
    : on_signal_(std::move(on_signal)) {
    socket_.onOpen([this]() {
        try {
            spdlog::info("Signaling WebSocket connected; registering as video");
            socket_.send(nlohmann::json{{"type", "register"}, {"role", "video"}}.dump());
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
            const auto message = nlohmann::json::parse(std::get<std::string>(data));
            handle_message(message);
        } catch (const std::exception& error) {
            // 不把解析或业务回调异常传播到库的网络线程。
            spdlog::warn("Signaling message handling failed: {}", error.what());
        }
    });
}

VideoSignalingClient::~VideoSignalingClient() {
    // 本版本的 resetCallbacks 等待正在执行的回调返回；此时成员和日志仍有效。
    socket_.resetCallbacks();
    registered_.store(false);
    try {
        socket_.close();
    } catch (const std::exception& error) {
        spdlog::warn("Closing signaling WebSocket failed: {}", error.what());
    }
}

void VideoSignalingClient::connect(const std::string& url) {
    spdlog::info("Connecting signaling WebSocket: {}", url);
    socket_.open(url);
}

bool VideoSignalingClient::is_registered() const {
    return registered_.load() && socket_.isOpen();
}

void VideoSignalingClient::send_signal(const nlohmann::json& payload) {
    if (!is_registered())
        throw std::logic_error("cannot send signal before video registration completes");
    const nlohmann::json message{
        {"type", "signal"}, {"src", "video"}, {"dest", "browser"}, {"payload", payload}
    };
    // 库的 send 返回 false 表示进入发送缓冲，不代表发送失败；失败由异常报告。
    socket_.send(message.dump());
}

void VideoSignalingClient::handle_message(const nlohmann::json& message) {
    if (!message.is_object())
        throw std::invalid_argument("expected a JSON object");
    const auto type = message.at("type").get<std::string>();
    if (type == "registered") {
        if (message.at("role") != "video" || !socket_.isOpen())
            throw std::invalid_argument("unexpected registration reply");
        registered_.store(true);
        spdlog::info("Signaling registered as video");
    } else if (type == "error") {
        spdlog::error("Signaling server error: {}", message.at("message").get<std::string>());
    } else if (type == "signal") {
        if (!is_registered() || message.at("src") != "browser" || message.at("dest") != "video")
            throw std::invalid_argument("unexpected signaling sender, destination or registration state");
        if (on_signal_) on_signal_(message.at("payload"));
    } else {
        throw std::invalid_argument("unsupported signaling message type: " + type);
    }
}

}  // namespace lingmu
