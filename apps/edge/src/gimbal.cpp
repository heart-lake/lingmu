#include "gimbal.h"

#include <chrono>
#include <cmath>
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>

namespace lingmu {

constexpr std::int64_t kRxStateTimeoutUs = 20000;
constexpr double kMillidegreesPerDegree = 1000.0;

static std::int64_t gimbal_monotonic_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

static speed_t gimbal_serial_speed(std::uint32_t baud_rate) {
    switch (baud_rate) {
    case 9600: return B9600;
    case 19200: return B19200;
    case 38400: return B38400;
    case 57600: return B57600;
    case 230400: return B230400;
    default: return B115200;
    }
}

static void gimbal_write_le(std::uint8_t* bytes, std::uint32_t value, std::size_t count) {
    for (std::size_t index = 0; index < count; ++index)
        bytes[index] = static_cast<std::uint8_t>(value >> (8 * index));
}

static std::uint16_t gimbal_packet_crc(const std::uint8_t* bytes, std::size_t length) {
    std::uint16_t crc = 0xffff;
    for (std::size_t index = 0; index < length; ++index) {
        crc ^= std::uint16_t(bytes[index]) << 8;
        for (int bit = 0; bit < 8; ++bit)
            crc = static_cast<std::uint16_t>(
                (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
    return crc;
}

static std::int32_t gimbal_encode_speed(double degrees_per_second) {
    return static_cast<std::int32_t>(std::round(degrees_per_second * kMillidegreesPerDegree));
}

Gimbal& Gimbal::instance(const GimbalConfig& config) {
    static Gimbal gimbal(config);
    return gimbal;
}

Gimbal::Gimbal(const GimbalConfig& config)
    : config_(config), worker_(&Gimbal::run, this) {}

Gimbal::~Gimbal() {
    shutdown();
}

void Gimbal::shutdown() {
    std::lock_guard<std::mutex> shutdown_lock(shutdown_mutex_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ && !worker_.joinable())
            return;
        stopping_ = true;
        status_.ready = false;
        status_.heart.reset();
        reset_inputs_locked();
    }
    wake_.notify_one();
    if (worker_.joinable())
        worker_.join();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // 等待期间已在处理的心跳可能更新状态，join 后统一落为停用状态。
        status_.ready = false;
        status_.heart.reset();
    }
}

GimbalStatus Gimbal::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

bool Gimbal::stopping() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stopping_;
}

void Gimbal::reset_inputs_locked() {
    targets_ = {};
    ++status_.input_generation;
    immediate_send_ = true;
}

bool Gimbal::submit_target(std::optional<std::int32_t> pan,
                           std::optional<std::int32_t> tilt,
                           std::optional<std::uint64_t> expected_generation) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_ || !status_.ready ||
        (expected_generation && *expected_generation != status_.input_generation))
        return false;
    const auto now = gimbal_monotonic_us();
    const std::array<std::optional<std::int32_t>, 2> inputs{pan, tilt};
    for (std::size_t axis = 0; axis < inputs.size(); ++axis) {
        if (!inputs[axis])
            continue;
        if (*inputs[axis] == 0 && targets_[axis].velocity != 0)
            immediate_send_ = true;
        targets_[axis] = {*inputs[axis], now};
    }
    wake_.notify_one();
    return true;
}

bool Gimbal::set_velocity(double pan, double tilt,
                          std::optional<std::uint64_t> generation) {
    const auto encoded_pan = gimbal_encode_speed(pan);
    const auto encoded_tilt = gimbal_encode_speed(tilt);
    return submit_target(encoded_pan, encoded_tilt, generation);
}

bool Gimbal::set_pan_velocity(double pan, std::optional<std::uint64_t> generation) {
    return submit_target(gimbal_encode_speed(pan), {}, generation);
}

bool Gimbal::set_tilt_velocity(double tilt, std::optional<std::uint64_t> generation) {
    return submit_target({}, gimbal_encode_speed(tilt), generation);
}

void Gimbal::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        reset_inputs_locked();
    }
    wake_.notify_one();
}

std::array<std::int32_t, 2> Gimbal::take_target(bool& immediate) {
    std::array<std::int32_t, 2> result{};
    bool expired = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& target : targets_) {
            if (target.velocity != 0 && now_us_ - target.updated_us >= kGimbalTargetTimeoutUs) {
                target = {};
                expired = true;
            }
        }
        if (expired) {
            ++status_.input_generation;
            immediate_send_ = true;
        }
        immediate = immediate_send_;
        immediate_send_ = false;
        if (status_.ready)
            result = {targets_[0].velocity, targets_[1].velocity};
    }
    if (expired)
        clear_pending();
    return result;
}

