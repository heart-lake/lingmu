#include "peer_connection.h"
#include "video_signaling_client.h"

#include <chrono>
#include <deque>
#include <exception>
#include <iostream>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <rtc/peerconnection.hpp>
#include <rtc/websocketserver.hpp>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>

namespace {

using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

static_assert(std::is_abstract_v<lingmu::common::SignalingClient>);
static_assert(std::has_virtual_destructor_v<lingmu::common::SignalingClient>);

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

// 服务只收集客户端输出，测试主线程决定何时回复，避免回调操作被测对象。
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

Json signal(Json payload) {
    return Json{{"type", "signal"}, {"src", "browser"}, {"dest", "video"},
                {"payload", std::move(payload)}};
}

// 此实现只保存业务负载，用来检查公共连接层可以供另一种身份复用。
class PayloadClient final : public lingmu::common::SignalingClient {
public:
    PayloadClient() : SignalingClient("tracker") {}
    ~PayloadClient() override { disconnect(); }
    void process() override {}
    void send(const Json& payload) { send_signal("video", payload); }

    std::optional<std::pair<std::string, Json>> take_payload() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (payloads_.empty())
            return std::nullopt;
        auto payload = std::move(payloads_.front());
        payloads_.pop_front();
        return payload;
    }

private:
    void handle_payload(const std::string& src, const Json& payload) override {
        std::lock_guard<std::mutex> lock(mutex_);
        payloads_.emplace_back(src, payload);
    }

    std::mutex mutex_;
    std::deque<std::pair<std::string, Json>> payloads_;
};

void check_common_client() {
    SignalingServer server;
    auto implementation = std::make_unique<PayloadClient>();
    auto* payload_client = implementation.get();
    std::unique_ptr<lingmu::common::SignalingClient> client = std::move(implementation);
    bool rejected = false;
    try {
        payload_client->send(42);
    } catch (const std::logic_error&) {
        rejected = true;
    }
    expect(rejected, "sending before registration must fail");
    client->connect(server.url());
    std::optional<Json> message;
    wait_until([&] {
        message = server.take_message();
        return message.has_value();
    }, "tracker client did not send registration");
    expect(*message == Json{{"type", "register"}, {"role", "tracker"}},
           "base client did not use the derived client's role");
    wait_until([&] { return server.socket() != nullptr; }, "server did not retain tracker");
    const auto socket = server.socket();
    socket->send(Json{{"type", "registered"}, {"role", "tracker"}}.dump());
    wait_until([&] { return client->is_registered(); }, "tracker did not register");

    const Json payload = Json::array({42, "arbitrary", nullptr});
    payload_client->send(payload);
    wait_until([&] {
        message = server.take_message();
        return message.has_value();
    }, "tracker signal did not reach the server");
    expect(*message == Json{{"type", "signal"}, {"src", "tracker"},
                            {"dest", "video"}, {"payload", payload}},
           "base client changed the outbound envelope or payload");

    socket->send(Json{{"type", "signal"}, {"src", "video"}, {"dest", "browser"},
                      {"payload", "wrong destination"}}.dump());
    for (const auto& incoming : {Json(42), Json{{"custom", "value"}}})
        socket->send(Json{{"type", "signal"}, {"src", "video"}, {"dest", "tracker"},
                          {"payload", incoming}}.dump());
    for (const auto& expected : {Json(42), Json{{"custom", "value"}}}) {
        std::optional<std::pair<std::string, Json>> received;
        wait_until([&] {
            received = payload_client->take_payload();
            return received.has_value();
        }, "base client did not deliver the payload");
        expect(received->first == "video" && received->second == expected,
               "base client changed payloads or delivered a wrong destination");
    }
    expect(!payload_client->take_payload(), "base client delivered an extra payload");
    expect(socket->isOpen(), "tracker socket closed before client destruction");
    client.reset();
    wait_until([&] { return socket->isClosed(); }, "base destruction did not close its socket");
}

