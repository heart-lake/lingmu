#include "gimbal.h"

#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <poll.h>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <system_error>
#include <termios.h>
#include <unistd.h>

namespace lingmu {
namespace {

constexpr std::int64_t kRxStateTimeoutUs = 20000;
constexpr double kMillidegreesPerDegree = 1000.0;

speed_t serial_speed(std::uint32_t baud_rate) {
    switch (baud_rate) {
    case 9600: return B9600;
    case 19200: return B19200;
    case 38400: return B38400;
    case 57600: return B57600;
    case 115200: return B115200;
    case 230400: return B230400;
    default: throw std::invalid_argument("gimbal.baud_rate: unsupported rate");
    }
}

void write_le(std::uint8_t* bytes, std::uint32_t value, std::size_t count) {
    for (std::size_t index = 0; index < count; ++index)
        bytes[index] = static_cast<std::uint8_t>(value >> (8 * index));
}

std::uint16_t packet_crc(const std::uint8_t* bytes, std::size_t length) {
    std::uint16_t crc = 0xffff;
    for (std::size_t index = 0; index < length; ++index) {
        crc ^= std::uint16_t(bytes[index]) << 8;
        for (int bit = 0; bit < 8; ++bit)
            crc = static_cast<std::uint16_t>(
                (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
    return crc;
}

std::int32_t encode_speed(double degrees_per_second) {
    const auto scaled = std::round(degrees_per_second * kMillidegreesPerDegree);
    if (!std::isfinite(scaled) ||
        scaled < std::numeric_limits<std::int32_t>::min() ||
        scaled > std::numeric_limits<std::int32_t>::max())
        throw std::invalid_argument("gimbal velocity cannot be encoded");
    return static_cast<std::int32_t>(scaled);
}

}  // namespace

void GimbalConfig::validate() const {
    if (device.empty() || device.front() != '/' || device.find('\0') != std::string::npos)
        throw std::invalid_argument("gimbal.device: expected an absolute path");
    serial_speed(baud_rate);
    if (heart_timeout_us <= 0 || reconnect_interval_us <= 0)
        throw std::invalid_argument("gimbal timeouts must be positive");
}

Gimbal::Gimbal(const GimbalConfig& config) : config_(config) { config_.validate(); }

Gimbal::~Gimbal() {
    if (fd_ >= 0) ::close(fd_);
}

bool Gimbal::open_serial() {
    fd_ = ::open(config_.device.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd_ < 0) return false;
    termios options{};
    if (::tcgetattr(fd_, &options) < 0) return false;
    ::cfmakeraw(&options);
    options.c_cflag &= ~(CSIZE | PARENB | CSTOPB | CRTSCTS);
    options.c_cflag |= CS8 | CLOCAL | CREAD;
    options.c_iflag &= ~(IXON | IXOFF | IXANY);
    options.c_cc[VMIN] = 1;
    options.c_cc[VTIME] = 0;
    const auto speed = serial_speed(config_.baud_rate);
    if (::cfsetispeed(&options, speed) < 0 || ::cfsetospeed(&options, speed) < 0 ||
        ::tcsetattr(fd_, TCSANOW, &options) < 0 || ::tcflush(fd_, TCIOFLUSH) < 0)
        return false;
    last_heart_us_ = last_zero_us_ = -1;
    reset_rx();
    spdlog::info("Gimbal v2 opened: device={}, baud_rate={}", config_.device, config_.baud_rate);
    return true;
}

void Gimbal::clear_target() {
    pending_velocity_.reset();
    // 已部分发送的包保持完整；尚未发送的旧包可以直接丢弃。
    if (tx_offset_ == 0) tx_offset_ = kCommandSize;
}

void Gimbal::disconnect(const std::string& reason) {
    spdlog::warn("Gimbal disconnected: {}", reason);
    if (status_.ready) input_reset_pending_ = true;
    status_ = {};
    clear_target();
    tx_offset_ = kCommandSize;
    reset_rx();
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
    retry_since_us_ = now_us_;
}

void Gimbal::queue_velocity(std::int32_t pan, std::int32_t tilt) {
    pending_velocity_ = std::array<std::int32_t, 2>{pan, tilt};
    if (tx_offset_ == 0) tx_offset_ = kCommandSize;
}

void Gimbal::write_pending() {
    while (fd_ >= 0) {
        if (tx_offset_ == kCommandSize) {
            if (!pending_velocity_) return;
            tx_ = {};
            tx_[0] = 0xa5;
            tx_[1] = 0x5a;
            tx_[2] = 2;
            tx_[3] = 0x10;
            write_le(tx_.data() + 4, static_cast<std::uint32_t>((*pending_velocity_)[0]), 4);
            write_le(tx_.data() + 8, static_cast<std::uint32_t>((*pending_velocity_)[1]), 4);
            write_le(tx_.data() + 12, packet_crc(tx_.data() + 2, 10), 2);
            pending_velocity_.reset();
            tx_offset_ = 0;
        }
        const auto count = ::write(fd_, tx_.data() + tx_offset_, kCommandSize - tx_offset_);
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
        if (count <= 0)
            throw std::system_error(count < 0 ? errno : EIO,
                                    std::generic_category(), "write gimbal command");
        tx_offset_ += static_cast<std::size_t>(count);
        if (tx_offset_ != kCommandSize) return;
    }
}

void Gimbal::reset_rx() {
    rx_ = {};
    rx_size_ = 0;
    rx_state_ = RxState::WaitA5;
    rx_state_since_us_ = now_us_;
}

void Gimbal::expire_rx() {
    if (now_us_ - rx_state_since_us_ > kRxStateTimeoutUs) reset_rx();
}

void Gimbal::receive_heart(GimbalHeartState state) {
    const bool was_ready = status_.ready;
    status_.heart = state;
    last_heart_us_ = now_us_;
    status_.ready = state != GimbalHeartState::Fault;
    if (was_ready != status_.ready) {
        clear_target();
        input_reset_pending_ = true;
        spdlog::info("Gimbal heart: state={}, ready={}",
                     static_cast<unsigned>(state), status_.ready);
    }
}

void Gimbal::receive_byte(std::uint8_t byte) {
    auto next = rx_state_;
    bool valid = true;
    switch (rx_state_) {
    case RxState::WaitA5:
        if (byte != 0xa5) return;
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
    if (!valid) { reset_rx(); return; }
    rx_[rx_size_++] = byte;
    if (rx_size_ == kHeartSize) {
        const auto received = std::uint16_t(rx_[5]) | (std::uint16_t(rx_[6]) << 8);
        if (packet_crc(rx_.data() + 2, 3) == received)
            receive_heart(static_cast<GimbalHeartState>(rx_[4]));
        reset_rx();
    } else if (next != rx_state_) {
        rx_state_ = next;
        rx_state_since_us_ = now_us_;
    }
}

void Gimbal::read_available() {
    pollfd descriptor{fd_, POLLIN, 0};
    const auto result = ::poll(&descriptor, 1, 0);
    if (result < 0 && errno == EINTR) return;
    if (result < 0 || descriptor.revents & (POLLERR | POLLHUP | POLLNVAL))
        throw std::runtime_error("gimbal serial disconnected");
    if (!(descriptor.revents & POLLIN)) return;
    std::array<std::uint8_t, 512> bytes{};
    const auto count = ::read(fd_, bytes.data(), bytes.size());
    if (count < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (count <= 0) throw std::runtime_error("read gimbal heart failed");
    for (ssize_t index = 0; index < count; ++index)
        receive_byte(bytes[static_cast<std::size_t>(index)]);
}

bool Gimbal::process_io(std::int64_t now_us) {
    if (now_us < 0 || now_us < now_us_)
        throw std::invalid_argument("gimbal time must not move backwards");
    now_us_ = now_us;
    expire_rx();
    if (last_heart_us_ >= 0 && now_us_ - last_heart_us_ >= config_.heart_timeout_us) {
        status_ = {};
        last_heart_us_ = -1;
        clear_target();
        input_reset_pending_ = true;
        last_zero_us_ = -1;
    }
    try {
        if (fd_ < 0 && (retry_since_us_ < 0 ||
            now_us_ - retry_since_us_ >= config_.reconnect_interval_us)) {
            if (!open_serial()) disconnect(std::strerror(errno));
        }
        if (fd_ >= 0) {
            read_available();
            if (!status_.ready && (last_zero_us_ < 0 ||
                now_us_ - last_zero_us_ >= kGimbalCommandPeriodUs)) {
                queue_velocity(0, 0);
                last_zero_us_ = now_us_;
            }
            write_pending();
        }
    } catch (const std::runtime_error& error) {
        disconnect(error.what());
    }
    const bool reset = input_reset_pending_;
    input_reset_pending_ = false;
    return reset;
}

bool Gimbal::set_velocity(double pan_deg_s, double tilt_deg_s) {
    const auto pan = encode_speed(pan_deg_s);
    const auto tilt = encode_speed(tilt_deg_s);
    if (!status_.ready) return false;
    queue_velocity(pan, tilt);
    try { write_pending(); }
    catch (const std::runtime_error& error) { disconnect(error.what()); }
    return status_.ready;
}

void Gimbal::stop() {
    clear_target();
    if (fd_ < 0) return;
    queue_velocity(0, 0);
    try { write_pending(); }
    catch (const std::runtime_error& error) { disconnect(error.what()); }
}

}  // namespace lingmu
