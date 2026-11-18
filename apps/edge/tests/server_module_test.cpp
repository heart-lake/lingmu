#include "manual_control_command.h"
#include "network_events.h"
#include "peer_connection.h"
#include "rtcp_reporter.h"
#include "connection_signaling_server.h"
#include "runtime.h"
#include <chrono>
#include <deque>
#include <iostream>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <rtc/h264rtppacketizer.hpp>
#include <stdexcept>
#include <thread>

namespace lingmu {

using namespace std::chrono_literals;

void check_server(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

template<typename Predicate>
void network_wait(Predicate predicate, NetworkEvents& events, const char* reason) {
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (!predicate()) {
        events.dispatch();
        if (std::chrono::steady_clock::now() > deadline)
            throw std::runtime_error(reason);
        std::this_thread::sleep_for(1ms);
    }
    events.dispatch();
}

struct BrowserNetworkState {
    std::mutex mutex;
    std::deque<std::string> signals;
    std::deque<std::string> performance_messages;
    std::map<std::string, std::shared_ptr<rtc::DataChannel>> channels;
    std::map<std::string, std::deque<rtc::binary>> messages;
    std::shared_ptr<rtc::Track> track;
    std::vector<rtc::binary> media;
    std::size_t control_messages = 0;
};

class BrowserNetwork final {
public:
    BrowserNetwork() : state(std::make_shared<BrowserNetworkState>()) {
        rtc::Configuration configuration;
        configuration.disableAutoNegotiation = true;
        peer = std::make_unique<rtc::PeerConnection>(configuration);
        socket.onMessage([state = state](rtc::message_variant value) {
            const std::lock_guard<std::mutex> lock(state->mutex);
            state->signals.push_back(std::get<std::string>(std::move(value)));
        });
        peer->onDataChannel([state = state](std::shared_ptr<rtc::DataChannel> channel) {
            const auto name = channel->label();
            channel->onMessage([state, name](rtc::message_variant value) {
                const std::lock_guard<std::mutex> lock(state->mutex);
                if (name == "control")
                    ++state->control_messages;
                else if (name == "性能监控")
                    state->performance_messages.push_back(std::get<std::string>(std::move(value)));
                else
                    state->messages[name].push_back(std::get<rtc::binary>(std::move(value)));
            });
            const std::lock_guard<std::mutex> lock(state->mutex);
            state->channels[name] = std::move(channel);
        });
        peer->onTrack([state = state](std::shared_ptr<rtc::Track> track) {
            track->onMessage([state](rtc::message_variant value) {
                const std::lock_guard<std::mutex> lock(state->mutex);
                state->media.push_back(std::get<rtc::binary>(std::move(value)));
            });
            const std::lock_guard<std::mutex> lock(state->mutex);
            state->track = std::move(track);
        });
    }
    ~BrowserNetwork() {
        socket.resetCallbacks();
        peer->resetCallbacks();
        {
            const std::lock_guard<std::mutex> lock(state->mutex);
            for (const auto& entry : state->channels)
                entry.second->resetCallbacks();
            if (state->track)
                state->track->resetCallbacks();
        }
        socket.close();
        peer->close();
    }
    std::shared_ptr<rtc::DataChannel> channel(const std::string& name) {
        const std::lock_guard<std::mutex> lock(state->mutex);
        const auto found = state->channels.find(name);
        return found == state->channels.end() ? nullptr : found->second;
    }
    std::optional<std::string> take_performance() {
        const std::lock_guard<std::mutex> lock(state->mutex);
        if (state->performance_messages.empty())
            return std::nullopt;
        auto value = std::move(state->performance_messages.front());
        state->performance_messages.pop_front();
        return value;
    }
    std::optional<rtc::binary> take_timing() {
        const std::lock_guard<std::mutex> lock(state->mutex);
        auto& messages = state->messages["time_sync"];
        if (messages.empty())
            return std::nullopt;
        auto value = std::move(messages.front());
        messages.pop_front();
        return value;
    }
    std::size_t received_sequence(std::uint16_t sequence) {
        const std::lock_guard<std::mutex> lock(state->mutex);
        std::size_t count = 0;
        for (const auto& packet : state->media)
            if (packet.size() >= 12 && (std::to_integer<unsigned>(packet[1]) & 127) == 96 &&
                rtp_sequence(packet) == sequence)
                ++count;
        return count;
    }
    std::shared_ptr<BrowserNetworkState> state;
    rtc::WebSocket socket;
    std::unique_ptr<rtc::PeerConnection> peer;
};

RtpPacket server_test_packet(std::uint16_t sequence, std::uint64_t frame_id,
                              bool keyframe, bool start, bool end) {
    rtc::binary data(16, std::byte{0});
    data[0] = std::byte{0x80};
    data[1] = std::byte(end ? 0xe0 : 0x60);
    write_network_integer(data, 2, sequence, 2);
    write_network_integer(data, 4, frame_id * 3000, 4);
    write_network_integer(data, 8, kVideoSsrc, 4);
    data[12] = std::byte{0x65};
    return RtpPacket{std::move(data), frame_id, 1000000, keyframe, start, end};
}

void test_large_keyframe_handoff(PeerConnection& peer, BrowserNetwork& browser,
                                  NetworkEvents& events, const RtpTimeline& timeline) {
    rtc::binary encoded;
    for (const auto value : {0, 0, 0, 1, 0x67, 0x42, 0xc0, 0x1f, 0x55,
                            0, 0, 0, 1, 0x68, 0x55, 0x55, 0, 0, 0, 1, 0x65})
        encoded.push_back(std::byte(value));
    encoded.insert(encoded.end(), 50000, std::byte{0x55});
    auto configuration = std::make_shared<rtc::RtpPacketizationConfig>(
        kVideoSsrc, kVideoCname, kVideoPayloadType, kVideoClockRate);
    constexpr std::uint16_t first_sequence = 8;
    configuration->sequenceNumber = first_sequence;
    configuration->timestamp = 15000;
    rtc::H264RtpPacketizer packetizer(rtc::NalUnit::Separator::StartSequence, configuration);
    rtc::message_vector messages{rtc::make_message(encoded.begin(), encoded.end())};
    packetizer.outgoing(messages, [](rtc::message_ptr) {
        throw std::runtime_error("test packetizer unexpectedly produced RTCP");
    });
    check_server(messages.size() > 16 && messages.size() < RtpPacketBuffer::capacity,
                 "large keyframe must exceed the old 16-packet capacity");

    // 先发布完整突发，再运行消费者，覆盖消费者短暂停顿时关键帧被截断的问题。
    RtpPacketBuffer packets;
    for (std::size_t i = 0; i < messages.size(); ++i) {
        RtpPacket packet{std::move(static_cast<rtc::binary&>(*messages[i])), 5,
                         1000000, true, i == 0, i + 1 == messages.size()};
        packets.publish(std::move(packet));
    }
    check_server(packets.size() == messages.size(), "RTP buffer truncated the keyframe burst");
    while (auto packet = packets.take())
        peer.consume_packet(std::move(*packet), timeline);
    network_wait([&] {
        for (std::size_t i = 0; i < messages.size(); ++i)
            if (browser.received_sequence(static_cast<std::uint16_t>(first_sequence + i)) != 1)
                return false;
        return true;
    }, events, "large keyframe did not reach the browser intact");
}

void test_server_connection(bool malformed_request) {
    const auto events = std::make_shared<NetworkEvents>();
    ManualControlCommandBuffer commands;
    PeerConnection server_peer(events, [&commands](const std::string& text, std::int64_t time) {
        commands.publish(parse_control_command(text, time));
    });
    ConnectionSignalingServer server(events, [&] { server_peer.start_offer(); },
        [&](const std::string& answer) { server_peer.apply_answer(answer); },
        [&] { server_peer.end_session(); });
    server_peer.set_offer_handler([&](const std::string& offer) { server.send_offer(offer); });
    server.listen("127.0.0.1", 0);
    server_peer.send_buffer_levels("discard this sample before connection");
    BrowserNetwork browser;
    browser.socket.open("ws://127.0.0.1:" + std::to_string(server.port()));
    network_wait([&] { return browser.socket.isOpen(); }, *events, "WebSocket did not open");
    browser.socket.send(std::string("{\"type\":\"request\"}"));
    std::string offer;
    network_wait([&] {
        const std::lock_guard<std::mutex> lock(browser.state->mutex);
        if (browser.state->signals.empty())
            return false;
        offer = nlohmann::json::parse(browser.state->signals.front()).at("sdp").get<std::string>();
        browser.state->signals.pop_front();
        return true;
    }, *events, "server did not send offer");
    check_server(offer.find("m=video ") != std::string::npos &&
                 offer.find("m=application ") != std::string::npos,
                 "offer does not combine video and data");
    browser.peer->setRemoteDescription(rtc::Description(offer, rtc::Description::Type::Offer));
    browser.peer->setLocalDescription(rtc::Description::Type::Answer);
    network_wait([&] { return browser.peer->gatheringState() == rtc::PeerConnection::GatheringState::Complete; },
                 *events, "browser ICE did not complete");
    browser.socket.send(nlohmann::json{{"type", "answer"},
        {"sdp", std::string(*browser.peer->localDescription())}}.dump());
    network_wait([&] {
        const auto control = browser.channel("control");
        const auto timing = browser.channel("time_sync");
        const auto performance = browser.channel("性能监控");
        return server_peer.is_connected() && control && control->isOpen() && timing && timing->isOpen() &&
            performance && performance->isOpen();
    }, *events, "unified channels did not connect");
    {
        const std::lock_guard<std::mutex> lock(browser.state->mutex);
        check_server(browser.state->channels.size() == 3 && browser.state->track,
                     "expected exactly three data channels and one track");
    }
    for (const auto* name : {"control", "time_sync"}) {
        const auto reliability = browser.channel(name)->reliability();
        check_server(!reliability.unordered && !reliability.maxRetransmits && !reliability.maxPacketLifeTime,
                     "data channel is not reliable ordered");
    }

    const auto performance_reliability = browser.channel("性能监控")->reliability();
    check_server(performance_reliability.unordered && performance_reliability.maxRetransmits &&
                 *performance_reliability.maxRetransmits == 0 && !performance_reliability.maxPacketLifeTime,
                 "performance monitoring must be unordered with zero retransmissions");
    const nlohmann::json sample{
        {"type", "buffer_levels"}, {"version", 1}, {"timestamp_us", network_monotonic_us()},
        {"buffers", {
            {"frames", {{"size", 2}, {"capacity", 300}}},
            {"rtp_packets", {{"size", 3}, {"capacity", RtpPacketBuffer::capacity}}},
            {"detections", {{"size", 4}, {"capacity", 16}}},
            {"manual_commands", {{"size", 1}, {"capacity", 16}}}
        }}
    };
    const auto sample_text = sample.dump();
    server_peer.send_buffer_levels(sample_text);
    std::optional<std::string> monitored;
    network_wait([&] { monitored = browser.take_performance(); return monitored.has_value(); },
                 *events, "performance sample was blocked on video or clock synchronization");
    check_server(*monitored == sample_text, "performance sample changed or stale sample was buffered");
    check_server(!browser.take_timing(), "monitoring unexpectedly started clock synchronization");

    RtpTimeline timeline;
    timeline.initialize(network_monotonic_us() - 1000000, 0);
    server_peer.consume_packet(server_test_packet(1, 1, true, true, true), timeline);
    check_server(browser.received_sequence(1) == 0, "video sent before clock synchronization");
    rtc::binary request(8, std::byte{0});
    request[0] = std::byte{1};
    request[1] = std::byte{1};
    write_network_integer(request, 4, 7, 4);
    browser.channel("time_sync")->send(request);
    std::optional<rtc::binary> reply;
    network_wait([&] { reply = browser.take_timing(); return reply.has_value(); },
                 *events, "clock sample missing");
    check_server(reply->size() == 24 && (*reply)[1] == std::byte{2} &&
        read_network_integer(*reply, 16, 8) >= read_network_integer(*reply, 8, 8),
        "invalid clock sample");
    request[1] = std::byte{3};
    browser.channel("time_sync")->send(request);
    network_wait([&] { reply = browser.take_timing(); return reply.has_value(); },
                 *events, "clock completion missing");
    check_server(reply->size() == 8 && (*reply)[1] == std::byte{4} &&
                 read_network_integer(*reply, 4, 4) == 7, "invalid completion or request ID");
    const auto completion_ack = *reply;
    browser.channel("time_sync")->send(request);
    network_wait([&] { reply = browser.take_timing(); return reply.has_value(); },
                 *events, "repeated clock completion was not acknowledged");
    check_server(*reply == completion_ack, "repeated clock completion changed its acknowledgement");

    server_peer.consume_packet(server_test_packet(2, 2, true, true, false), timeline);
    server_peer.consume_packet(server_test_packet(4, 2, true, false, true), timeline);
    server_peer.consume_packet(server_test_packet(5, 3, false, true, true), timeline);
    server_peer.consume_packet(server_test_packet(6, 4, true, true, false), timeline);
    server_peer.consume_packet(server_test_packet(7, 4, true, false, true), timeline);
    server_peer.tick(timeline);
    network_wait([&] { reply = browser.take_timing(); return reply.has_value(); },
                 *events, "RTP anchor missing");
    check_server(reply->size() == 24 && (*reply)[1] == std::byte{5} &&
                 read_network_integer(*reply, 4, 4) == kVideoSsrc &&
                 read_network_integer(*reply, 20, 4) == kVideoClockRate, "invalid RTP anchor");

    server_peer.tick(timeline);
    network_wait([&] { return browser.received_sequence(6) == 1 && browser.received_sequence(7) == 1; },
                 *events, "complete natural keyframe not delivered");
    check_server(browser.received_sequence(2) == 0 && browser.received_sequence(4) == 0 &&
                 browser.received_sequence(5) == 0, "partial keyframe or dependent frame was sent");
    rtc::binary nack(16, std::byte{0});
    nack[0] = std::byte{0x81};
    nack[1] = std::byte{205};
    write_network_integer(nack, 2, 3, 2);
    write_network_integer(nack, 4, 42, 4);
    write_network_integer(nack, 8, kVideoSsrc, 4);
    write_network_integer(nack, 12, 6, 2);
    {
        const std::lock_guard<std::mutex> lock(browser.state->mutex);
        browser.state->track->send(nack);
    }
    // SRTP 接收端会丢弃重复序号；通过随后 SR 的发送计数确认 NACK 已实际到达并触发重传。
    // rtcp_reporter_test 单独核对重传包字节和 NACK 位图。
    network_wait([&] {
        server_peer.tick(timeline);
        const std::lock_guard<std::mutex> lock(browser.state->mutex);
        for (const auto& packet : browser.state->media) {
            if (packet.size() >= 28 && packet[1] == std::byte{200} &&
                read_network_integer(packet, 20, 4) == 3)
                return true;
        }
        return false;
    }, *events, "NACK did not increment the RTP sender report count");
    test_large_keyframe_handoff(server_peer, browser, *events, timeline);
    const auto control = browser.channel("control");
    control->send(std::string("{\"type\":\"mode\",\"mode\":\"manual\"}"));
    control->send(std::string("{\"type\":\"manual\",\"pan_deg_s\":12,\"tilt_deg_s\":-3}"));
    control->send(std::string("{\"type\":\"stop\"}"));
    network_wait([&] { return commands.size() == 3; }, *events, "control messages did not reach FIFO");
    const auto first = commands.take();
    const auto second = commands.take();
    const auto third = commands.take();
    check_server(first->type == ManualControlCommandType::Mode && first->mode == ControlMode::Manual &&
                 second->type == ManualControlCommandType::Manual && second->pan_deg_s == 12 &&
                 second->received_us > 0 && third->type == ManualControlCommandType::Stop,
                 "control command order or metadata changed");
    {
        const std::lock_guard<std::mutex> lock(browser.state->mutex);
        check_server(browser.state->control_messages == 0, "server emitted forbidden control feedback");
    }
    if (malformed_request) {
        control->send(std::string("{invalid"));
        bool failed = false;
        try {
            network_wait([] { return false; }, *events, "malformed command was not rejected");
        } catch (const nlohmann::json::parse_error&) {
            failed = true;
        }
        check_server(failed, "invalid control JSON did not reach the server failure path");
    } else {
        Runtime runtime;
        try {
            // 单独关闭时间校对通道就应结束会话；其余传输此时尚未关闭。
            browser.channel("time_sync")->close();
            network_wait([&] { return server_peer.session_ended(); }, *events,
                         "time_sync closure did not end the network session");
            // 随后模拟网页关闭剩余传输，整个运行时仍应继续。
            browser.channel("性能监控")->close();
            control->close();
            browser.peer->close();
            browser.socket.close();
            const auto deadline = std::chrono::steady_clock::now() + 100ms;
            std::uint16_t sequence = 8;
            while (std::chrono::steady_clock::now() < deadline) {
                events->dispatch();
                server_peer.consume_packet(server_test_packet(sequence++, 5, true, true, true), timeline);
                server_peer.tick(timeline);
                server_peer.send_buffer_levels(sample_text);
                std::this_thread::sleep_for(1ms);
            }
        } catch (...) {
            runtime.fail(std::current_exception());
        }
        runtime.rethrow_failure();
        check_server(!runtime.stopping() && !server_peer.is_connected(),
                     "browser closure stopped the independent runtime");
        check_server(!browser.take_performance(), "performance sample was sent after session closure");
    }
    events->close();
}

}  // namespace lingmu

int main() {
    try {
        lingmu::test_server_connection(true);
        lingmu::test_server_connection(false);
        std::cout << "Unified server signaling, timing, RTP and control passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Server integration failed: " << error.what() << '\n';
        return 1;
    }
}
