#include "peer_connection.h"
#include "tracker_signaling_client.h"

#include <chrono>
#include <deque>
#include <exception>
#include <iostream>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <rtc/datachannel.hpp>
#include <rtc/peerconnection.hpp>
#include <rtc/websocketserver.hpp>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>

namespace {

using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

void expect(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

template <typename Predicate>
void wait_until(Predicate predicate, const char* message) {
    const auto deadline = Clock::now() + 8s;
    while (!predicate()) {
        expect(Clock::now() < deadline, message);
        std::this_thread::sleep_for(5ms);
    }
}

// 回调只保留客户端消息；测试主线程按顺序发送协议输入。
class SignalingServer {
public:
    SignalingServer() : server_(configuration()) {
        server_.onClient([this](std::shared_ptr<rtc::WebSocket> socket) {
            socket->onMessage([this](rtc::message_variant data) {
                try {
                    std::lock_guard<std::mutex> lock(mutex_);
                    messages_.push_back(std::get<std::string>(std::move(data)));
                } catch (...) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    callback_error_ = std::current_exception();
                }
            });
            std::lock_guard<std::mutex> lock(mutex_);
            socket_ = std::move(socket);
        });
    }

    ~SignalingServer() {
        server_.onClient(nullptr);
        server_.stop();
        if (socket_)
            socket_->resetCallbacks();
    }

    std::string url() const {
        return "ws://127.0.0.1:" + std::to_string(server_.port()) + "/signaling";
    }

    std::shared_ptr<rtc::WebSocket> socket() {
        std::lock_guard<std::mutex> lock(mutex_);
        return socket_;
    }

    std::optional<Json> take_message() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (callback_error_)
            std::rethrow_exception(callback_error_);
        if (messages_.empty())
            return std::nullopt;
        auto text = std::move(messages_.front());
        messages_.pop_front();
        return Json::parse(text);
    }

private:
    static rtc::WebSocketServer::Configuration configuration() {
        rtc::WebSocketServer::Configuration config;
        config.bindAddress = "127.0.0.1";
        config.port = 0;
        return config;
    }

    std::mutex mutex_;
    std::shared_ptr<rtc::WebSocket> socket_;
    std::deque<std::string> messages_;
    std::exception_ptr callback_error_;
    rtc::WebSocketServer server_;
};

class BrowserPeer {
public:
    BrowserPeer() : peer(configuration()) {
        peer.onDataChannel([this](std::shared_ptr<rtc::DataChannel> channel) {
            std::lock_guard<std::mutex> lock(mutex_);
            channel_ = std::move(channel);
        });
    }
    ~BrowserPeer() { peer.resetCallbacks(); }

    std::shared_ptr<rtc::DataChannel> channel() {
        std::lock_guard<std::mutex> lock(mutex_);
        return channel_;
    }

private:
    static rtc::Configuration configuration() {
        rtc::Configuration config;
        config.disableAutoNegotiation = true;
        return config;
    }
    std::mutex mutex_;
    std::shared_ptr<rtc::DataChannel> channel_;

public:
    rtc::PeerConnection peer;
};

Json signal(Json payload) {
    return Json{{"type", "signal"}, {"src", "browser"}, {"dest", "tracker"},
                {"payload", std::move(payload)}};
}

