#include "auto_control_strategy.h"
#include "config.h"
#include "control_context.h"
#include "dds_detection_subscriber.h"
#include "gimbal.h"
#include "peer_connection.h"
#include "signaling_server.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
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
#include <unistd.h>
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
void wait_until(Predicate predicate, const char* message,
                const std::function<void()>& pump = {}) {
    const auto deadline = Clock::now() + 8s;
    for (;;) {
        if (pump)
            pump();
        if (predicate())
            return;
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
            channel->onMessage([this](rtc::message_variant data) {
                std::lock_guard<std::mutex> lock(mutex_);
                try {
                    messages_.push_back(Json::parse(std::get<std::string>(data)));
                } catch (...) {
                    callback_error_ = std::current_exception();
                }
            });
            std::lock_guard<std::mutex> lock(mutex_);
            channel_ = std::move(channel);
        });
    }

    ~BrowserPeer() {
        peer.resetCallbacks();
        const auto data_channel = channel();
        if (data_channel)
            data_channel->resetCallbacks();
    }

    std::shared_ptr<rtc::DataChannel> channel() {
        std::lock_guard<std::mutex> lock(mutex_);
        return channel_;
    }

    std::optional<Json> take_message(const std::string& type) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (callback_error_)
            std::rethrow_exception(callback_error_);
        const auto found = std::find_if(messages_.begin(), messages_.end(),
                                       [&](const Json& message) {
                                           return message.at("type") == type;
                                       });
        if (found == messages_.end())
            return std::nullopt;
        auto message = std::move(*found);
        messages_.erase(found);
        return message;
    }

private:
    static rtc::Configuration configuration() {
        rtc::Configuration config;
        config.disableAutoNegotiation = true;
        return config;
    }

    std::mutex mutex_;
    std::shared_ptr<rtc::DataChannel> channel_;
    std::deque<Json> messages_;
    std::exception_ptr callback_error_;

public:
    rtc::PeerConnection peer;
};

class RecordingListener final : public lingmu::controller::PeerConnection::Listener {
public:
    explicit RecordingListener(lingmu::controller::PeerConnection& peer) : peer_(peer) {
        peer_.register_listener(*this);
    }

    ~RecordingListener() override {
        peer_.unregister_listener(*this);
    }

    void on_peer_offer(const std::string&) override {
        offers.fetch_add(1);
    }

    void on_control_channel_open() override {
        opens.fetch_add(1);
    }

    void on_control_channel_closed() override {
        closes.fetch_add(1);
    }

    void on_control_message(const std::string& text) override {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            last_message_ = text;
        }
        messages.fetch_add(1);
    }

    Json last_message() {
        const std::lock_guard<std::mutex> lock(mutex_);
        return Json::parse(last_message_);
    }

    std::atomic_uint offers{0};
    std::atomic_uint opens{0};
    std::atomic_uint closes{0};
    std::atomic_uint messages{0};

private:
    lingmu::controller::PeerConnection& peer_;
    std::mutex mutex_;
    std::string last_message_;
};

lingmu::controller::Gimbal& test_gimbal() {
    // 不接触物理串口；本测试只验证 Context 的网络接收与回传。
    return lingmu::controller::Gimbal::instance({
        "/tmp/lingmu-controller-test-no-device-" + std::to_string(::getpid()),
        115200, 300000, 1000000});
}

class TemporaryConfiguration {
public:
    TemporaryConfiguration() {
        auto name = (std::filesystem::temp_directory_path() /
                     "lingmu_controller_network_parameters_XXXXXX").string();
        const auto directory = ::mkdtemp(name.data());
        if (!directory)
            throw std::runtime_error("cannot create temporary parameter directory");
        directory_ = directory;
        path = directory_ / "edge.json";
        const Json document{
            {"video", {{"preserved", "video settings"}}},
            {"detector", {{"preserved", "detector settings"}}},
            {"controller", {
                {"parameter_version", 1},
                {"signaling_bind_address", "127.0.0.1"},
                {"signaling_port", 18082},
                {"control_period_ms", 20},
                {"detection_timeout_ms", 200},
                {"manual_timeout_ms", 100},
                {"pan", {{"kp", 0.4}, {"deadzone_pixels", 5.0},
                         {"max_speed_deg_s", 60.0}}},
                {"tilt", {{"kp", -0.2}, {"deadzone_pixels", 5.0},
                          {"max_speed_deg_s", 20.0}}},
                {"gimbal", {
                    {"device", "/tmp/lingmu-controller-test-no-device-" +
                                   std::to_string(::getpid())},
                    {"baud_rate", 115200},
                    {"heart_timeout_ms", 300},
                    {"reconnect_interval_ms", 1000}}}}}};
        std::ofstream output(path);
        output << document.dump(2) << '\n';
        expect(bool(output), "cannot write temporary parameter configuration");
    }

