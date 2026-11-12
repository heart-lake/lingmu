#include "signaling_server.h"

#include <algorithm>
#include <exception>
#include <nlohmann/json.hpp>
#include <rtc/websocket.hpp>
#include <rtc/websocketserver.hpp>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <utility>
#include <variant>

namespace lingmu::common {
namespace {

using Json = nlohmann::json;

constexpr std::size_t kMaxOutboundMessages = 16;
constexpr std::size_t kMaxPendingTasks = 64;

std::string read_string(const Json& document, const char* name) {
    const auto field = document.find(name);
    if (field == document.end() || !field->is_string())
        throw std::invalid_argument(std::string(name) + ": must be a string");
    return field->get<std::string>();
}

std::string read_sdp(const Json& document) {
    auto sdp = read_string(document, "sdp");
    if (sdp.find_first_not_of(" \t\r\n") == std::string::npos)
        throw std::invalid_argument("sdp: must not be empty");
    return sdp;
}

}  // namespace

SignalingServer::SignalingServer() {}

SignalingServer::~SignalingServer() {
    clear_listeners();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        shutting_down_ = true;
    }
    loop_wake_.notify_all();
    if (loop_.joinable())
        loop_.join();
    sender_wake_.notify_all();
    if (sender_.joinable())
        sender_.join();

    std::unique_ptr<rtc::WebSocketServer> server;
    std::shared_ptr<rtc::WebSocket> socket;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        server = std::move(ws_server_);
        socket = socket_;
        socket_.reset();
    }

    if (server)
        server->onClient(nullptr);
    if (socket) {
        socket->resetCallbacks();
        try {
            socket->close();
        } catch (const std::exception& error) {
            spdlog::warn("Closing signaling WebSocket failed: {}", error.what());
        }
    }
    if (server) {
        try {
            server->stop();
        } catch (const std::exception& error) {
            spdlog::warn("Stopping signaling server failed: {}", error.what());
        }
    }
}

void SignalingServer::register_listener(Listener& listener) {
    std::lock_guard<std::mutex> lock(listener_mutex_);
    if (std::find(listeners_.begin(), listeners_.end(), &listener) == listeners_.end())
        listeners_.push_back(&listener);
}

void SignalingServer::unregister_listener(Listener& listener) {
    std::lock_guard<std::mutex> lock(listener_mutex_);
    listeners_.erase(std::remove(listeners_.begin(), listeners_.end(), &listener),
                     listeners_.end());
}

void SignalingServer::clear_listeners() {
    std::lock_guard<std::mutex> lock(listener_mutex_);
    listeners_.clear();
}

void SignalingServer::notify_listener(
    const std::function<void(Listener&)>& callback) {
    std::lock_guard<std::mutex> lock(listener_mutex_);
    for (auto* listener : listeners_) {
        try {
            callback(*listener);
        } catch (const std::exception& error) {
            spdlog::warn("Signaling listener failed: {}", error.what());
        } catch (...) {
            spdlog::warn("Signaling listener failed with an unknown exception");
        }
    }
}

void SignalingServer::listen(const std::string& bind_address,
                              std::uint16_t listening_port) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (ws_server_ || shutting_down_)
            throw std::logic_error("signaling server is already listening");
    }
    {
        std::lock_guard<std::mutex> lock(listener_mutex_);
        if (listeners_.empty())
            throw std::logic_error(
                "register a signaling listener before listen");
    }

    rtc::WebSocketServer::Configuration configuration;
    configuration.bindAddress = bind_address;
    configuration.port = listening_port;

    try {
        ws_server_ = std::make_unique<rtc::WebSocketServer>(configuration);
    } catch (const std::exception& error) {
        throw std::runtime_error(
            std::string("signaling server failed to listen: ") + error.what());
    }

    auto on_client = [this](std::shared_ptr<rtc::WebSocket> socket) {
        if (!socket)
            return;

        std::uint64_t connection_id = 0;
        bool reject_browser = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            reject_browser = shutting_down_ || !ws_server_ || socket_;
            if (!reject_browser) {
                connection_id = ++next_connection_id_;
                browser_connection_id_ = connection_id;
                socket_ = socket;
            }
        }

        if (reject_browser) {
            spdlog::warn("Rejecting an extra signaling browser");
            try {
                socket->close();
            } catch (const std::exception& error) {
                spdlog::warn("Closing an extra signaling browser failed: {}",
                             error.what());
            }
            return;
        }

        auto on_closed = [this, connection_id]() {
            drop_browser(connection_id);
        };
        auto on_error = [this, connection_id](const std::string& error) {
            spdlog::error("Signaling WebSocket error: {}", error);
            drop_browser(connection_id);
        };
        auto on_message = [this](rtc::message_variant data) {
            if (!std::holds_alternative<std::string>(data)) {
                spdlog::warn("Ignoring binary signaling message; expected JSON text");
                return;
            }
            // 解析、校验与 Listener 调用全部进入事件循环，保证与其他
            // 信令任务串行；协议错误由 run_loop 统一记录。
            auto text = std::get<std::string>(std::move(data));
            post([this, text = std::move(text)] { dispatch_message(text); });
        };

        socket->onClosed(std::move(on_closed));
        socket->onError(std::move(on_error));
        socket->onMessage(std::move(on_message));
        spdlog::info("Signaling browser connected");
    };

    ws_server_->onClient(std::move(on_client));
    loop_ = std::thread([this] { run_loop(); });
    sender_ = std::thread([this] { run_sender(); });
    spdlog::info("Signaling server listening on {}:{}",
                 bind_address, ws_server_->port());
}

