#include "connection_signaling_server.h"
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <utility>
#include <variant>

namespace lingmu {

ConnectionSignalingServer::ConnectionSignalingServer(
    std::shared_ptr<NetworkEvents> events,
    std::function<void()> request,
    std::function<void(const std::string&)> answer,
    std::function<void()> closed)
    : events_(std::move(events)), request_(std::move(request)), answer_(std::move(answer)),
      closed_handler_(std::move(closed)) {}

ConnectionSignalingServer::~ConnectionSignalingServer() {
    events_->close();
    if (server_)
        server_->onClient(nullptr);
    if (socket_)
        socket_->resetCallbacks();
    try {
        if (socket_)
            socket_->close();
        if (server_)
            server_->stop();
    } catch (...) {
        // 退出清理不生成新的业务故障。
    }
}

void ConnectionSignalingServer::listen(const std::string& bind_address, std::uint16_t port) {
    if (server_)
        throw std::logic_error("signaling server already started");
    rtc::WebSocketServer::Configuration configuration;
    configuration.bindAddress = bind_address;
    configuration.port = port;
    server_ = std::make_unique<rtc::WebSocketServer>(configuration);
    server_->onClient([this, events = events_](std::shared_ptr<rtc::WebSocket> socket) {
        events->post([this, socket = std::move(socket)]() mutable { accept(std::move(socket)); });
    });
    spdlog::info("Connection signaling server listening on {}:{}", bind_address, server_->port());
}

std::uint16_t ConnectionSignalingServer::port() const {
    return server_ ? server_->port() : 0;
}

void ConnectionSignalingServer::accept(std::shared_ptr<rtc::WebSocket> socket) {
    if (!socket || socket_)
        throw std::runtime_error("only one signaling client is supported");
    socket_ = std::move(socket);
    socket_->onMessage([this, events = events_](rtc::message_variant data) {
        events->post([this, data = std::move(data)]() mutable { receive(std::move(data)); });
    });
    socket_->onError([events = events_](std::string error) {
        events->fail("signaling WebSocket error: " + error);
    });
    socket_->onClosed([this, events = events_] {
        events->post([this] { finish(); });
    });
}

void ConnectionSignalingServer::finish() {
    if (closed_)
        return;
    closed_ = true;
    closed_handler_();
}

bool ConnectionSignalingServer::socket_closed() const {
    return closed_ || (socket_ && (socket_->readyState() == rtc::WebSocket::State::Closing ||
                                   socket_->readyState() == rtc::WebSocket::State::Closed));
}

void ConnectionSignalingServer::receive(rtc::message_variant data) {
    if (socket_closed()) {
        finish();
        return;
    }
    const auto* text = std::get_if<std::string>(&data);
    if (!text)
        throw std::invalid_argument("signaling requires a JSON text message");
    const auto message = nlohmann::json::parse(*text);
    if (!message.is_object() || !message.contains("type") || !message["type"].is_string())
        throw std::invalid_argument("signaling requires a type string");
    const auto type = message["type"].get<std::string>();
    if (type == "request") {
        request_();
        return;
    }
    if (type != "answer" || !message.contains("sdp") || !message["sdp"].is_string())
        throw std::invalid_argument("unsupported signaling request");
    const auto sdp = message["sdp"].get<std::string>();
    if (sdp.find_first_not_of(" \r\n\t") == std::string::npos)
        throw std::invalid_argument("empty signaling answer");
    answer_(sdp);
}

void ConnectionSignalingServer::send_offer(const std::string& sdp) {
    if (socket_closed()) {
        finish();
        return;
    }
    if (!socket_ || !socket_->isOpen() || sdp.empty())
        throw std::runtime_error("cannot send signaling offer");
    try {
        socket_->send(nlohmann::json{{"type", "offer"}, {"sdp", sdp}}.dump());
    } catch (...) {
        if (!socket_closed())
            throw;
        finish();
    }
}

}  // namespace lingmu