    ~TemporaryConfiguration() {
        std::error_code error;
        std::filesystem::remove_all(directory_, error);
    }

    std::filesystem::path path;

private:
    std::filesystem::path directory_;
};

void connect_browser(BrowserSocket& browser, BrowserPeer& browser_peer,
                     lingmu::controller::PeerConnection& controller_peer,
                     const std::function<void()>& pump) {
    browser.send(Json{{"type", "request"}});
    std::optional<Json> message;
    wait_until([&] {
        message = browser.take_message();
        return message.has_value();
    }, "parameter browser did not receive an offer", pump);
    expect(message->at("type") == "offer", "parameter browser received no offer");
    browser_peer.peer.setRemoteDescription(
        rtc::Description(message->at("sdp").get<std::string>(),
                         rtc::Description::Type::Offer));
    browser_peer.peer.setLocalDescription(rtc::Description::Type::Answer);
    wait_until([&] {
        return browser_peer.peer.gatheringState() ==
               rtc::PeerConnection::GatheringState::Complete;
    }, "parameter browser ICE gathering did not complete");
    const auto answer = browser_peer.peer.localDescription();
    expect(answer.has_value(), "parameter browser did not generate an answer");
    browser.send(Json{{"type", "answer"}, {"sdp", std::string(*answer)}});
    wait_until([&] {
        const auto channel = browser_peer.channel();
        return controller_peer.is_connected() && controller_peer.is_channel_open() &&
               channel && channel->isOpen();
    }, "parameter browser did not open the control channel", pump);
}

Json wait_for_parameters(BrowserPeer& browser_peer,
                         const std::function<void()>& pump) {
    std::optional<Json> message;
    wait_until([&] {
        message = browser_peer.take_message("parameters");
        return message.has_value();
    }, "browser did not receive the parameter result", pump);
    return *message;
}

