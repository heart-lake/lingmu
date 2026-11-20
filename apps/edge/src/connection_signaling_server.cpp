#include "connection_signaling_server.h"
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>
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
    if (socket_)
        socket_->close();
    if (server_)
        server_->stop();
}

void ConnectionSignalingServer::listen(const std::string& bind_address, std::uint16_t port) {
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
    if (socket_)
        return;
    socket_ = std::move(socket);
    socket_->onMessage([this, events = events_](rtc::message_variant data) {
        events->post([this, data = std::move(data)]() mutable { receive(std::move(data)); });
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
        return;
    const auto message = nlohmann::json::parse(*text, nullptr, false);
    const auto type = message.find("type");
    if (type == message.end())
        return;
    if (*type == "request") {
        request_();
        return;
    }
    const auto sdp = message.find("sdp");
    if (*type == "answer" && sdp != message.end() && sdp->is_string()) {
        const auto& description = sdp->get_ref<const std::string&>();
        if (description.find_first_not_of(" \r\n\t") != std::string::npos)
            answer_(description);
    }
}

void ConnectionSignalingServer::send_offer(const std::string& sdp) {
    if (socket_closed()) {
        finish();
        return;
    }
    if (socket_ && socket_->isOpen())
        socket_->send(nlohmann::json{{"type", "offer"}, {"sdp", sdp}}.dump());
}

}  // namespace lingmu
