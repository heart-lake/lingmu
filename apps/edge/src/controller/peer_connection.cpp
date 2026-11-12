#include "peer_connection.h"

#include <algorithm>
#include <exception>
#include <rtc/datachannel.hpp>
#include <rtc/peerconnection.hpp>
#include <spdlog/spdlog.h>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <variant>

namespace lingmu::controller {

PeerConnection::~PeerConnection() {
    clear_listeners();
    std::shared_ptr<rtc::PeerConnection> peer;
    std::shared_ptr<rtc::DataChannel> channel;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        channel_open_.store(false);
        connected_.store(false);
        peer = std::move(peer_);
        channel = std::move(control_channel_);
    }

    if (channel)
        channel->resetCallbacks();
    if (!peer)
        return;

    // 回调解除并返回后，才关闭连接并释放回调所引用的状态成员。
    peer->resetCallbacks();
    try {
        peer->close();
    } catch (const std::exception& error) {
        spdlog::warn("Closing controller PeerConnection failed: {}", error.what());
    }
}

void PeerConnection::start_offer() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (peer_) {
        spdlog::warn("Ignoring repeated control request; controller PeerConnection already exists");
        return;
    }

    rtc::Configuration config;
    config.disableAutoNegotiation = true;// 当前只在局域网使用；不设置 STUN/TURN，由会话显式生成一次 offer。
    peer_ = std::make_shared<rtc::PeerConnection>(config);
    // peer connection 的连接状态回调
    peer_->onStateChange([this](rtc::PeerConnection::State state) {
        const bool connected = state == rtc::PeerConnection::State::Connected;
        connected_.store(connected);
        std::ostringstream text;
        text << state;
        spdlog::info("Controller PeerConnection state: {}", text.str());
    });
    // peer connection 的 ICE 候选收集状态回调
    peer_->onGatheringStateChange(
        [this](rtc::PeerConnection::GatheringState state) {
            if (state != rtc::PeerConnection::GatheringState::Complete)
                return;

            std::string sdp;
            {
                std::lock_guard<std::mutex> handler_lock(mutex_);
                if (peer_) {
                    const auto description = peer_->localDescription();
                    if (description &&
                        description->type() == rtc::Description::Type::Offer)
                        sdp = std::string(*description);
                }
            }
            if (sdp.empty()) {
                spdlog::error("Controller ICE gathering completed without a local offer");
                return;
            }
            notify_listener([&sdp](Listener& listener) { listener.on_peer_offer(sdp); });
        });

    // 默认参数为可靠、有序传输；保留强引用，确保通道存活至连接退出。
    control_channel_ = peer_->createDataChannel("control");
    control_channel_->onOpen([this]() {
        channel_open_.store(true);
        spdlog::info("Controller control DataChannel opened");

        notify_listener([](Listener& listener) { listener.on_control_channel_open(); });
    });
    control_channel_->onClosed([this]() {
        channel_open_.store(false);
        spdlog::info("Controller control DataChannel closed");
        notify_listener([](Listener& listener) { listener.on_control_channel_closed(); });
    });
    control_channel_->onError([this](const std::string& error) {
        channel_open_.store(false);
        spdlog::warn("Controller control DataChannel error: {}", error);
        notify_listener([](Listener& listener) { listener.on_control_channel_closed(); });
    });
    control_channel_->onMessage([this](rtc::message_variant data) {
        if (!std::holds_alternative<std::string>(data)) {
            spdlog::warn("Ignoring binary control message; expected JSON text");
            return;
        }

        const auto& text = std::get<std::string>(data);
        notify_listener([&text](Listener& listener) { listener.on_control_message(text); });
    });

    peer_->setLocalDescription(rtc::Description::Type::Offer);
    spdlog::info("Controller PeerConnection created: reliable ordered control; gathering ICE candidates");
}

void PeerConnection::apply_answer(const std::string& sdp) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!peer_ || !peer_->localDescription())
        throw std::logic_error("cannot apply controller answer before creating an offer");
    if (peer_->remoteDescription())
        throw std::logic_error("controller answer has already been applied");
    if (sdp.find_first_not_of(" \t\r\n") == std::string::npos)
        throw std::invalid_argument("controller answer SDP must not be empty");

    peer_->setRemoteDescription(rtc::Description(sdp, rtc::Description::Type::Answer));
    spdlog::info("Controller answer applied; waiting for PeerConnection to connect");
}

bool PeerConnection::is_connected() const noexcept {
    return connected_.load();
}

bool PeerConnection::is_channel_open() const noexcept {
    return channel_open_.load();
}

void PeerConnection::register_listener(Listener& listener) {
    const std::lock_guard<std::mutex> lock(listener_mutex_);
    if (std::find(listeners_.begin(), listeners_.end(), &listener) == listeners_.end())
        listeners_.push_back(&listener);
}

void PeerConnection::unregister_listener(Listener& listener) {
    const std::lock_guard<std::mutex> lock(listener_mutex_);
    listeners_.erase(std::remove(listeners_.begin(), listeners_.end(), &listener),
                     listeners_.end());
}

void PeerConnection::clear_listeners() {
    const std::lock_guard<std::mutex> lock(listener_mutex_);
    listeners_.clear();
}

void PeerConnection::notify_listener(
    const std::function<void(Listener&)>& callback) {
    const std::lock_guard<std::mutex> lock(listener_mutex_);
    for (auto* listener : listeners_) {
        try {
            callback(*listener);
        } catch (const std::exception& error) {
            spdlog::warn("Controller peer listener failed: {}", error.what());
        } catch (...) {
            spdlog::warn("Controller peer listener failed with an unknown exception");
        }
    }
}

bool PeerConnection::send_control_message(const std::string& text) {
    if (!channel_open_.load())
        return false;

    std::shared_ptr<rtc::DataChannel> channel;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        channel = control_channel_;
    }
    if (!channel)
        return false;

    try {
        channel->send(text);
        return true;
    } catch (const std::exception& error) {
        spdlog::warn("Sending controller control message failed: {}", error.what());
        return false;
    }
}

}  // namespace lingmu::controller
