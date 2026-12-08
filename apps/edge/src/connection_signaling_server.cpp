#include "connection_signaling_server.h"
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>
#include <utility>

namespace lingmu {

static rtc::WebSocketServer::Configuration listen_on(const std::string& address, std::uint16_t port) {
    rtc::WebSocketServer::Configuration configuration;
    configuration.bindAddress = address;
    configuration.port = port;
    return configuration;
}

ConnectionSignalingServer::ConnectionSignalingServer(const std::string& bind_address, std::uint16_t port,
                                                   RtpTimeline& timeline)
    : timeline_(timeline), server_(listen_on(bind_address, port)) {
    server_.onClient([this, events = events_](std::shared_ptr<rtc::WebSocket> socket) {
        events->post([this, socket = std::move(socket)]() mutable {
            viewers_.emplace_back(std::move(socket), timeline_);
        });
    });
    spdlog::info("Preview signaling listening on {}:{}", bind_address, server_.port());
}

ConnectionSignalingServer::~ConnectionSignalingServer() {
    events_->close();
    server_.onClient(nullptr);
    server_.stop();
}

ConnectionSignalingServer::Viewer::Viewer(std::shared_ptr<rtc::WebSocket> connection, RtpTimeline& timeline)
    : socket(std::move(connection)), peer(events, timeline) {
    peer.set_offer_handler([this](const std::string& sdp) {
        if (socket->isOpen())
            socket->send(nlohmann::json{{"type", "offer"}, {"sdp", sdp}}.dump());
    });
    socket->onMessage([this, queue = events](rtc::message_variant data) {
        queue->post([this, data = std::move(data)]() mutable { receive(std::move(data)); });
    });
    socket->onClosed([this, queue = events] {
        queue->post([this] { peer.end_session(); });
    });
}

ConnectionSignalingServer::Viewer::~Viewer() {
    events->close();
    socket->resetCallbacks();
    socket->close();
}

void ConnectionSignalingServer::Viewer::receive(rtc::message_variant data) {
    const auto* text = std::get_if<std::string>(&data);
    if (!text)
        return;
    const auto message = nlohmann::json::parse(*text, nullptr, false);
    const auto type = message.find("type");
    if (type == message.end())
        return;
    if (*type == "request")
        peer.start_offer();
    const auto sdp = message.find("sdp");
    if (*type == "answer" && sdp != message.end() && sdp->is_string())
        peer.apply_answer(sdp->get_ref<const std::string&>());
}

void ConnectionSignalingServer::dispatch() {
    events_->dispatch();
    viewers_.remove_if([](Viewer& viewer) {
        viewer.events->dispatch();
        viewer.peer.tick();
        return viewer.peer.session_ended() || viewer.socket->isClosed();
    });
}

std::uint8_t ConnectionSignalingServer::playout_delay_id() const {
    std::uint8_t id = 0;
    for (const auto& viewer : viewers_) {
        if (!viewer.peer.is_connected())
            continue;
        id = viewer.peer.playout_delay_id();
        if (id == 0)
            break;
    }
    return id;
}

void ConnectionSignalingServer::send(const RtpPacket& packet) {
    for (auto& viewer : viewers_)
        viewer.peer.consume_packet(packet);
}

}  // namespace lingmu