void check_online_parameters() {
    TemporaryConfiguration temporary;
    const auto initial_config = lingmu::controller::Config::load(temporary.path);
    lingmu::common::SignalingServer server;
    lingmu::controller::PeerConnection controller_peer;
    lingmu::controller::DDSDetectionSubscriber subscriber;
    lingmu::controller::ControlContext context{test_gimbal(), server, controller_peer,
                                              subscriber};
    context.configure_parameters(initial_config, temporary.path);
    context.set_strategy(std::make_unique<lingmu::controller::AutoControlStrategy>());
    context.start();
    const auto pump = [&] { context.consume_message(); };
    server.listen("127.0.0.1", 0);
    BrowserSocket browser("ws://127.0.0.1:" + std::to_string(server.port()));
    BrowserPeer browser_peer;
    connect_browser(browser, browser_peer, controller_peer, pump);
    const auto channel = browser_peer.channel();

    const auto opened = wait_for_parameters(browser_peer, pump);
    expect(opened.at("ok") == true && opened.at("request_id").is_null() &&
               opened.at("protocol_version") == 1 && opened.at("version") == 1 &&
               opened.at("parameters").at("pan").at("kp") == 0.4 &&
               opened.at("parameters").at("tilt").at("kp") == -0.2 &&
               opened.at("limits").is_object(),
           "opening the channel did not send confirmed parameters and limits");

    channel->send(Json{{"type", "get_parameters"}, {"protocol_version", 1},
                       {"request_id", "get-1"}}.dump());
    const auto read = wait_for_parameters(browser_peer, pump);
    expect(read.at("request_id") == "get-1" && read.at("ok") == true &&
               read.at("version") == 1 &&
               read.at("parameters") == opened.at("parameters"),
           "parameter read lost its request ID or changed the confirmed values");

    const Json changed{
        {"pan", {{"kp", 0.85}, {"deadzone_pixels", 7.0},
                 {"max_speed_deg_s", 45.0}}},
        {"tilt", {{"kp", -0.35}, {"deadzone_pixels", 9.0},
                  {"max_speed_deg_s", 19.0}}}};
    Json write{{"type", "set_parameters"}, {"protocol_version", 1},
               {"request_id", "set-1"}, {"version", 1}, {"parameters", changed}};
    channel->send(write.dump());
    const auto applied = wait_for_parameters(browser_peer, pump);
    expect(applied.at("ok") == true && applied.at("request_id") == "set-1" &&
               applied.at("version") == 2 && applied.at("parameters") == changed,
           "parameter write did not confirm the complete new parameter group");
    const auto live = context.parameter_snapshot();
    const auto reloaded = lingmu::controller::Config::load(temporary.path);
    expect(live.at("parameters") == changed && live.at("version") == 2 &&
               reloaded.parameter_version == 2 &&
               reloaded.parameters.pan_control.kp == 0.85 &&
               reloaded.parameters.tilt_control.kp == -0.35 &&
               reloaded.parameters.pan_control.deadzone_pixels == 7.0 &&
               reloaded.parameters.tilt_control.deadzone_pixels == 9.0 &&
               reloaded.parameters.pan_control.max_speed_deg_s == 45.0 &&
               reloaded.parameters.tilt_control.max_speed_deg_s == 19.0,
           "successful write was acknowledged before its live and saved values agreed");

    const auto reject = [&](Json request, const char* request_id,
                            const char* error) {
        request["request_id"] = request_id;
        channel->send(request.dump());
        const auto response = wait_for_parameters(browser_peer, pump);
        expect(response.at("request_id") == request_id && response.at("ok") == false &&
                   response.at("error") == error && response.at("version") == 2 &&
                   response.at("parameters") == changed,
               "rejected parameter write changed state or lost its result correlation");
        expect(lingmu::controller::Config::load(temporary.path).parameter_version == 2,
               "rejected parameter write advanced the saved revision");
    };
    reject(write, "stale-version", "version_conflict");
    write["version"] = 2;
    auto invalid = write;
    invalid["parameters"]["pan"]["kp"] = 101;
    reject(invalid, "invalid-kp", "invalid_parameters");
    invalid = write;
    invalid["parameters"]["tilt"]["max_speed_deg_s"] = 87.90;
    reject(invalid, "invalid-speed", "invalid_parameters");
    invalid = write;
    invalid["parameters"]["tilt"].erase("deadzone_pixels");
    reject(invalid, "incomplete-group", "invalid_parameters");
    invalid = write;
    invalid["version"] = 2.0;
    reject(invalid, "fractional-version", "invalid_parameters");
    invalid["version"] = true;
    reject(invalid, "boolean-version", "invalid_parameters");

    auto next = changed;
    next["pan"]["kp"] = 0.95;
    next["tilt"]["kp"] = -0.45;
    write["request_id"] = "set-after-rejection";
    write["parameters"] = next;
    channel->send(write.dump());
    const auto recovered = wait_for_parameters(browser_peer, pump);
    expect(recovered.at("request_id") == "set-after-rejection" &&
               recovered.at("ok") == true && recovered.at("version") == 3 &&
               recovered.at("parameters") == next &&
               context.parameter_snapshot().at("parameters") == next,
           "a rejected write prevented the next valid parameter transaction");
    const auto confirmed_config = lingmu::controller::Config::load(temporary.path);
    expect(confirmed_config.parameter_version == 3 &&
               confirmed_config.parameters.pan_control.kp == 0.95 &&
               confirmed_config.parameters.tilt_control.kp == -0.45,
           "the recovered transaction was not persisted");

    // 重连事件只同步最后确认值，不能重放浏览器此前的写请求。
    context.on_control_channel_open();
    const auto reopened = wait_for_parameters(browser_peer, pump);
    expect(reopened.at("request_id").is_null() && reopened.at("version") == 3 &&
               reopened.at("parameters") == next &&
               lingmu::controller::Config::load(temporary.path).parameter_version == 3,
           "channel reopening replayed a parameter write instead of reading confirmed state");
    context.stop();

    const auto missing_path = temporary.path.parent_path() / "missing" / "edge.json";
    context.configure_parameters(confirmed_config, missing_path);
    context.start();
    write["request_id"] = "save-failed";
    write["version"] = 3;
    channel->send(write.dump());
    const auto failed_save = wait_for_parameters(browser_peer, pump);
    expect(failed_save.at("request_id") == "save-failed" &&
               failed_save.at("ok") == false &&
               failed_save.at("error") == "save_failed" &&
               failed_save.at("version") == 3 &&
               failed_save.at("parameters") == next &&
               !std::filesystem::exists(missing_path) &&
               lingmu::controller::Config::load(temporary.path).parameter_version == 3,
           "a save failure was acknowledged as success or changed confirmed parameters");
    context.stop();
}