void check_signaling() {
    SignalingServer server;
    lingmu::video::PeerConnection video_peer;
    std::unique_ptr<lingmu::common::SignalingClient> client =
        std::make_unique<lingmu::video::VideoSignalingClient>(video_peer);
    expect(!client->is_registered(), "new client must not be registered");
    client->connect(server.url());

    std::optional<Json> registration;
    wait_until([&] {
        registration = server.take_message();
        return registration.has_value();
    }, "client did not send registration");
    expect(*registration == Json{{"type", "register"}, {"role", "video"}},
           "client sent an incorrect registration");
    wait_until([&] { return server.socket() != nullptr; }, "server did not retain its client");
    const auto socket = server.socket();
    expect(socket != nullptr, "server lost its client socket");

    socket->send(signal(Json{{"type", "request"}}).dump());
    socket->send(Json{{"type", "registered"}, {"role", "tracker"}}.dump());
    // 同一 WebSocket 保序；有效登记回复之前的请求必须被拒绝。
    socket->send(Json{{"type", "registered"}, {"role", "video"}}.dump());
    wait_until([&] { return client->is_registered(); }, "client did not register");

    socket->send(std::string("{invalid JSON"));
    socket->send(std::string("[]"));
    auto wrong_sender = signal(Json{{"type", "request"}});
    wrong_sender["src"] = "tracker";
    socket->send(wrong_sender.dump());
    socket->send(signal(Json{{"type", 42}}).dump());
    socket->send(signal(Json{{"type", "answer"}, {"sdp", " \t\r\n"}}).dump());
    socket->send(signal(Json{{"type", "unsupported"}}).dump());
    const auto quiet_deadline = Clock::now() + 200ms;
    while (Clock::now() < quiet_deadline) {
        client->process();
        expect(!server.take_message(), "invalid signal unexpectedly started negotiation");
        std::this_thread::sleep_for(5ms);
    }

    socket->send(signal(Json{{"type", "request"}}).dump());
    socket->send(signal(Json{{"type", "request"}}).dump());
    std::optional<Json> offer;
    wait_until([&] {
        client->process();
        offer = server.take_message();
        return offer.has_value();
    }, "request did not produce an offer");
    expect(offer->at("type") == "signal" && offer->at("src") == "video" &&
           offer->at("dest") == "browser" && offer->at("payload").at("type") == "offer",
           "offer envelope is incorrect");
    const auto offer_sdp = offer->at("payload").at("sdp").get<std::string>();
    expect(offer_sdp.find("a=candidate:") != std::string::npos,
           "offer must contain collected ICE candidates");
    expect(offer_sdp.find("a=sendonly") != std::string::npos,
           "video offer must send media");

    rtc::Configuration config;
    config.disableAutoNegotiation = true;
    rtc::PeerConnection browser(config);
    rtc::Description::Video media("video", rtc::Description::Direction::RecvOnly);
    media.addH264Codec(96,
        "profile-level-id=42c01f;packetization-mode=1;level-asymmetry-allowed=1");
    const auto track = browser.addTrack(media);
    browser.setRemoteDescription(rtc::Description(offer_sdp, rtc::Description::Type::Offer));
    browser.setLocalDescription(rtc::Description::Type::Answer);
    wait_until([&] {
        client->process();
        return browser.gatheringState() == rtc::PeerConnection::GatheringState::Complete;
    }, "browser ICE gathering did not complete");
    const auto answer = browser.localDescription();
    expect(answer.has_value(), "browser did not create an answer");
    socket->send(signal(Json{{"type", "answer"}, {"sdp", std::string(*answer)}}).dump());
    wait_until([&] {
        client->process();
        return video_peer.is_connected() &&
               browser.state() == rtc::PeerConnection::State::Connected;
    }, "real video and browser peers did not connect");

    socket->send(signal(Json{{"type", "request"}}).dump());
    const auto repeat_deadline = Clock::now() + 100ms;
    while (Clock::now() < repeat_deadline) {
        client->process();
        expect(!server.take_message(), "repeated request produced another offer");
        std::this_thread::sleep_for(5ms);
    }
    socket->close();
    wait_until([&] { return !client->is_registered(); },
               "closed signaling socket remained registered");
    expect(video_peer.is_connected(), "signaling close disconnected the video peer");
    client.reset();
    expect(video_peer.is_connected(), "client destruction disconnected the video peer");
}

}  // namespace

int main() {
    try {
        check_common_client();
        check_signaling();
        std::cout << "Video signaling client integration passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Video signaling client integration failed: " << error.what() << '\n';
        return 1;
    }
}