void Gimbal::open_serial() {
    fd_ = ::open(config_.device.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    termios options{};
    ::tcgetattr(fd_, &options);
    ::cfmakeraw(&options);
    options.c_cflag &= ~(CSIZE | PARENB | CSTOPB | CRTSCTS);
    options.c_cflag |= CS8 | CLOCAL | CREAD;
    options.c_iflag &= ~(IXON | IXOFF | IXANY);
    options.c_cc[VMIN] = 1;
    options.c_cc[VTIME] = 0;
    const auto speed = gimbal_serial_speed(config_.baud_rate);
    ::cfsetispeed(&options, speed);
    ::cfsetospeed(&options, speed);
    ::tcsetattr(fd_, TCSANOW, &options);
    ::tcflush(fd_, TCIOFLUSH);
    opened_us_ = now_us_;
}

void Gimbal::clear_pending() {
    pending_velocity_.reset();
    // 已部分发送的包保持完整；尚未发送的旧包可以直接丢弃。
    if (tx_offset_ == 0)
        tx_offset_ = kCommandSize;
}

void Gimbal::queue_velocity(std::int32_t pan, std::int32_t tilt) {
    pending_velocity_ = std::array<std::int32_t, 2>{pan, tilt};
    if (tx_offset_ == 0)
        tx_offset_ = kCommandSize;
}

void Gimbal::write_pending() {
    for (;;) {
        if (tx_offset_ == kCommandSize) {
            if (!pending_velocity_)
                return;
            tx_ = {};
            tx_[0] = 0xa5;
            tx_[1] = 0x5a;
            tx_[2] = 2;
            tx_[3] = 0x10;
            gimbal_write_le(tx_.data() + 4, static_cast<std::uint32_t>((*pending_velocity_)[0]), 4);
            gimbal_write_le(tx_.data() + 8, static_cast<std::uint32_t>((*pending_velocity_)[1]), 4);
            gimbal_write_le(tx_.data() + 12, gimbal_packet_crc(tx_.data() + 2, 10), 2);
            pending_velocity_.reset();
            tx_offset_ = 0;
        }
        const auto count = ::write(fd_, tx_.data() + tx_offset_, kCommandSize - tx_offset_);
        if (count <= 0)
            return;
        tx_offset_ += static_cast<std::size_t>(count);
        if (tx_offset_ != kCommandSize)
            return;
    }
}

void Gimbal::reset_rx() {
    rx_ = {};
    rx_size_ = 0;
    rx_state_ = RxState::WaitA5;
    rx_state_since_us_ = now_us_;
}

void Gimbal::expire_rx() {
    if (rx_state_ != RxState::WaitA5 && now_us_ - rx_state_since_us_ > kRxStateTimeoutUs)
        reset_rx();
}

void Gimbal::receive_heart(GimbalHeartState state) {
    bool reset;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto previous = status_.heart;
        const bool ready = state != GimbalHeartState::Fault;
        const bool new_input_boundary = previous != state &&
            (state == GimbalHeartState::Waiting || state == GimbalHeartState::CommandTimeout ||
             state == GimbalHeartState::ReceiveError);
        reset = status_.ready != ready || new_input_boundary;
        status_.ready = ready;
        status_.heart = state;
        if (reset)
            reset_inputs_locked();
    }
    last_heart_us_ = now_us_;
    heart_timed_out_ = false;
    if (reset)
        clear_pending();
}

void Gimbal::receive_byte(std::uint8_t byte) {
    auto next = rx_state_;
    bool valid = true;
    switch (rx_state_) {
    case RxState::WaitA5:
        if (byte != 0xa5)
            return;
        next = RxState::Wait5A;
        break;
    case RxState::Wait5A: valid = byte == 0x5a; next = RxState::Version; break;
    case RxState::Version: valid = byte == 2; next = RxState::Type; break;
    case RxState::Type: valid = byte == 0x20; next = RxState::Payload; break;
    case RxState::Payload:
        valid = byte <= static_cast<std::uint8_t>(GimbalHeartState::ReceiveError);
        next = RxState::Crc;
        break;
    case RxState::Crc: break;
    }
    if (!valid) {
        reset_rx();
        return;
    }
    rx_[rx_size_++] = byte;
    if (rx_size_ == kHeartSize) {
        const auto received = std::uint16_t(rx_[5]) | (std::uint16_t(rx_[6]) << 8);
        if (gimbal_packet_crc(rx_.data() + 2, 3) == received)
            receive_heart(static_cast<GimbalHeartState>(rx_[4]));
        reset_rx();
    } else if (next != rx_state_) {
        rx_state_ = next;
        rx_state_since_us_ = now_us_;
    }
}

void Gimbal::read_available() {
    std::array<std::uint8_t, 512> bytes{};
    const auto count = ::read(fd_, bytes.data(), bytes.size());
    for (ssize_t index = 0; index < count && !stopping(); ++index)
        receive_byte(bytes[static_cast<std::size_t>(index)]);
}

void Gimbal::check_heart_timeout() {
    const auto since = last_heart_us_ >= 0 ? last_heart_us_ : opened_us_;
    if (heart_timed_out_ || now_us_ - since < config_.heart_timeout_us)
        return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_.ready = false;
        status_.heart.reset();
        reset_inputs_locked();
    }
    clear_pending();
    heart_timed_out_ = true;
}

void Gimbal::run() noexcept {
    now_us_ = gimbal_monotonic_us();
    open_serial();
    while (!stopping()) {
        now_us_ = gimbal_monotonic_us();
        expire_rx();
        check_heart_timeout();
        read_available();
        now_us_ = gimbal_monotonic_us();
        bool immediate;
        const auto target = take_target(immediate);
        if (immediate || last_command_us_ < 0 ||
            now_us_ - last_command_us_ >= kGimbalCommandPeriodUs) {
            queue_velocity(target[0], target[1]);
            last_command_us_ = now_us_;
        }
        write_pending();
        std::unique_lock<std::mutex> lock(mutex_);
        wake_.wait_for(lock, std::chrono::milliseconds(2), [this] {
            return stopping_ || immediate_send_;
        });
    }
    clear_pending();
    queue_velocity(0, 0);
    write_pending();
    ::close(fd_);
}

}  // namespace lingmu