void check_signaling() {
    lingmu::common::SignalingServer server;
    lingmu::controller::PeerConnection controller_peer;
    lingmu::controller::DDSDetectionSubscriber subscriber;
    lingmu::controller::ControlContext context{test_gimbal(), server, controller_peer,
                                           subscriber};
    RecordingListener observer{controller_peer};
    controller_peer.register_listener(observer);
    const auto pump = [&] { context.consume_message(); };
    server.listen("127.0.0.1", 0);
    BrowserSocket browser("ws://127.0.0.1:" + std::to_string(server.port()));

    wait_until([&] { return server.has_browser(); },
               "controller server did not accept the browser");
    browser.send_raw("{invalid JSON");
    browser.send(Json::array({42}));
    browser.send(Json{{"type", 42}});
    browser.send(Json{{"type", "offer"}, {"sdp", " \t\r\n"}});
    browser.send(Json{{"type", "answer"}, {"sdp", " \t\r\n"}});
    browser.send(Json{{"type", "unsupported"}});
    const auto quiet_deadline = Clock::now() + 200ms;
    while (Clock::now() < quiet_deadline) {
        pump();
        expect(!browser.take_message(), "invalid controller signal started negotiation");
        std::this_thread::sleep_for(5ms);
    }

    browser.send(Json{{"type", "request"}});
    browser.send(Json{{"type", "request"}});
    std::optional<Json> message;
    wait_until([&] {
        message = browser.take_message();
        return message.has_value();
    }, "controller request did not produce an offer", pump);
    expect(message->at("type") == "offer" &&
               message->contains("sdp") &&
               message->at("sdp").is_string(),
           "controller offer must be sent as the payload itself");
    const auto offer = message->at("sdp").get<std::string>();
    expect(offer.find("a=candidate:") != std::string::npos &&
           offer.find("m=application ") != std::string::npos &&
           offer.find("m=video ") == std::string::npos,
           "controller offer must contain complete ICE and a separate data connection");

    BrowserPeer browser_peer;
    browser_peer.peer.setRemoteDescription(
        rtc::Description(offer, rtc::Description::Type::Offer));
    browser_peer.peer.setLocalDescription(
        rtc::Description::Type::Answer);
    wait_until([&] {
        return browser_peer.peer.gatheringState() ==
               rtc::PeerConnection::GatheringState::Complete;
    }, "browser ICE gathering did not complete");
    const auto answer = browser_peer.peer.localDescription();
    expect(answer.has_value(), "browser did not generate an answer");
    browser.send(Json{{"type", "answer"}, {"sdp", std::string(*answer)}});
    wait_until([&] {
        const auto channel = browser_peer.channel();
        return controller_peer.is_connected() && controller_peer.is_channel_open() &&
               browser_peer.peer.state() == rtc::PeerConnection::State::Connected &&
               channel && channel->isOpen();
    }, "controller peer and control channel did not connect", pump);

    const auto channel = browser_peer.channel();
    const auto reliability = channel->reliability();
    expect(channel->label() == "control" && !reliability.unordered &&
           !reliability.maxPacketLifeTime && !reliability.maxRetransmits,
           "control channel must be reliable and ordered");

    std::optional<Json> status;
    wait_until([&] {
        status = browser_peer.take_message("status");
        return status.has_value();
    }, "channel opening did not report the Context snapshot", pump);
    expect(status->at("mode") == "AUTO" && !status->at("gimbal_ready"),
           "channel snapshot did not reflect Context state");
    wait_until([&] { return observer.offers.load() == 1 && observer.opens.load() == 1; },
               "PeerConnection did not notify a second listener exactly once", pump);

    channel->send(Json{{"type", "mode"}, {"mode", "manual"}}.dump());
    std::optional<lingmu::controller::ControlCommand> command;
    wait_until([&] {
        command = context.commands.take();
        return command.has_value();
    }, "mode message did not reach the Context command buffer", pump);
    expect(command->type == lingmu::controller::ControlCommandType::SetMode &&
               command->mode == lingmu::controller::ControlStrategy::Mode::Manual,
           "mode message was not decoded correctly");
    wait_until([&] { return observer.messages.load() == 1; },
               "a second peer listener did not receive the control message", pump);
    expect(observer.last_message().at("type") == "mode",
           "peer listener did not receive the original control text");
    controller_peer.unregister_listener(observer);
    // 协商完成后注册新观察者；注销旧观察者不能影响 Context 或新观察者。
    RecordingListener runtime_observer{controller_peer};
    // 模拟主线程已应用模式，后续验证回传及断线清理，无需驱动电机。
    context.status.mode.store(lingmu::controller::ControlStrategy::Mode::Manual);
    channel->send(Json{{"type", "manual"}, {"pan_deg_s", 12.5},
                       {"tilt_deg_s", -3.0}}.dump());
    wait_until([&] { return context.manual_inputs.latest().has_value(); },
               "manual message did not reach the input buffer", pump);
    expect(context.manual_inputs.latest()->pan_deg_s == 12.5 &&
               context.manual_inputs.latest()->tilt_deg_s == -3.0,
           "manual velocity changed while buffering");
    channel->send(Json{{"type", "stop"}}.dump());
    wait_until([&] {
        command = context.commands.take();
        return command.has_value();
    }, "stop message did not reach the command buffer", pump);
    expect(command->type == lingmu::controller::ControlCommandType::Stop,
           "stop message became a different command");
    wait_until([&] { return runtime_observer.messages.load() == 2; },
               "a listener registered after negotiation missed manual or stop", pump);
    expect(runtime_observer.last_message().at("type") == "stop" &&
               observer.messages.load() == 1,
           "unregistering one listener affected other peer listeners");

    context.stop_active.store(true);
    context.status.pan_deg_s.store(1.25);
    context.report_status();
    wait_until([&] {
        status = browser_peer.take_message("status");
        return status.has_value();
    }, "Context report_status did not reach the browser", pump);
    expect(status->at("mode") == "MANUAL" && status->at("stop_active") == true &&
               status->at("pan_deg_s") == 1.25,
           "Context report_status sent an incorrect snapshot");

    lingmu::DetectionResult detection;
    detection.frame_id(42);
    detection.capture_timestamp_us(1234);
    detection.image_width(640);
    detection.image_height(480);
    detection.target("person");
    context.on_detection(detection);
    std::optional<Json> detection_message;
    wait_until([&] {
        detection_message = browser_peer.take_message("detection");
        return detection_message.has_value();
    }, "Listener detection did not reach the browser", pump);
    expect(detection_message->at("frame_id") == 42 &&
               context.detections.latest()->frame_id() == 42,
           "detection forwarding consumed or changed the control buffer");

    browser.send(Json{{"type", "request"}});
    const auto repeat_deadline = Clock::now() + 100ms;
    while (Clock::now() < repeat_deadline) {
        pump();
        expect(!browser.take_message(), "repeated controller request produced another offer");
        std::this_thread::sleep_for(5ms);
    }

    context.stop_active.store(false);
    channel->close();
    wait_until([&] {
        return context.stop_active.load() && !context.manual_inputs.latest();
    }, "control channel close did not clear manual input and stop", pump);
    wait_until([&] { return runtime_observer.closes.load() == 1; },
               "channel close was not sent to the remaining peer listener", pump);
    expect(observer.closes.load() == 0 && observer.messages.load() == 1,
           "an unregistered peer listener received later events");
}

