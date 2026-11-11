#include "peer_connection.h"

#include <exception>
#include <utility>
#include <variant>
#include <rtc/datachannel.hpp>
#include <rtc/peerconnection.hpp>
#include <spdlog/spdlog.h>
#include <sstream>
#include <stdexcept>

namespace lingmu::tracker {

PeerConnection::~PeerConnection() {
    if (control_channel_)
        control_channel_->resetCallbacks();
    control_message_handler_ = nullptr;
    channel_open_handler_ = nullptr;
    if (!peer_)
        return;

    // 所有回调解除并返回后，才关闭连接并释放回调所引用的状态成员。
    peer_->resetCallbacks();
    channel_open_.store(false);
    connected_.store(false);
    try {
        peer_->close();
    } catch (const std::exception& error) {
        spdlog::warn("Closing tracker PeerConnection failed: {}", error.what());
    }
}

void PeerConnection::apply_offer() {
    if (peer_) {
        spdlog::warn("Ignoring repeated control request; tracker PeerConnection already exists");
        return;
    }

    rtc::Configuration config;
    // 当前只在局域网使用；不设置 STUN/TURN，由主线程显式生成一次 offer。
    config.disableAutoNegotiation = true;
    peer_ = std::make_shared<rtc::PeerConnection>(config);
    peer_->onStateChange([this](rtc::PeerConnection::State state) {
        connected_.store(state == rtc::PeerConnection::State::Connected);
        std::ostringstream text;
        text << state;
        spdlog::info("Tracker PeerConnection state: {}", text.str());
    });
    peer_->onGatheringStateChange([this](rtc::PeerConnection::GatheringState state) {
        if (state == rtc::PeerConnection::GatheringState::Complete)
            gathering_complete_.store(true);
    });

    // 默认参数为可靠、有序传输；保留强引用，确保通道存活至连接退出。
    control_channel_ = peer_->createDataChannel("control");
    control_channel_->onOpen([this]() {
        channel_open_.store(true);
        spdlog::info("Tracker control DataChannel opened");
        if (channel_open_handler_)
            channel_open_handler_();
    });
    control_channel_->onClosed([this]() {
        channel_open_.store(false);
        spdlog::info("Tracker control DataChannel closed");
    });
    control_channel_->onError([this](const std::string& error) {
        channel_open_.store(false);
        spdlog::warn("Tracker control DataChannel error: {}", error);
    });
    control_channel_->onMessage([this](rtc::message_variant data) {
        if (!std::holds_alternative<std::string>(data)) {
            spdlog::warn("Ignoring binary control message; expected JSON text");
            return;
        }
        if (control_message_handler_)
            control_message_handler_(std::get<std::string>(data));
    });

    peer_->setLocalDescription(rtc::Description::Type::Offer);
    spdlog::info("Tracker PeerConnection created: reliable ordered control; gathering ICE candidates");
}

std::optional<std::string> PeerConnection::take_offer() {
    if (!gathering_complete_.exchange(false))
        return std::nullopt;

    const auto description = peer_->localDescription();
    if (!description || description->type() != rtc::Description::Type::Offer)
        throw std::runtime_error("tracker ICE gathering completed without a local offer");
    return std::string(*description);
}

void PeerConnection::apply_answer(const std::string& sdp) {
    if (!peer_ || !peer_->localDescription())
        throw std::logic_error("cannot apply tracker answer before creating an offer");
    if (peer_->remoteDescription())
        throw std::logic_error("tracker answer has already been applied");
    if (sdp.find_first_not_of(" \t\r\n") == std::string::npos)
        throw std::invalid_argument("tracker answer SDP must not be empty");

    peer_->setRemoteDescription(rtc::Description(sdp, rtc::Description::Type::Answer));
    spdlog::info("Tracker answer applied; waiting for PeerConnection to connect");
}

bool PeerConnection::is_connected() const noexcept {
    return connected_.load();
}

bool PeerConnection::is_channel_open() const noexcept {
    return channel_open_.load();
}

void PeerConnection::set_control_message_handler(ControlMessageHandler handler) {
    control_message_handler_ = std::move(handler);
}

void PeerConnection::set_channel_open_handler(ChannelOpenHandler handler) {
    channel_open_handler_ = std::move(handler);
}

bool PeerConnection::send_control_message(const std::string& text) {
    if (!channel_open_.load() || !control_channel_)
        return false;

    try {
        control_channel_->send(text);
        return true;
    } catch (const std::exception& error) {
        spdlog::warn("Sending tracker control message failed: {}", error.what());
        return false;
    }
}

}  // namespace lingmu::tracker
