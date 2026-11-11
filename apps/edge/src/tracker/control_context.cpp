#include "control_context.h"

#include <cerrno>
#include <cmath>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace lingmu::tracker {
namespace {

constexpr std::int64_t kMicrosecondsPerSecond = 1000000;
constexpr std::int64_t kNanosecondsPerMicrosecond = 1000;
constexpr std::int64_t kNanosecondsPerSecond = 1000000000;

}  // namespace

ControlContext::ControlContext(IGimbal& gimbal)
    : gimbal(gimbal) {}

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

void add_period(timespec& time, std::int64_t period_us) {
    time.tv_sec += static_cast<time_t>(period_us / kMicrosecondsPerSecond);
    time.tv_nsec += (period_us % kMicrosecondsPerSecond) *
        kNanosecondsPerMicrosecond;
    if (time.tv_nsec >= kNanosecondsPerSecond) {
        ++time.tv_sec;
        time.tv_nsec -= kNanosecondsPerSecond;
    }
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

void CommandBuffer::request_mode(Mode mode) {
    const std::lock_guard<std::mutex> lock(mutex_);
    pending_mode_ = mode;
}

void CommandBuffer::request_stop() {
    const std::lock_guard<std::mutex> lock(mutex_);
    pending_stop_ = true;
}

std::optional<ControlCommand> CommandBuffer::take() {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (pending_stop_) {
        pending_stop_ = false;
        return ControlCommand{ControlCommandType::Stop, Mode::Auto};
    }
    if (pending_mode_) {
        const auto mode = *pending_mode_;
        pending_mode_.reset();
        return ControlCommand{ControlCommandType::SetMode, mode};
    }
    return std::nullopt;
}

void DetectionBuffer::publish(const DetectionResult& detection) {
    const std::lock_guard<std::mutex> lock(mutex_);
    latest_ = detection;
}

std::optional<DetectionResult> DetectionBuffer::latest() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return latest_;
}

}  // namespace lingmu::tracker