void check_signaling() {
    SignalingServer server;
    lingmu::tracker::PeerConnection tracker_peer;
    std::unique_ptr<lingmu::common::SignalingClient> client =
        std::make_unique<lingmu::tracker::TrackerSignalingClient>(tracker_peer);
    expect(!client->is_registered() && !tracker_peer.is_connected() &&
           !tracker_peer.is_channel_open(), "new tracker connection must be idle");
    client->connect(server.url());

    std::optional<Json> message;
    wait_until([&] {
        message = server.take_message();
        return message.has_value();
    }, "tracker did not send registration");
    expect(*message == Json{{"type", "register"}, {"role", "tracker"}},
           "tracker registration is incorrect");
    wait_until([&] { return server.socket() != nullptr; }, "server lost tracker socket");
    const auto socket = server.socket();
    socket->send(signal(Json{{"type", "request"}}).dump());
    socket->send(Json{{"type", "registered"}, {"role", "video"}}.dump());
    socket->send(Json{{"type", "registered"}, {"role", "tracker"}}.dump());
    wait_until([&] { return client->is_registered(); }, "tracker did not register");

    auto wrong_sender = signal(Json{{"type", "request"}});
    wrong_sender["src"] = "video";
    socket->send(wrong_sender.dump());
    auto wrong_destination = signal(Json{{"type", "request"}});
    wrong_destination["dest"] = "video";
    socket->send(wrong_destination.dump());
    socket->send(signal("request").dump());
    socket->send(signal(Json{{"type", 42}}).dump());
    socket->send(signal(Json{{"type", "answer"}, {"sdp", " \t\r\n"}}).dump());
    const auto quiet_deadline = Clock::now() + 200ms;
    while (Clock::now() < quiet_deadline) {
        client->process();
        expect(!server.take_message(), "invalid tracker signal started negotiation");
        std::this_thread::sleep_for(5ms);
    }

    socket->send(signal(Json{{"type", "request"}}).dump());
    socket->send(signal(Json{{"type", "request"}}).dump());
    wait_until([&] {
        client->process();
        message = server.take_message();
        return message.has_value();
    }, "tracker request did not produce an offer");
    expect(message->at("type") == "signal" && message->at("src") == "tracker" &&
           message->at("dest") == "browser" && message->at("payload").at("type") == "offer",
           "tracker offer envelope is incorrect");
    const auto offer = message->at("payload").at("sdp").get<std::string>();
    expect(offer.find("a=candidate:") != std::string::npos &&
           offer.find("m=application ") != std::string::npos &&
           offer.find("m=video ") == std::string::npos,
           "tracker offer must contain complete ICE and a separate data connection");

    BrowserPeer browser;
    browser.peer.setRemoteDescription(rtc::Description(offer, rtc::Description::Type::Offer));
    browser.peer.setLocalDescription(rtc::Description::Type::Answer);
    wait_until([&] {
        client->process();
        return browser.peer.gatheringState() == rtc::PeerConnection::GatheringState::Complete;
    }, "browser ICE gathering did not complete");
    const auto answer = browser.peer.localDescription();
    expect(answer.has_value(), "browser did not generate an answer");
    socket->send(signal(Json{{"type", "answer"}, {"sdp", std::string(*answer)}}).dump());
    wait_until([&] {
        client->process();
        const auto channel = browser.channel();
        return tracker_peer.is_connected() && tracker_peer.is_channel_open() &&
               browser.peer.state() == rtc::PeerConnection::State::Connected &&
               channel && channel->isOpen();
    }, "tracker peer and control channel did not connect");
    const auto channel = browser.channel();
    const auto reliability = channel->reliability();
    expect(channel->label() == "control" && !reliability.unordered &&
           !reliability.maxPacketLifeTime && !reliability.maxRetransmits,
           "control channel must be reliable and ordered");

    socket->send(signal(Json{{"type", "request"}}).dump());
    const auto repeat_deadline = Clock::now() + 100ms;
    while (Clock::now() < repeat_deadline) {
        client->process();
        expect(!server.take_message(), "repeated tracker request produced another offer");
        std::this_thread::sleep_for(5ms);
    }
    socket->close();
    wait_until([&] { return !client->is_registered(); }, "closed tracker remained registered");
    expect(tracker_peer.is_connected() && tracker_peer.is_channel_open(),
           "signaling close disconnected the tracker peer");
    client.reset();
    expect(tracker_peer.is_connected(), "signaling destruction disconnected tracker");
}

void check_active_destruction() {
    SignalingServer server;
    lingmu::tracker::PeerConnection peer;
    std::unique_ptr<lingmu::common::SignalingClient> client =
        std::make_unique<lingmu::tracker::TrackerSignalingClient>(peer);
    client->connect(server.url());
    wait_until([&] { return server.take_message().has_value(); }, "tracker did not connect");
    wait_until([&] { return server.socket() != nullptr; }, "server did not retain tracker");
    const auto socket = server.socket();
    expect(socket->isOpen(), "tracker socket was not active before destruction");
    client.reset();
    wait_until([&] { return socket->isClosed(); }, "tracker destruction did not close signaling");
}

}  // namespace

int main() {
    try {
        check_signaling();
        check_active_destruction();
        std::cout << "Tracker signaling client integration passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Tracker signaling client integration failed: " << error.what() << '\n';
        return 1;
    }
}