std::uint16_t SignalingServer::port() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ws_server_ ? ws_server_->port() : 0;
}

bool SignalingServer::has_browser() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return socket_ && socket_->isOpen();
}

void SignalingServer::send_offer(const std::string& sdp) {
    if (sdp.find_first_not_of(" \t\r\n") == std::string::npos) {
        spdlog::warn("Ignoring an empty signaling offer");
        return;
    }
    enqueue_payload(Json{{"type", "offer"}, {"sdp", sdp}}.dump());
}

void SignalingServer::post(Task task) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shutting_down_)
            return;
        if (tasks_.size() >= kMaxPendingTasks) {
            spdlog::warn("Signaling task queue full; dropping the oldest task");
            tasks_.pop_front();
        }
        tasks_.push_back(std::move(task));
    }
    loop_wake_.notify_all();
}

void SignalingServer::run_loop() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!shutting_down_) {
        if (tasks_.empty()) {
            loop_wake_.wait(lock);
            continue;
        }

        auto task = std::move(tasks_.front());
        tasks_.pop_front();
        lock.unlock();
        try {
            task();
        } catch (const std::exception& error) {
            // 单个任务的协议或业务异常不终止事件循环。
            spdlog::warn("Signaling task failed: {}", error.what());
        } catch (...) {
            spdlog::warn("Signaling task failed with an unknown exception");
        }
        lock.lock();
    }
}

void SignalingServer::enqueue_payload(std::string payload) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shutting_down_)
            return;
        // 缓冲区有界；极端积压时丢最旧消息，避免发送停滞导致内存增长。
        if (outbound_.size() >= kMaxOutboundMessages) {
            spdlog::warn("Signaling outbound buffer full; dropping the oldest message");
            outbound_.pop_front();
        }
        outbound_.push_back(std::move(payload));
    }
    sender_wake_.notify_all();
}

void SignalingServer::run_sender() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!shutting_down_) {
        if (outbound_.empty()) {
            sender_wake_.wait(lock);
            continue;
        }

        auto payload = std::move(outbound_.front());
        outbound_.pop_front();
        const auto socket = socket_;
        // 浏览器断开后待发消息失去目的地，直接丢弃，新连接重新协商。
        if (!socket) {
            spdlog::debug("Dropping signaling payload without an active browser");
            continue;
        }

        lock.unlock();
        try {
            socket->send(payload);
        } catch (const std::exception& error) {
            spdlog::warn("Sending signaling payload failed: {}", error.what());
        }
        lock.lock();
    }
}

void SignalingServer::dispatch_message(const std::string& text) {
    const auto payload = Json::parse(text);
    if (!payload.is_object())
        throw std::invalid_argument("signaling message must be a JSON object");

    const auto type = read_string(payload, "type");
    if (type == "request") {
        notify_listener([](Listener& listener) { listener.on_signaling_request(); });
        return;
    }
    if (type == "offer") {
        const auto sdp = read_sdp(payload);
        notify_listener([&sdp](Listener& listener) { listener.on_signaling_offer(sdp); });
        return;
    }
    if (type == "answer") {
        const auto sdp = read_sdp(payload);
        notify_listener([&sdp](Listener& listener) { listener.on_signaling_answer(sdp); });
        return;
    }

    throw std::invalid_argument("unsupported signaling message type: " + type);
}

void SignalingServer::drop_browser(std::uint64_t connection_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (browser_connection_id_ != connection_id)
        return;

    socket_.reset();
    spdlog::info("Signaling browser disconnected");
}

}  // namespace lingmu::common
