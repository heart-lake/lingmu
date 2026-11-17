#include "peer_connection.h"
#include "signaling_listener.h"

#include <atomic>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <future>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <rtc/datachannel.hpp>
#include <rtc/h264rtppacketizer.hpp>
#include <rtc/peerconnection.hpp>
#include <rtc/rtcpreceivingsession.hpp>
#include <rtc/track.hpp>
#include <rtc/websocket.hpp>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <time.h>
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

std::uint64_t monotonic_microseconds() {
    timespec now{};
    expect(::clock_gettime(CLOCK_MONOTONIC, &now) == 0,
           "cannot read the test monotonic clock");
    return static_cast<std::uint64_t>(now.tv_sec) * 1000000 +
           static_cast<std::uint64_t>(now.tv_nsec) / 1000;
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
    struct ReceivedMessage {
        rtc::message_variant data;
        std::uint64_t received_us;
    };

    struct State {
        std::mutex mutex;
        std::shared_ptr<rtc::DataChannel> channel;
        std::shared_ptr<rtc::DataChannel> timing_channel;
        std::deque<ReceivedMessage> messages;
        std::deque<ReceivedMessage> timing_messages;
        std::deque<rtc::binary> rtp_messages;
        std::exception_ptr callback_error;
        std::atomic<std::uint64_t> rtp_packets{0};
    };

    std::shared_ptr<State> state_ = std::make_shared<State>();

public:
    BrowserPeer() : peer(configuration()) {
        peer.onDataChannel([state = state_](std::shared_ptr<rtc::DataChannel> channel) {
            try {
                const bool timing = channel->label() == "video_timing";
                expect(timing || channel->label() == "time_sync", "unexpected video DataChannel");
                channel->onMessage([weak_state = std::weak_ptr<State>(state), timing](
                                       rtc::message_variant data) {
                    const auto state = weak_state.lock();
                    if (!state)
                        return;
                    try {
                        const auto received_us = monotonic_microseconds();
                        std::lock_guard<std::mutex> lock(state->mutex);
                        auto& messages = timing ? state->timing_messages : state->messages;
                        messages.push_back({std::move(data), received_us});
                    } catch (...) {
                        std::lock_guard<std::mutex> lock(state->mutex);
                        state->callback_error = std::current_exception();
                    }
                });
                std::lock_guard<std::mutex> lock(state->mutex);
                auto& destination = timing ? state->timing_channel : state->channel;
                expect(!destination, "video created a duplicate DataChannel");
                destination = std::move(channel);
            } catch (...) {
                std::lock_guard<std::mutex> lock(state->mutex);
                state->callback_error = std::current_exception();
            }
        });
        rtc::Description::Video media(
            "video", rtc::Description::Direction::RecvOnly);
        media.addH264Codec(
            96,
            "profile-level-id=42c01f;packetization-mode=1;level-asymmetry-allowed=1");
        track = peer.addTrack(media);
        track->setMediaHandler(std::make_shared<rtc::RtcpReceivingSession>());
        track->onMessage([state = state_](rtc::message_variant data) {
            const auto* bytes = std::get_if<rtc::binary>(&data);
            if (!bytes || bytes->size() < 12)
                return;
            const auto first = std::to_integer<unsigned int>((*bytes)[0]);
            const auto second = std::to_integer<unsigned int>((*bytes)[1]);
            // 原始 Track 同时可能收到 RTCP；只计视频 payload type 96 的 RTP。
            if ((first >> 6) != 2 || (second >= 192 && second <= 223))
                return;
            if ((second & 0x7f) == 96) {
                std::lock_guard<std::mutex> lock(state->mutex);
                state->rtp_messages.push_back(*bytes);
                state->rtp_packets.fetch_add(1);
            }
        });
    }

    ~BrowserPeer() {
        peer.resetCallbacks();
        const auto data_channel = channel();
        if (data_channel)
            data_channel->resetCallbacks();
        const auto timing = timing_channel();
        if (timing)
            timing->resetCallbacks();
        track->resetCallbacks();
        track->setMediaHandler(nullptr);
    }

    std::shared_ptr<rtc::DataChannel> channel() const {
        std::lock_guard<std::mutex> lock(state_->mutex);
        return state_->channel;
    }

    std::shared_ptr<rtc::DataChannel> timing_channel() const {
        std::lock_guard<std::mutex> lock(state_->mutex);
        return state_->timing_channel;
    }

    std::optional<ReceivedMessage> take_message() {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->callback_error)
            std::rethrow_exception(state_->callback_error);
        if (state_->messages.empty())
            return std::nullopt;
        auto message = std::move(state_->messages.front());
        state_->messages.pop_front();
        return message;
    }

    std::uint64_t rtp_packets() const {
        return state_->rtp_packets.load();
    }

    std::optional<ReceivedMessage> take_timing_message() {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->callback_error)
            std::rethrow_exception(state_->callback_error);
        if (state_->timing_messages.empty())
            return std::nullopt;
        auto message = std::move(state_->timing_messages.front());
        state_->timing_messages.pop_front();
        return message;
    }

    std::optional<rtc::binary> take_rtp_message() {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->rtp_messages.empty())
            return std::nullopt;
        auto message = std::move(state_->rtp_messages.front());
        state_->rtp_messages.pop_front();
        return message;
    }

    static rtc::Configuration configuration() {
        rtc::Configuration config;
        config.disableAutoNegotiation = true;
        return config;
    }

    std::shared_ptr<rtc::Track> track;
    rtc::PeerConnection peer;
};