void check_active_destruction() {
    auto server = std::make_unique<lingmu::common::SignalingServer>();
    lingmu::controller::PeerConnection peer;
    lingmu::controller::DDSDetectionSubscriber subscriber;
    auto context = std::make_unique<lingmu::controller::ControlContext>(
        test_gimbal(), *server, peer, subscriber);
    server->listen("127.0.0.1", 0);
    auto browser = std::make_unique<BrowserSocket>(
        "ws://127.0.0.1:" + std::to_string(server->port()));
    wait_until([&] { return server->has_browser(); },
               "controller server did not accept the browser before destruction");

    context.reset();
    browser->send(Json{{"type", "request"}});
    std::atomic_bool drained{false};
    server->post([&] { drained.store(true); });
    wait_until([&] { return drained.load(); },
               "signaling loop stopped after Context detached");
    server.reset();
    wait_until([&] { return browser->is_closed(); },
               "controller destruction did not close signaling");
}

}  // namespace

int main() {
    try {
        const auto configuration =
            "<CycloneDDS><Domain><Discovery><Tag>lingmu-controller-signaling-test-" +
            std::to_string(::getpid()) + "</Tag></Discovery></Domain></CycloneDDS>";
        expect(::setenv("CYCLONEDDS_URI", configuration.c_str(), 1) == 0,
               "isolate signaling test DDS participants");
        struct Shutdown {
            ~Shutdown() { test_gimbal().shutdown(); }
        } shutdown;
        check_signaling();
        check_online_parameters();
        check_active_destruction();
        std::cout << "Controller signaling server integration passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Controller signaling server integration failed: "
                  << error.what() << '\n';
        return 1;
    }
}
