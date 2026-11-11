#include "peer_connection.h"
#include "video_signaling_server.h"

#include <chrono>
#include <deque>
#include <exception>
#include <iostream>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <rtc/h264rtppacketizer.hpp>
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
        rtc::Description::Video media(
            "video", rtc::Description::Direction::RecvOnly);
        media.addH264Codec(
            96,
            "profile-level-id=42c01f;packetization-mode=1;level-asymmetry-allowed=1");
        track = peer.addTrack(media);
    }

    ~BrowserPeer() {
        peer.resetCallbacks();
    }

    static rtc::Configuration configuration() {
        rtc::Configuration config;
        config.disableAutoNegotiation = true;
        return config;
    }

    std::shared_ptr<rtc::Track> track;
    rtc::PeerConnection peer;
};

void check_signaling() {
    lingmu::video::PeerConnection video_peer;
    lingmu::video::SignalingServer server(video_peer);
    server.listen("127.0.0.1", 0);
    BrowserSocket browser("ws://127.0.0.1:" + std::to_string(server.port()));

    wait_until([&] { return server.has_browser(); },
               "video server did not accept the browser");
    browser.send_raw("{invalid JSON");
    browser.send(Json{{"type", 42}});
    browser.send(Json{{"type", "answer"}, {"sdp", " \t\r\n"}});
    browser.send(Json{{"type", "unsupported"}});
    const auto quiet_deadline = Clock::now() + 200ms;
    while (Clock::now() < quiet_deadline) {
        server.process();
        expect(!browser.take_message(), "invalid video signal started negotiation");
        std::this_thread::sleep_for(5ms);
    }
    std::optional<Json> offer_message;
    browser.send(Json{{"type", "request"}});
    wait_until([&] {
        server.process();
        offer_message = browser.take_message();
        return offer_message.has_value();
    }, "video request did not produce an offer");
    expect(offer_message->at("type") == "offer" &&
               offer_message->contains("sdp") &&
               offer_message->at("sdp").is_string(),
           "video offer must be sent as the payload itself");
    const auto offer = offer_message->at("sdp").get<std::string>();
    expect(offer.find("a=candidate:") != std::string::npos &&
           offer.find("a=sendonly") != std::string::npos,
           "video offer must contain complete ICE and a send-only media track");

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
        return video_peer.is_connected() &&
               browser_peer.peer.state() ==
                   rtc::PeerConnection::State::Connected;
    }, "real video and browser peers did not connect");

    browser.send(Json{{"type", "request"}});
    const auto repeat_deadline = Clock::now() + 100ms;
    while (Clock::now() < repeat_deadline) {
        server.process();
        expect(!browser.take_message(), "repeated video request produced another offer");
        std::this_thread::sleep_for(5ms);
    }
}

void check_active_destruction() {
    lingmu::video::PeerConnection peer;
    auto server = std::make_unique<lingmu::video::SignalingServer>(peer);
    server->listen("127.0.0.1", 0);
    auto browser = std::make_unique<BrowserSocket>(
        "ws://127.0.0.1:" + std::to_string(server->port()));
    wait_until([&] { return server->has_browser(); },
               "video server did not accept the browser before destruction");

    server.reset();
    wait_until([&] { return browser->is_closed(); },
               "video destruction did not close signaling");
}

}  // namespace

int main() {
    try {
        check_signaling();
        check_active_destruction();
        std::cout << "Video signaling server integration passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Video signaling server integration failed: "
                  << error.what() << '\n';
        return 1;
    }
}