// 按线上的字节格式独立编解码，避免测试和 responder 共用实现而掩盖端序错误。
rtc::binary time_request(std::uint32_t request_id) {
    return {std::byte{1}, std::byte{1}, std::byte{0}, std::byte{0},
            std::byte((request_id >> 24) & 0xff),
            std::byte((request_id >> 16) & 0xff),
            std::byte((request_id >> 8) & 0xff),
            std::byte(request_id & 0xff)};
}

rtc::binary time_complete(std::uint32_t request_id) {
    auto request = time_request(request_id);
    request[1] = std::byte{3};
    return request;
}

std::uint64_t read_big_endian(const rtc::binary& bytes, std::size_t offset,
                             std::size_t count) {
    std::uint64_t result = 0;
    for (std::size_t i = 0; i < count; ++i)
        result = (result << 8) | std::to_integer<unsigned int>(bytes.at(offset + i));
    return result;
}

void check_time_sync(BrowserPeer& browser) {
    wait_until([&] {
        const auto channel = browser.channel();
        return channel && channel->isOpen();
    }, "video time_sync channel did not open");
    const auto channel = browser.channel();
    const auto reliability = channel->reliability();
    expect(reliability.unordered && reliability.maxRetransmits &&
               *reliability.maxRetransmits == 0 && !reliability.maxPacketLifeTime,
           "time_sync must negotiate unordered delivery with zero retransmissions");

    channel->send(std::string("time_sync"));
    auto malformed = time_request(1);
    malformed.pop_back();
    channel->send(malformed);
    malformed = time_request(2);
    malformed.push_back(std::byte{0});
    channel->send(malformed);
    malformed = time_request(3);
    malformed[0] = std::byte{2};
    channel->send(malformed);
    malformed = time_request(4);
    malformed[1] = std::byte{2};
    channel->send(malformed);
    malformed = time_request(5);
    malformed[2] = std::byte{1};
    channel->send(malformed);
    malformed = time_request(6);
    malformed[3] = std::byte{1};
    channel->send(malformed);
    const auto quiet_deadline = Clock::now() + 200ms;
    while (Clock::now() < quiet_deadline) {
        expect(!browser.take_message(), "invalid time_sync request produced a response");
        std::this_thread::sleep_for(5ms);
    }

    constexpr std::array<std::uint32_t, 2> request_ids{0x1234abcd, 0xfedc9876};
    std::map<std::uint32_t, std::uint64_t> first_sent_us;
    std::set<std::uint32_t> received_ids;
    // 无序、零重传通道允许丢包和乱序；按编号匹配，并只做有限次重试。
    for (unsigned attempt = 0; attempt < 3 && received_ids.size() < request_ids.size();
         ++attempt) {
        for (const auto request_id : request_ids) {
            if (received_ids.count(request_id))
                continue;
            const auto request = time_request(request_id);
            first_sent_us.emplace(request_id, monotonic_microseconds());
            channel->send(request);
        }
        const auto deadline = Clock::now() + 500ms;
        while (Clock::now() < deadline && received_ids.size() < request_ids.size()) {
            while (const auto message = browser.take_message()) {
                expect(std::holds_alternative<rtc::binary>(message->data),
                       "time_sync response must be binary");
                const auto& bytes = std::get<rtc::binary>(message->data);
                expect(bytes.size() == 24 && bytes[0] == std::byte{1} &&
                           bytes[1] == std::byte{2} && bytes[2] == std::byte{0} &&
                           bytes[3] == std::byte{0},
                       "time_sync response has an invalid size or header");
                const auto request_id = static_cast<std::uint32_t>(
                    read_big_endian(bytes, 4, 4));
                const auto sent = first_sent_us.find(request_id);
                expect(sent != first_sent_us.end(),
                       "time_sync response did not echo a valid request id");
                const auto received_us = read_big_endian(bytes, 8, 8);
                const auto sent_us = read_big_endian(bytes, 16, 8);
                // 两个真实 Peer 在同一台机器，能验证时钟域和单位，无需限定网络快慢。
                expect(sent->second <= received_us && received_us <= sent_us &&
                           sent_us <= message->received_us,
                       "time_sync timestamps must bracket processing in CLOCK_MONOTONIC microseconds");
                received_ids.insert(request_id);
            }
            std::this_thread::sleep_for(5ms);
        }
    }
    expect(received_ids.size() == request_ids.size(),
           "valid time_sync requests did not receive replies after malformed input");
}

