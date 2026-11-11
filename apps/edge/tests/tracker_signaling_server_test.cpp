#include "peer_connection.h"
#include "tracker_signaling_server.h"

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
#include <rtc/websocket.hpp>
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

template<typename Predicate>
void wait_until(Predicate predicate, const char* message) {
    const auto deadline = Clock::now() + 8s;
    while (!predicate()) {
        expect(Clock::now() < deadline, message);
        std::this_thread::sleep_for(5ms);
    }
}

// 模拟浏览器侧的 WebSocket 客户端，只保留服务端发来的 payload。
class BrowserSocket {
public:
    explicit BrowserSocket(const std::string& url) {
        socket_.onMessage([this](rtc::message_variant data) {
            try {
                std::lock_guard<std::mutex> lock(mutex_);
                messages_.push_back(std::get<std::string>(std::move(data)));
            } catch (...) {
                std::lock_guard<std::mutex> lock(mutex_);
                callback_error_ = std::current_exception();
            }
        });
        socket_.open(url);
    }

    ~BrowserSocket() {
        socket_.resetCallbacks();
        socket_.close();
    }

    void send(const Json& payload) {
        wait_until([&] { return socket_.isOpen(); },
                   "browser WebSocket did not open");
        socket_.send(payload.dump());
    }

    void send_raw(const std::string& text) {
        wait_until([&] { return socket_.isOpen(); },
                   "browser WebSocket did not open");
        socket_.send(text);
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

    bool is_closed() const {
        return socket_.isClosed();
    }

private:
    std::mutex mutex_;
    std::deque<std::string> messages_;
    std::exception_ptr callback_error_;
    rtc::WebSocket socket_;
};

class BrowserPeer {
public:
    BrowserPeer() : peer(configuration()) {
        peer.onDataChannel([this](std::shared_ptr<rtc::DataChannel> channel) {
            std::lock_guard<std::mutex> lock(mutex_);
            channel_ = std::move(channel);
        });
    }

    ~BrowserPeer() {
        peer.resetCallbacks();
    }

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

void check_signaling() {
    lingmu::tracker::PeerConnection tracker_peer;
    lingmu::tracker::TrackerSignalingServer server(tracker_peer);
    server.listen("127.0.0.1", 0);
    BrowserSocket browser("ws://127.0.0.1:" + std::to_string(server.port()));

    wait_until([&] { return server.has_browser(); },
               "tracker server did not accept the browser");
    browser.send_raw("{invalid JSON");
    browser.send(Json::array({42}));
    browser.send(Json{{"type", 42}});
    browser.send(Json{{"type", "offer"}, {"sdp", " \t\r\n"}});
    browser.send(Json{{"type", "answer"}, {"sdp", " \t\r\n"}});
    browser.send(Json{{"type", "unsupported"}});
    const auto quiet_deadline = Clock::now() + 200ms;
    while (Clock::now() < quiet_deadline) {
        server.process();
        expect(!browser.take_message(), "invalid tracker signal started negotiation");
        std::this_thread::sleep_for(5ms);
    }

    browser.send(Json{{"type", "request"}});
    browser.send(Json{{"type", "request"}});
    std::optional<Json> message;
    wait_until([&] {
        server.process();
        message = browser.take_message();
        return message.has_value();
    }, "tracker request did not produce an offer");
    expect(message->at("type") == "offer" &&
               message->contains("sdp") &&
               message->at("sdp").is_string(),
           "tracker offer must be sent as the payload itself");
    const auto offer = message->at("sdp").get<std::string>();
    expect(offer.find("a=candidate:") != std::string::npos &&
           offer.find("m=application ") != std::string::npos &&
           offer.find("m=video ") == std::string::npos,
           "tracker offer must contain complete ICE and a separate data connection");

    BrowserPeer browser_peer;
    browser_peer.peer.setRemoteDescription(
        rtc::Description(offer, rtc::Description::Type::Offer));
    browser_peer.peer.setLocalDescription(
        rtc::Description::Type::Answer);
    wait_until([&] {
        server.process();
        return browser_peer.peer.gatheringState() ==
               rtc::PeerConnection::GatheringState::Complete;
    }, "browser ICE gathering did not complete");
    const auto answer = browser_peer.peer.localDescription();
    expect(answer.has_value(), "browser did not generate an answer");
    browser.send(Json{{"type", "answer"}, {"sdp", std::string(*answer)}});
    wait_until([&] {
        server.process();
        const auto channel = browser_peer.channel();
        return tracker_peer.is_connected() && tracker_peer.is_channel_open() &&
               browser_peer.peer.state() == rtc::PeerConnection::State::Connected &&
               channel && channel->isOpen();
    }, "tracker peer and control channel did not connect");

    const auto channel = browser_peer.channel();
    const auto reliability = channel->reliability();
    expect(channel->label() == "control" && !reliability.unordered &&
           !reliability.maxPacketLifeTime && !reliability.maxRetransmits,
           "control channel must be reliable and ordered");

    browser.send(Json{{"type", "request"}});
    const auto repeat_deadline = Clock::now() + 100ms;
    while (Clock::now() < repeat_deadline) {
        server.process();
        expect(!browser.take_message(), "repeated tracker request produced another offer");
        std::this_thread::sleep_for(5ms);
    }
}

void check_active_destruction() {
    lingmu::tracker::PeerConnection peer;
    auto server = std::make_unique<lingmu::tracker::TrackerSignalingServer>(peer);
    server->listen("127.0.0.1", 0);
    auto browser = std::make_unique<BrowserSocket>(
        "ws://127.0.0.1:" + std::to_string(server->port()));
    wait_until([&] { return server->has_browser(); },
               "tracker server did not accept the browser before destruction");

    server.reset();
    wait_until([&] { return browser->is_closed(); },
               "tracker destruction did not close signaling");
}

}  // namespace

int main() {
    try {
        check_signaling();
        check_active_destruction();
        std::cout << "Tracker signaling server integration passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Tracker signaling server integration failed: "
                  << error.what() << '\n';
        return 1;
    }
}
