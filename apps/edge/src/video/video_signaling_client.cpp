#include "video_signaling_client.h"

#include <exception>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <utility>
#include <variant>

namespace lingmu {

VideoSignalingClient::VideoSignalingClient() {
    socket_.onOpen([this]() {
        try {
            spdlog::info("Signaling WebSocket connected; registering as video");
            socket_.send(protocol_parser_.make_registration());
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
            // 不把消息处理异常传播到库的网络线程。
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

bool VideoSignalingClient::take_preview_request() {
    return preview_requested_.exchange(false);
}

std::optional<std::string> VideoSignalingClient::take_answer() {
    std::lock_guard<std::mutex> lock(answer_mutex_);
    auto answer = std::move(pending_answer_);
    pending_answer_.reset();
    return answer;
}

void VideoSignalingClient::send_offer(const std::string& sdp) {
    if (!is_registered())
        throw std::logic_error("cannot send signal before video registration completes");

    // 库的 send 返回 false 表示进入发送缓冲，不代表发送失败；失败由异常报告。
    socket_.send(protocol_parser_.make_offer(sdp));
}

void VideoSignalingClient::handle_message(const std::string& text) {
    auto message = protocol_parser_.parse(text);
    using Parser = VideoSignalingProtocolParser;

    if (std::holds_alternative<Parser::Registered>(message)) {
        if (!socket_.isOpen())
            throw std::invalid_argument("unexpected registration reply");
        registered_.store(true);
        spdlog::info("Signaling registered as video");
        return;
    }
    if (const auto* error = std::get_if<Parser::ServerError>(&message)) {
        spdlog::error("Signaling server error: {}", error->message);
        return;
    }

    if (!is_registered())
        throw std::invalid_argument("cannot receive browser signal before video registration completes");

    if (std::holds_alternative<Parser::PreviewRequest>(message))
        preview_requested_.store(true);
    else if (auto* answer = std::get_if<Parser::Answer>(&message)) {
        std::lock_guard<std::mutex> lock(answer_mutex_);
        pending_answer_ = std::move(answer->sdp);
    } else if (const auto* unsupported = std::get_if<Parser::UnsupportedSignal>(&message))
        spdlog::warn("Ignoring unsupported browser signal: {}", unsupported->type);
}

}  // namespace lingmu