// 仅验证 Annex-B 打包和 RTP 运输；不把这些小 NAL 当作可解码画面的验收素材。
constexpr std::array<std::uint8_t, 28> kKeyframe{
    0, 0, 0, 1, 0x67, 0x42, 0, 0x1f, 0xe5, 0x88, 0x68,
    0, 0, 0, 1, 0x68, 0xce, 0x06, 0xe2,
    0, 0, 0, 1, 0x65, 0x88, 0x84, 0x21, 0xa0};
constexpr std::array<std::uint8_t, 7> kDeltaFrame{
    0, 0, 0, 1, 0x41, 0x9a, 0x22};

void expect_video_blocked(lingmu::video::PeerConnection& video, BrowserPeer& browser,
                          const char* message) {
    video.send_frame(kKeyframe.data(), kKeyframe.size(), monotonic_microseconds());
    const auto deadline = Clock::now() + 150ms;
    while (Clock::now() < deadline) {
        expect(browser.rtp_packets() == 0, message);
        expect(!browser.take_timing_message(), "video timing anchor escaped before time synchronization");
        std::this_thread::sleep_for(5ms);
    }
}

bool is_old_probe_reply(const rtc::binary& bytes) {
    if (bytes.size() != 24 || bytes[0] != std::byte{1} ||
        bytes[1] != std::byte{2} || bytes[2] != std::byte{0} ||
        bytes[3] != std::byte{0})
        return false;
    const auto id = read_big_endian(bytes, 4, 4);
    return id == 0x1234abcd || id == 0xfedc9876;
}

void expect_no_time_reply(BrowserPeer& browser, const char* message) {
    const auto deadline = Clock::now() + 200ms;
    while (Clock::now() < deadline) {
        while (const auto response = browser.take_message()) {
            const auto* bytes = std::get_if<rtc::binary>(&response->data);
            // 前面有限重试的旧采样响应允许稍后到达，但不能回复当前的新请求。
            expect(bytes && is_old_probe_reply(*bytes), message);
        }
        std::this_thread::sleep_for(5ms);
    }
}

void acknowledge_completion(BrowserPeer& browser, std::uint32_t completion_id) {
    bool acknowledged = false;
    for (unsigned attempt = 0; attempt < 3 && !acknowledged; ++attempt) {
        browser.channel()->send(time_complete(completion_id));
        const auto deadline = Clock::now() + 500ms;
        while (Clock::now() < deadline && !acknowledged) {
            while (const auto response = browser.take_message()) {
                expect(std::holds_alternative<rtc::binary>(response->data),
                       "time_sync completion acknowledgement must be binary");
                const auto& bytes = std::get<rtc::binary>(response->data);
                if (is_old_probe_reply(bytes))
                    continue;
                expect(bytes.size() == 8 && bytes[0] == std::byte{1} &&
                           bytes[1] == std::byte{4} && bytes[2] == std::byte{0} &&
                           bytes[3] == std::byte{0} &&
                           read_big_endian(bytes, 4, 4) == completion_id,
                       "time_sync completion acknowledgement has the wrong header or id");
                acknowledged = true;
            }
            std::this_thread::sleep_for(5ms);
        }
    }
    expect(acknowledged, "time_sync completion was not acknowledged");
}

