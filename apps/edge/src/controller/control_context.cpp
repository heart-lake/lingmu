#include "control_context.h"

#include <cerrno>
#include <cmath>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace lingmu::controller {
namespace {

constexpr std::int64_t kMicrosecondsPerSecond = 1000000;
constexpr std::int64_t kNanosecondsPerMicrosecond = 1000;

}  // namespace

ControlContext::ControlContext(Gimbal& gimbal,
                               common::SignalingServer& signaling_server,
                               PeerConnection& peer_connection,
                               DDSDetectionSubscriber& detection_subscriber)
    : gimbal(gimbal), signaling_server_(signaling_server),
      peer_connection_(peer_connection), detection_subscriber_(detection_subscriber),
      control_handler_(*this),
      reporter_(peer_connection, status) {
    signaling_server_.register_listener(*this);
    try {
        peer_connection_.register_listener(*this);
        detection_subscriber_.register_listener(*this);
    } catch (...) {
        peer_connection_.unregister_listener(*this);
        signaling_server_.unregister_listener(*this);
        throw;
    }
}

ControlContext::~ControlContext() {
    stop();
    // 三个通信对象须比 Context 长寿；先等待所有回调结束，再销毁缓冲区。
    detection_subscriber_.unregister_listener(*this);
    peer_connection_.unregister_listener(*this);
    signaling_server_.unregister_listener(*this);
}

void ControlContext::on_detection(const DetectionResult& detection) {
    detections.publish(detection);
    status.detections_received.fetch_add(1);
}

void ControlContext::receive_signaling(SignalingMessage message) {
    if (!signaling_messages.publish(std::move(message)))
        spdlog::warn("Controller signaling receive buffer full; ignoring new message");
}

void ControlContext::receive_peer(PeerMessage message) {
    if (peer_messages.publish(std::move(message)))
        return;

    // 接收过载时无法保证停止消息仍在队列中，先停住，再由主线程收尾。
    peer_overflow_.store(true);
    stop_active.store(true);
    commands.request_stop();
    spdlog::warn("Controller peer receive buffer full; control stop requested");
}

void ControlContext::on_signaling_request() {
    receive_signaling({SignalingMessage::Type::Request, {}});
}

void ControlContext::on_signaling_offer(const std::string& sdp) {
    receive_signaling({SignalingMessage::Type::Offer, sdp});
}

void ControlContext::on_signaling_answer(const std::string& sdp) {
    receive_signaling({SignalingMessage::Type::Answer, sdp});
}

void ControlContext::on_peer_offer(const std::string& sdp) {
    receive_peer({PeerMessage::Type::Offer, sdp});
}

void ControlContext::on_control_message(const std::string& text) {
    receive_peer({PeerMessage::Type::Control, text,
                  to_microseconds(monotonic_time())});
}

void ControlContext::on_control_channel_open() {
    receive_peer({PeerMessage::Type::ChannelOpen, {}});
}

void ControlContext::on_control_channel_closed() {
    receive_peer({PeerMessage::Type::ChannelClosed, {}});
}

