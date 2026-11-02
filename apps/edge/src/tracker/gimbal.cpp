#include "gimbal.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <poll.h>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <sys/random.h>
#include <system_error>
#include <termios.h>
#include <unistd.h>

namespace lingmu {
namespace {

constexpr std::uint8_t kOpenSession = 0x01;
constexpr std::uint8_t kSessionOffer = 0x02;
constexpr std::uint8_t kConfirmSession = 0x03;
constexpr std::uint8_t kSetVelocity = 0x10;
constexpr std::uint8_t kStatus = 0x20;
constexpr std::size_t kSessionOffset = 4;
constexpr std::size_t kSequenceOffset = 12;
constexpr std::size_t kPayloadOffset = 16;
constexpr std::size_t kCrcOffset = 24;
constexpr std::int64_t kPacketTimeoutUs = 100000;  // 不完整报文最多保留 100 ms。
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

std::uint64_t read_le(const std::uint8_t* bytes, std::size_t count) {
    std::uint64_t value = 0;
    for (std::size_t index = 0; index < count; ++index)
        value |= std::uint64_t(bytes[index]) << (8 * index);
    return value;
}

void write_le(std::uint8_t* bytes, std::uint64_t value, std::size_t count) {
    for (std::size_t index = 0; index < count; ++index)
        bytes[index] = static_cast<std::uint8_t>(value >> (8 * index));
}

// CRC-16/IBM-3740：poly=0x1021，init=0xffff，不反转、不作结果异或。
std::uint16_t packet_crc(const std::uint8_t* bytes) {
    std::uint16_t crc = 0xffff;
    for (std::size_t index = 2; index < kCrcOffset; ++index) {
        crc ^= std::uint16_t(bytes[index]) << 8;
        for (int bit = 0; bit < 8; ++bit)
            crc = static_cast<std::uint16_t>(
                (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
    return crc;
}

std::int32_t encode_speed(double degrees_per_second) {
    const auto scaled = std::round(
        degrees_per_second * kMillidegreesPerDegree);
    if (!std::isfinite(scaled) ||
        scaled < std::numeric_limits<std::int32_t>::min() ||
        scaled > std::numeric_limits<std::int32_t>::max())
        throw std::invalid_argument("gimbal velocity cannot be encoded");
    return static_cast<std::int32_t>(scaled);
}

bool valid_state(std::uint8_t state, std::uint8_t reason) {
    const auto value = static_cast<GimbalState>(state);
    const auto cause = static_cast<GimbalReason>(reason);
    return (value == GimbalState::NotReady &&
            cause == GimbalReason::SessionRequired) ||
        (value == GimbalState::Ready && cause == GimbalReason::None) ||
        (value == GimbalState::Stopped &&
         (cause == GimbalReason::ZeroCommand ||
          cause == GimbalReason::CommandTimeout)) ||
        (value == GimbalState::Fault && cause == GimbalReason::LocalFault);
}

}  // namespace

void GimbalConfig::validate() const {
    if (device.empty() || device.front() != '/' ||
        device.find('\0') != std::string::npos)
        throw std::invalid_argument("gimbal.device: expected an absolute path");
    serial_speed(baud_rate);
    if (status_timeout_us <= 0 || reconnect_interval_us <= 0)
        throw std::invalid_argument("gimbal timeouts must be positive");
}

Gimbal::Gimbal(const GimbalConfig& config) : config_(config) {
    config_.validate();
}

Gimbal::~Gimbal() {
    if (fd_ >= 0) ::close(fd_);
}

bool Gimbal::open_serial() {
    fd_ = ::open(config_.device.c_str(),
                 O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd_ < 0) return false;
    termios options{};
    if (::tcgetattr(fd_, &options) < 0) return false;
    ::cfmakeraw(&options);
    options.c_cflag &= ~(CSIZE | PARENB | CSTOPB | CRTSCTS);
    options.c_cflag |= CS8 | CLOCAL | CREAD;  // 8N1，无硬件流控。
    options.c_iflag &= ~(IXON | IXOFF | IXANY);
    options.c_cc[VMIN] = 1;
    options.c_cc[VTIME] = 0;
    const auto speed = serial_speed(config_.baud_rate);
    if (::cfsetispeed(&options, speed) < 0 ||
        ::cfsetospeed(&options, speed) < 0 ||
        ::tcsetattr(fd_, TCSANOW, &options) < 0 ||
        ::tcflush(fd_, TCIOFLUSH) < 0)
        return false;
    spdlog::info("Gimbal serial opened: device={}, baud_rate={}",
                 config_.device, config_.baud_rate);
    return true;
}

void Gimbal::recover(const std::string& reason, bool close_port) {
    spdlog::warn("Gimbal not ready: {}", reason);
    if (status_.ready || phase_ == Phase::Active)
        input_reset_pending_ = true;
    status_ = {};
    phase_ = Phase::Disconnected;
    pending_velocity_.reset();
    tx_offset_ = kPacketSize;
    rx_size_ = 0;
    if (close_port && fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    // 串口错误后限频重开；协议超时保留端口并重新握手。
    retry_since_us_ = close_port ? now_us_ : -1;
}

void Gimbal::begin_handshake() {
    do {
        const auto count = ::getrandom(&request_id_, sizeof(request_id_),
                                       GRND_NONBLOCK);
        if (count != static_cast<ssize_t>(sizeof(request_id_)))
            throw std::system_error(count < 0 ? errno : EIO,
                std::generic_category(), "getrandom gimbal request_id");
    } while (request_id_ == 0);
    session_id_ = 0;
    next_sequence_ = 1;
    last_sent_sequence_ = 0;
    last_status_sequence_ = 0;
    status_ = {};
    phase_ = Phase::AwaitOffer;
    phase_since_us_ = now_us_;
    queue_packet(kOpenSession, request_id_);
    spdlog::debug("Gimbal requesting session: request_id={}", request_id_);
}

void Gimbal::queue_packet(std::uint8_t type, std::uint64_t payload) {
    tx_ = {};
    tx_[0] = 0xa5;
    tx_[1] = 0x5a;
    tx_[2] = 1;  // 串口协议版本。
    tx_[3] = type;
    write_le(tx_.data() + kSessionOffset, session_id_, 8);
    const auto sequence = type == kSetVelocity ? next_sequence_++ : 0;
    write_le(tx_.data() + kSequenceOffset, sequence, 4);
    write_le(tx_.data() + kPayloadOffset, payload, 8);
    write_le(tx_.data() + kCrcOffset, packet_crc(tx_.data()), 2);
    tx_offset_ = 0;
    tx_since_us_ = now_us_;
}

void Gimbal::write_pending() {
    // 每次最多写两个报文：完成上一条的尾部，再尝试本周期的最新目标。
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (tx_offset_ == kPacketSize) {
            if (!pending_velocity_ || !status_.ready) return;
            if (next_sequence_ == std::numeric_limits<std::uint32_t>::max()) {
                recover("command sequence exhausted", false);
                return;
            }
            const auto speed = *pending_velocity_;
            pending_velocity_.reset();
            const auto payload = std::uint64_t(std::uint32_t(speed[0])) |
                (std::uint64_t(std::uint32_t(speed[1])) << 32);
            queue_packet(kSetVelocity, payload);
        }
        const auto count = ::write(fd_, tx_.data() + tx_offset_,
                                    kPacketSize - tx_offset_);
        if (count < 0) {
            if (errno == EAGAIN || errno == EINTR) return;
            throw std::system_error(errno, std::generic_category(),
                                    "write gimbal serial");
        }
        if (count == 0) return;
        tx_offset_ += static_cast<std::size_t>(count);
        if (tx_offset_ != kPacketSize) return;
        if (tx_[3] == kSetVelocity)
            last_sent_sequence_ = static_cast<std::uint32_t>(
                read_le(tx_.data() + kSequenceOffset, 4));
    }
}

void Gimbal::discard_rx_prefix() {
    std::move(rx_.begin() + 1, rx_.begin() + rx_size_, rx_.begin());
    std::move(rx_times_.begin() + 1, rx_times_.begin() + rx_size_,
              rx_times_.begin());
    --rx_size_;
}

void Gimbal::receive_byte(std::uint8_t byte) {
    rx_times_[rx_size_] = now_us_;
    rx_[rx_size_++] = byte;
    while (rx_size_ > 0 && (rx_[0] != 0xa5 ||
            (rx_size_ > 1 && rx_[1] != 0x5a)))
        discard_rx_prefix();
    if (rx_size_ != kPacketSize) return;
    if (receive_packet()) {
        rx_size_ = 0;
        return;
    }
    // 坏候选只丢起点，保留可能已经到达的下一帧头。
    discard_rx_prefix();
    while (rx_size_ > 0 && (rx_[0] != 0xa5 ||
            (rx_size_ > 1 && rx_[1] != 0x5a)))
        discard_rx_prefix();
}

bool Gimbal::receive_packet() {
    if (rx_[2] != 1 || read_le(rx_.data() + kCrcOffset, 2) !=
            packet_crc(rx_.data()))
        return false;
    const auto session = read_le(rx_.data() + kSessionOffset, 8);
    const auto sequence = static_cast<std::uint32_t>(
        read_le(rx_.data() + kSequenceOffset, 4));
    if (rx_[3] == kSessionOffer) {
        if (session == 0 || sequence != 0) return false;
        if (phase_ != Phase::AwaitOffer || tx_offset_ != kPacketSize ||
            read_le(rx_.data() + kPayloadOffset, 8) != request_id_)
            return true;
        session_id_ = session;
        phase_ = Phase::AwaitReady;
        phase_since_us_ = now_us_;
        queue_packet(kConfirmSession, request_id_);
        return true;
    }
    // STATUS 偏移 20/21 为状态和原因，22/23 为必须保持零的保留字节。
    if (rx_[3] != kStatus || sequence == 0 || rx_[22] != 0 ||
        rx_[23] != 0 || !valid_state(rx_[20], rx_[21]))
        return false;
    const GimbalExecutionStatus execution{
        session,
        static_cast<std::uint32_t>(read_le(rx_.data() + kPayloadOffset, 4)),
        static_cast<GimbalState>(rx_[20]),
        static_cast<GimbalReason>(rx_[21])};
    if (session == 0) {
        if (execution.last_accepted_sequence != 0 ||
            execution.state == GimbalState::Ready ||
            execution.reason == GimbalReason::ZeroCommand)
            return false;
        if (phase_ == Phase::Active || phase_ == Phase::AwaitReady)
            recover("ESP32 lost its session", false);
        status_.execution = execution;
        return true;
    }
    if ((phase_ != Phase::AwaitReady && phase_ != Phase::Active) ||
        (phase_ == Phase::AwaitReady && tx_offset_ != kPacketSize))
        return true;
    if (session != session_id_ || sequence <= last_status_sequence_ ||
        execution.last_accepted_sequence > last_sent_sequence_ ||
        (status_.execution && execution.last_accepted_sequence <
            status_.execution->last_accepted_sequence))
        return true;
    last_status_sequence_ = sequence;
    status_.execution = execution;
    if (phase_ == Phase::AwaitReady) {
        if (execution.state != GimbalState::Ready ||
            execution.last_accepted_sequence != 0)
            return true;
        phase_ = Phase::Active;
        status_.ready = true;
        input_reset_pending_ = true;
        spdlog::info("Gimbal ready: session_id={}", session_id_);
    }
    if (phase_ != Phase::Active) return true;
    if (execution.state != GimbalState::Ready &&
        !(execution.state == GimbalState::Stopped &&
          execution.reason == GimbalReason::ZeroCommand)) {
        recover("ESP32 reported stop, fault or not-ready", false);
        status_.execution = execution;
        return true;
    }
    phase_since_us_ = now_us_;
    if (sequence == std::numeric_limits<std::uint32_t>::max())
        recover("status sequence exhausted", false);
    return true;
}

void Gimbal::read_available() {
    pollfd descriptor{fd_, POLLIN, 0};
    const auto result = ::poll(&descriptor, 1, 0);
    if (result < 0 && errno == EINTR) return;
    if (result < 0 || descriptor.revents & (POLLERR | POLLHUP | POLLNVAL))
        throw std::runtime_error("gimbal serial disconnected");
    if (!(descriptor.revents & POLLIN)) return;
    // 有界读取，避免串口持续输入占住整个控制周期。
    std::array<std::uint8_t, 512> bytes{};
    const auto count = ::read(fd_, bytes.data(), bytes.size());
    if (count < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (count <= 0)
        throw std::runtime_error("read gimbal serial failed");
    for (ssize_t index = 0; index < count; ++index)
        receive_byte(bytes[static_cast<std::size_t>(index)]);
}

bool Gimbal::process_io(std::int64_t now_us) {
    if (now_us < 0 || now_us < now_us_)
        throw std::invalid_argument("gimbal time must not move backwards");
    now_us_ = now_us;
    if (rx_size_ > 0 && now_us_ - rx_times_[0] >= kPacketTimeoutUs)
        rx_size_ = 0;
    if (phase_ != Phase::Disconnected &&
        (now_us_ - phase_since_us_ >= config_.status_timeout_us ||
         (tx_offset_ < kPacketSize &&
          now_us_ - tx_since_us_ >= kPacketTimeoutUs)))
        recover("handshake, status or write timed out", false);
    try {
        if (phase_ == Phase::Disconnected &&
            (retry_since_us_ < 0 || now_us_ - retry_since_us_ >=
                config_.reconnect_interval_us)) {
            if (fd_ < 0 && !open_serial()) {
                recover(std::string("open/configure serial: ") +
                            std::strerror(errno), true);
            } else {
                begin_handshake();
            }
        }
        if (phase_ != Phase::Disconnected) {
            write_pending();
            read_available();
            write_pending();
        }
    } catch (const std::runtime_error& error) {
        recover(error.what(), true);
    }
    const auto reset = input_reset_pending_;
    input_reset_pending_ = false;
    return reset;
}

bool Gimbal::set_velocity(double pan_deg_s, double tilt_deg_s) {
    const std::array<std::int32_t, 2> speed{
        encode_speed(pan_deg_s), encode_speed(tilt_deg_s)};
    if (!status_.ready) return false;
    pending_velocity_ = speed;
    // 尚未写出任何字节的旧运动包可以直接替换；部分写出的必须先完成。
    if (tx_offset_ == 0 && tx_[3] == kSetVelocity) {
        tx_offset_ = kPacketSize;
    }
    try {
        write_pending();
    } catch (const std::system_error& error) {
        recover(error.what(), true);
    }
    return status_.ready;
}

void Gimbal::stop() {
    pending_velocity_.reset();
    if (status_.ready) set_velocity(0, 0);
}

}  // namespace lingmu