void check_rtp_timestamps(BrowserPeer& browser, std::uint32_t timestamp,
                          std::uint32_t ssrc, unsigned expected_packets) {
    unsigned received = 0;
    wait_until([&] {
        while (const auto bytes = browser.take_rtp_message()) {
            expect(read_big_endian(*bytes, 4, 4) == timestamp,
                   "RTP timestamp did not match the video timing anchor and capture interval");
            expect(read_big_endian(*bytes, 8, 4) == ssrc,
                   "RTP SSRC did not match the video timing anchor");
            ++received;
        }
        return received >= expected_packets;
    }, "expected RTP packets did not arrive");
    expect(received == expected_packets, "unexpected extra RTP packets");
}

void check_video_gate(lingmu::video::PeerConnection& video, BrowserPeer& browser) {
    wait_until([&] {
        const auto channel = browser.channel();
        const auto timing = browser.timing_channel();
        return browser.track->isOpen() && channel && channel->isOpen() &&
            timing && timing->isOpen();
    }, "video track and DataChannels did not open");
    const auto timing_reliability = browser.timing_channel()->reliability();
    expect(!timing_reliability.unordered && !timing_reliability.maxRetransmits &&
               !timing_reliability.maxPacketLifeTime,
           "video_timing must negotiate reliable ordered delivery");
    expect_video_blocked(video, browser, "video RTP escaped before initial time synchronization");

    const auto channel = browser.channel();
    channel->send(time_complete(0x10203040));
    expect_no_time_reply(browser, "completion before any probe was acknowledged");
    expect_video_blocked(video, browser, "early completion opened the video gate");

    check_time_sync(browser);
    expect_video_blocked(video, browser, "sampling alone opened the video gate");

    auto malformed = time_complete(0x11223344);
    malformed.pop_back();
    channel->send(malformed);
    malformed = time_complete(0x11223344);
    malformed.push_back(std::byte{0});
    channel->send(malformed);
    malformed = time_complete(0x11223344);
    malformed[0] = std::byte{2};
    channel->send(malformed);
    malformed = time_complete(0x11223344);
    malformed[2] = std::byte{1};
    channel->send(malformed);
    malformed = time_complete(0x11223344);
    malformed[1] = std::byte{4};
    channel->send(malformed);
    expect_no_time_reply(browser, "malformed completion produced an acknowledgement");
    expect_video_blocked(video, browser, "malformed completion opened the video gate");

    constexpr std::uint32_t completion_id = 0x89abcdef;
    acknowledge_completion(browser, completion_id);
    wait_until([&] { return video.take_keyframe_request(); },
               "successful time synchronization did not request a fresh keyframe");
    expect(!video.take_keyframe_request(), "time synchronization requested multiple keyframes");

    video.send_frame(kDeltaFrame.data(), kDeltaFrame.size(), monotonic_microseconds());
    const auto keyframe_deadline = Clock::now() + 150ms;
    while (Clock::now() < keyframe_deadline) {
        expect(browser.rtp_packets() == 0, "video started with a delta frame after time synchronization");
        expect(!browser.take_timing_message(), "delta frame established a premature video timing anchor");
        std::this_thread::sleep_for(5ms);
    }
    const auto capture_origin_us = monotonic_microseconds();
    video.send_frame(kKeyframe.data(), kKeyframe.size(), capture_origin_us);
    rtc::binary anchor;
    wait_until([&] {
        const auto message = browser.take_timing_message();
        if (!message)
            return false;
        expect(std::holds_alternative<rtc::binary>(message->data),
               "video timing anchor must be binary");
        anchor = std::get<rtc::binary>(message->data);
        return true;
    }, "video timing anchor did not arrive");
    expect(anchor.size() == 24 && anchor[0] == std::byte{1} &&
               anchor[1] == std::byte{1} && anchor[2] == std::byte{0} &&
               anchor[3] == std::byte{0},
           "video timing anchor has an invalid size or header");
    expect(read_big_endian(anchor, 8, 8) == capture_origin_us,
           "video timing anchor did not preserve the first accepted frame's capture time");
    expect(read_big_endian(anchor, 20, 4) == 90000,
           "video timing anchor has the wrong H.264 clock rate");
    const auto ssrc = static_cast<std::uint32_t>(read_big_endian(anchor, 4, 4));
    const auto rtp_start = static_cast<std::uint32_t>(read_big_endian(anchor, 16, 4));
    expect(ssrc == 1, "video timing anchor has the wrong SSRC");
    check_rtp_timestamps(browser, rtp_start, ssrc, 3);

    acknowledge_completion(browser, completion_id);
    expect(!video.take_keyframe_request(), "duplicate completion requested another keyframe");
    video.send_frame(kDeltaFrame.data(), kDeltaFrame.size(), capture_origin_us + 33333);
    check_rtp_timestamps(browser, rtp_start + 3000, ssrc, 1);

    expect(browser.track->requestKeyframe(), "browser could not submit a PLI");
    wait_until([&] { return video.take_keyframe_request(); },
               "browser PLI did not request a new keyframe");
    video.send_frame(kKeyframe.data(), kKeyframe.size(), capture_origin_us + 66667);
    check_rtp_timestamps(browser, rtp_start + 6000, ssrc, 3);

    // 接纳完成之后不再对时，也不能用另一个完成编号重启本次会话。
    channel->send(time_request(0x76543210));
    channel->send(time_complete(completion_id + 1));
    const auto quiet_deadline = Clock::now() + 200ms;
    while (Clock::now() < quiet_deadline) {
        expect(!browser.take_timing_message(), "later frames or PLI resent the video timing anchor");
        while (const auto response = browser.take_message()) {
            const auto* bytes = std::get_if<rtc::binary>(&response->data);
            const bool old_ack = bytes && bytes->size() == 8 &&
                (*bytes)[0] == std::byte{1} && (*bytes)[1] == std::byte{4} &&
                (*bytes)[2] == std::byte{0} && (*bytes)[3] == std::byte{0} &&
                read_big_endian(*bytes, 4, 4) == completion_id;
            expect(bytes && (is_old_probe_reply(*bytes) || old_ack),
                   "completed time_sync responded to another probe or completion id");
        }
        std::this_thread::sleep_for(5ms);
    }
    expect(!video.take_keyframe_request(), "ignored time_sync messages restarted video");
}