void ControlContext::consume_message() {
    flush_parameter_completion();
    // 每轮有界消费，持续网络输入不能阻塞主线程的停止与模式切换。
    for (std::size_t i = 0; i < 64; ++i) {
        const auto message = signaling_messages.take();
        if (!message)
            break;
        try {
            switch (message->type) {
            case SignalingMessage::Type::Request:
                peer_connection_.start_offer();
                break;
            case SignalingMessage::Type::Answer:
                peer_connection_.apply_answer(message->sdp);
                break;
            case SignalingMessage::Type::Offer:
                spdlog::warn("Ignoring browser offer; controller generates the offer");
                break;
            }
        } catch (const std::exception& error) {
            spdlog::warn("Controller signaling message failed: {}", error.what());
        }
    }

    if (peer_overflow_.exchange(false)) {
        stop_on_receive_overflow();
        return;
    }
    for (std::size_t i = 0; i < 64 && !peer_overflow_.load(); ++i) {
        const auto message = peer_messages.take();
        if (!message)
            break;
        switch (message->type) {
            case PeerMessage::Type::Offer:
                signaling_server_.send_offer(message->text);
                break;
            case PeerMessage::Type::Control:
                control_handler_.handle_message(message->text, message->received_us);
                break;
            case PeerMessage::Type::ChannelOpen:
                report_status();
                report_parameters();
                break;
            case PeerMessage::Type::ChannelClosed:
                commands.clear();
                manual_inputs.clear();
                if (status.mode.load() == ControlStrategy::Mode::Manual) {
                    stop_active.store(true);
                    commands.request_stop();
                }
                break;
        }
    }

    if (peer_overflow_.exchange(false)) {
        stop_on_receive_overflow();
        return;
    }

    if (const auto detection = detections.take_pending()) {
        if (!last_forwarded_frame_ || detection->frame_id() != *last_forwarded_frame_) {
            reporter_.send_detection(*detection);
            last_forwarded_frame_ = detection->frame_id();
        }
    }
    flush_parameter_completion();
}

void ControlContext::stop_on_receive_overflow() {
    peer_messages.clear();
    commands.clear();
    manual_inputs.clear();
    stop_active.store(true);
    commands.request_stop();
    report_status();
}

void ControlContext::report_status() {
    status.stop_active.store(stop_active.load());
    reporter_.send_status();
}

timespec monotonic_time() {
    timespec now{};
    if (::clock_gettime(CLOCK_MONOTONIC, &now) < 0)
        throw std::system_error(errno, std::generic_category(),
                                "clock_gettime");
    return now;
}

std::int64_t to_microseconds(const timespec& time) {
    return std::int64_t(time.tv_sec) * kMicrosecondsPerSecond +
        time.tv_nsec / kNanosecondsPerMicrosecond;
}

void ManualInputBuffer::submit(double pan_deg_s, double tilt_deg_s,
                               std::int64_t received_us) {
    if (received_us < 0)
        throw std::invalid_argument("manual input time must not be negative");
    if (!std::isfinite(pan_deg_s) || !std::isfinite(tilt_deg_s))
        throw std::invalid_argument("manual velocity must be finite");
    const std::lock_guard<std::mutex> lock(mutex_);
    input_ = ManualInput{pan_deg_s, tilt_deg_s, received_us};
}

std::optional<ManualInput> ManualInputBuffer::latest() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return input_;
}

void ManualInputBuffer::clear() {
    const std::lock_guard<std::mutex> lock(mutex_);
    input_.reset();
}

void CommandBuffer::request_mode(ControlStrategy::Mode mode) {
    const std::lock_guard<std::mutex> lock(mutex_);
    pending_mode_ = mode;
}

void CommandBuffer::request_stop() {
    const std::lock_guard<std::mutex> lock(mutex_);
    pending_mode_.reset();
    pending_stop_ = true;
}

std::optional<ControlCommand> CommandBuffer::take() {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (pending_stop_) {
        pending_stop_ = false;
        return ControlCommand{ControlCommandType::Stop, ControlStrategy::Mode::Auto};
    }
    if (pending_mode_) {
        const auto mode = *pending_mode_;
        pending_mode_.reset();
        return ControlCommand{ControlCommandType::SetMode, mode};
    }
    return std::nullopt;
}

void CommandBuffer::clear() {
    const std::lock_guard<std::mutex> lock(mutex_);
    pending_mode_.reset();
    pending_stop_ = false;
}

void DetectionBuffer::publish(const DetectionResult& detection) {
    const std::lock_guard<std::mutex> lock(mutex_);
    latest_ = detection;
    pending_ = true;
}

std::optional<DetectionResult> DetectionBuffer::latest() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return latest_;
}

std::optional<DetectionResult> DetectionBuffer::take_pending() {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (!pending_)
        return std::nullopt;
    pending_ = false;
    return latest_;
}

}  // namespace lingmu::controller
