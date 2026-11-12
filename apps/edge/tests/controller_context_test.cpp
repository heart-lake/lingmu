#include "control_context.h"
#include "dds_detection_subscriber.h"
#include "gimbal.h"
#include "peer_connection.h"
#include "signaling_server.h"

#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <unistd.h>
#include <utility>

namespace {

using namespace std::chrono_literals;
using lingmu::controller::ControlCommandType;
using lingmu::controller::ControlContext;
using lingmu::controller::Gimbal;
using Mode = lingmu::controller::ControlStrategy::Mode;
using lingmu::controller::PeerMessage;

void expect(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

std::int64_t now_us() {
    return lingmu::controller::to_microseconds(lingmu::controller::monotonic_time());
}

lingmu::controller::GimbalConfig missing_device_config() {
    const auto path = "/tmp/lingmu-controller-context-no-uart-" +
        std::to_string(::getpid());
    expect(::access(path.c_str(), F_OK) != 0,
           "context test requires a nonexistent UART path");
    return {path, 115200, 300000, 100000};
}

struct Fixture {
    Gimbal& gimbal;
    lingmu::common::SignalingServer signaling;
    lingmu::controller::PeerConnection peer;
    lingmu::controller::DDSDetectionSubscriber subscriber;
    ControlContext context;

    Fixture()
        : gimbal(Gimbal::instance(missing_device_config())),
          context(gimbal, signaling, peer, subscriber) {}

    ~Fixture() {
        gimbal.shutdown();
    }

    void reset() {
        context.peer_messages.clear();
        context.signaling_messages.clear();
        context.commands.clear();
        context.manual_inputs.clear();
        context.stop_active.store(false);
        context.status.mode.store(Mode::Auto);
    }
};

void check_mode_and_stop_order(Fixture& fixture) {
    fixture.reset();
    auto& context = fixture.context;
    context.on_control_message(R"({"type":"mode","mode":"auto"})");
    context.on_control_message(R"({"type":"stop"})");
    expect(!context.commands.take(),
           "Listener parsed mode/stop before the main thread consumed them");
    context.consume_message();
    auto command = context.commands.take();
    expect(command && command->type == ControlCommandType::Stop,
           "mode followed by stop did not retain the stop command");
    expect(!context.commands.take(),
           "an old mode remained after a newer stop and would resume control");

    fixture.reset();
    context.on_control_message(R"({"type":"stop"})");
    context.on_control_message(R"({"type":"mode","mode":"manual"})");
    context.consume_message();
    command = context.commands.take();
    expect(command && command->type == ControlCommandType::Stop,
           "stop followed by a new mode lost its stop command");
    command = context.commands.take();
    expect(command && command->type == ControlCommandType::SetMode &&
               command->mode == Mode::Manual,
           "a newer explicit mode request did not follow the stop");
    expect(!context.commands.take(),
           "mode/stop ordering produced an extra command");
}

void check_peer_receive_overflow(Fixture& fixture) {
    fixture.reset();
    auto& context = fixture.context;
    context.manual_inputs.submit(5, 6, now_us());
    context.commands.request_mode(Mode::Auto);

    // 旧模式与手动输入占满缓冲，第 65 条停止消息无法入队。
    for (std::size_t index = 0; index < 64; ++index) {
        if (index % 16 == 0)
            context.on_control_message(R"({"type":"mode","mode":"auto"})");
        else
            context.on_control_message(
                R"({"type":"manual","pan_deg_s":20,"tilt_deg_s":-10})");
    }
    expect(!context.stop_active.load(),
           "the peer receive queue overflowed before its documented capacity");
    context.on_control_message(R"({"type":"stop"})");
    expect(context.stop_active.load(),
           "peer receive overflow did not immediately request a stop");

    context.consume_message();
    expect(context.stop_active.load(),
           "old queued control messages cleared the overflow stop");
    expect(!context.manual_inputs.latest(),
           "peer overflow retained a manual input that could be replayed");
    expect(!context.peer_messages.take(),
           "peer overflow left old control messages in the receive buffer");
    const auto command = context.commands.take();
    expect(command && command->type == ControlCommandType::Stop,
           "peer overflow did not leave a stop for the main thread");
    expect(!context.commands.take(),
           "peer overflow left an old mode capable of overriding the stop");

    context.consume_message();
    expect(context.stop_active.load() && !context.manual_inputs.latest() &&
               !context.commands.take(),
           "a later receive cycle replayed pre-overflow control state");
}

void check_control_buffer_and_receive_time(Fixture& fixture) {
    fixture.reset();
    auto& context = fixture.context;
    const std::string text =
        R"({"type":"manual","pan_deg_s":12,"tilt_deg_s":-3})";
    context.stop_active.store(true);
    const auto before = now_us();
    context.on_control_message(text);
    const auto after = now_us();
    expect(context.stop_active.load() && !context.manual_inputs.latest(),
           "control Listener parsed manual input before buffering it");

    auto queued = context.peer_messages.take();
    expect(queued && queued->type == PeerMessage::Type::Control &&
               queued->text == text,
           "control Listener did not buffer the original text");
    const auto received_us = queued->received_us;
    expect(received_us >= before && received_us <= after,
           "control Listener did not timestamp the original receive event");
    expect(context.peer_messages.publish(std::move(*queued)),
           "could not restore the buffered control message");
    std::this_thread::sleep_for(25ms);
    const auto consumed_us = now_us();
    context.consume_message();

    const auto input = context.manual_inputs.latest();
    expect(input && input->pan_deg_s == 12 && input->tilt_deg_s == -3 &&
               !context.stop_active.load(),
           "main-thread consumption did not apply the buffered manual input");
    expect(input->received_us == received_us && input->received_us < consumed_us,
           "consuming delayed control input refreshed its original receive time");
}

lingmu::DetectionResult detection(std::uint64_t frame_id) {
    lingmu::DetectionResult result;
    result.frame_id(frame_id);
    result.capture_timestamp_us(now_us());
    result.image_width(640);
    result.image_height(480);
    result.target("person");
    return result;
}

void check_detection_forwarding_retains_latest(Fixture& fixture) {
    fixture.reset();
    auto& context = fixture.context;
    const auto received = context.status.detections_received.load();
    context.on_detection(detection(101));
    context.on_detection(detection(102));
    expect(context.status.detections_received.load() == received + 2,
           "detection Listener did not count received messages");
    const auto before = context.detections.latest();
    expect(before && before->frame_id() == 102,
           "detection buffer did not retain the latest received frame");

    context.consume_message();
    expect(!context.detections.take_pending(),
           "detection forwarding did not consume its pending notification");
    const auto after = context.detections.latest();
    expect(after && after->frame_id() == 102,
           "detection forwarding consumed the frame needed by AUTO control");

    context.on_detection(detection(103));
    const auto pending = context.detections.take_pending();
    expect(pending && pending->frame_id() == 103,
           "a newer detection was not available to the forwarding consumer");
    expect(!context.detections.take_pending(),
           "detection forwarding repeated an already consumed notification");
    const auto latest = context.detections.latest();
    expect(latest && latest->frame_id() == 103,
           "taking a pending detection removed the latest control frame");
}

}  // namespace

int main() {
    try {
        const auto configuration =
            "<CycloneDDS><Domain><Discovery><Tag>lingmu-controller-context-test-" +
            std::to_string(::getpid()) + "</Tag></Discovery></Domain></CycloneDDS>";
        expect(::setenv("CYCLONEDDS_URI", configuration.c_str(), 1) == 0,
               "isolate context test DDS discovery");
        Fixture fixture;
        check_mode_and_stop_order(fixture);
        check_peer_receive_overflow(fixture);
        check_control_buffer_and_receive_time(fixture);
        check_detection_forwarding_retains_latest(fixture);
        spdlog::info("controller context: receive buffer and stop regressions passed");
        return 0;
    } catch (const std::exception& error) {
        spdlog::error("controller context: {}", error.what());
        return 1;
    }
}