void check_signaling() {
    lingmu::common::SignalingServer server;
    auto video_peer = std::make_unique<lingmu::video::PeerConnection>();
    auto listener = std::make_unique<lingmu::video::SignalingListener>(server, *video_peer);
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
        expect(!browser.take_message(), "invalid video signal started negotiation");
        std::this_thread::sleep_for(5ms);
    }
    std::optional<Json> offer_message;
    browser.send(Json{{"type", "request"}});
    wait_until([&] {
        offer_message = browser.take_message();
        return offer_message.has_value();
    }, "video request did not produce an offer");
    expect(offer_message->at("type") == "offer" &&
               offer_message->contains("sdp") &&
               offer_message->at("sdp").is_string(),
           "video offer must be sent as the payload itself");
    const auto offer = offer_message->at("sdp").get<std::string>();
    expect(offer.find("a=candidate:") != std::string::npos &&
           offer.find("a=sendonly") != std::string::npos &&
           offer.find("m=application") != std::string::npos,
           "video offer must contain ICE, send-only media and a DataChannel transport");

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
        return video_peer->is_connected() &&
               browser_peer.peer.state() ==
                   rtc::PeerConnection::State::Connected;
    }, "real video and browser peers did not connect");

    check_video_gate(*video_peer, browser_peer);

    browser.send(Json{{"type", "request"}});
    const auto repeat_deadline = Clock::now() + 100ms;
    while (Clock::now() < repeat_deadline) {
        expect(!browser.take_message(), "repeated video request produced another offer");
        std::this_thread::sleep_for(5ms);
    }

    // 保持远端通道存活并留下在途请求，覆盖 responder 活跃时视频连接的析构路径。
    listener.reset();
    const auto channel = browser_peer.channel();
    for (std::uint32_t id = 100; id < 132; ++id)
        channel->send(time_complete(0x89abcdef));
    video_peer.reset();
}

void check_listener_unbinding() {
    lingmu::common::SignalingServer server;
    class BlockingListener final : public lingmu::common::SignalingServer::Listener {
    public:
        explicit BlockingListener(lingmu::common::SignalingServer& server)
            : server_(server) {
            server_.register_listener(*this);
        }

        ~BlockingListener() override {
            release();
            server_.unregister_listener(*this);
        }

        void on_signaling_request() override {
            ++calls;
            std::unique_lock<std::mutex> lock(mutex_);
            entered_ = true;
            wake_.notify_all();
            if (!wake_.wait_for(lock, 8s, [this] { return released_; }))
                throw std::runtime_error("test listener was not released");
        }

        void wait_for_callback() {
            std::unique_lock<std::mutex> lock(mutex_);
            expect(wake_.wait_for(lock, 8s, [this] { return entered_; }),
                   "listener did not receive a signaling request");
        }

        void release() {
            std::lock_guard<std::mutex> lock(mutex_);
            released_ = true;
            wake_.notify_all();
        }

        std::atomic<unsigned> calls{0};

    private:
        lingmu::common::SignalingServer& server_;
        std::mutex mutex_;
        std::condition_variable wake_;
        bool entered_ = false;
        bool released_ = false;
    } listener{server};

    server.listen("127.0.0.1", 0);
    BrowserSocket browser("ws://127.0.0.1:" + std::to_string(server.port()));
    browser.send(Json{{"type", "request"}});
    listener.wait_for_callback();

    auto clearing = std::async(std::launch::async, [&] {
        server.unregister_listener(listener);
    });
    const bool waited_for_callback = clearing.wait_for(50ms) == std::future_status::timeout;
    listener.release();
    clearing.get();
    expect(waited_for_callback, "unregister_listener returned during an active callback");

    // 用事件循环的后续任务确认它仍在工作；解绑后的 request 不应再通知。
    browser.send(Json{{"type", "request"}});
    std::this_thread::sleep_for(100ms);
    auto processed = std::make_shared<std::promise<void>>();
    auto completed = processed->get_future();
    server.post([processed] { processed->set_value(); });
    expect(completed.wait_for(2s) == std::future_status::ready,
           "signaling event loop stopped after listener unbinding");
    expect(listener.calls.load() == 1, "unbound listener received another callback");
}

void check_multiple_listeners() {
    lingmu::common::SignalingServer server;
    class CountingListener final : public lingmu::common::SignalingServer::Listener {
    public:
        CountingListener(lingmu::common::SignalingServer& server, bool throws)
            : server_(server), throws_(throws) {
            server_.register_listener(*this);
        }

        ~CountingListener() override {
            server_.unregister_listener(*this);
        }

        void on_signaling_request() override {
            calls.fetch_add(1);
            if (throws_)
                throw std::runtime_error("expected listener exception");
        }

        std::atomic<unsigned> calls{0};

    private:
        lingmu::common::SignalingServer& server_;
        bool throws_;
    } first{server, true};

    server.listen("127.0.0.1", 0);
    CountingListener second{server, false};
    server.register_listener(first);
    BrowserSocket browser("ws://127.0.0.1:" + std::to_string(server.port()));
    browser.send(Json{{"type", "request"}});
    wait_until([&] { return second.calls.load() == 1; },
               "a throwing listener prevented another listener from receiving the request");
    expect(first.calls.load() == 1,
           "duplicate registration caused duplicate signaling callbacks");

    server.unregister_listener(first);
    browser.send(Json{{"type", "request"}});
    wait_until([&] { return second.calls.load() == 2; },
               "unregistering one listener removed another listener");
    expect(first.calls.load() == 1,
           "an unregistered signaling listener received another callback");

    server.register_listener(first);
    browser.send(Json{{"type", "request"}});
    wait_until([&] { return first.calls.load() == 2; },
               "a signaling listener could not register again while listening");
    expect(second.calls.load() == 3,
           "registering another listener displaced the current listener");
}

void check_active_destruction() {
    auto server = std::make_unique<lingmu::common::SignalingServer>();
    std::unique_ptr<BrowserSocket> browser;
    {
        lingmu::video::PeerConnection peer;
        lingmu::video::SignalingListener listener{*server, peer};
        server->listen("127.0.0.1", 0);
        browser = std::make_unique<BrowserSocket>(
            "ws://127.0.0.1:" + std::to_string(server->port()));
        wait_until([&] { return server->has_browser(); },
                   "video server did not accept the browser before destruction");
    }

    server.reset();
    wait_until([&] { return browser->is_closed(); },
               "video destruction did not close signaling");
}

}  // namespace

int main() {
    try {
        check_signaling();
        check_listener_unbinding();
        check_multiple_listeners();
        check_active_destruction();
        std::cout << "Video signaling server integration passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Video signaling server integration failed: "
                  << error.what() << '\n';
        return 1;
    }
}
