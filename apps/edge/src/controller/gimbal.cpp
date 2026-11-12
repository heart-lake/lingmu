#include "gimbal.h"

#include <atomic>
#include <cerrno>
#include <chrono>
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
#include <utility>

namespace lingmu::controller {
namespace {

constexpr std::int64_t kRxStateTimeoutUs = 20000;
constexpr double kMillidegreesPerDegree = 1000.0;
std::atomic<Gimbal*> singleton{nullptr};
thread_local bool in_gimbal_worker = false;

std::int64_t monotonic_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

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

Gimbal& Gimbal::instance(const GimbalConfig& config) {
    static Gimbal gimbal(config);
    if (config.device != gimbal.config_.device ||
        config.baud_rate != gimbal.config_.baud_rate ||
        config.heart_timeout_us != gimbal.config_.heart_timeout_us ||
        config.reconnect_interval_us != gimbal.config_.reconnect_interval_us)
        throw std::logic_error("Gimbal singleton already initialized with different configuration");
    singleton.store(&gimbal, std::memory_order_release);
    return gimbal;
}

Gimbal& Gimbal::instance() {
    auto* gimbal = singleton.load(std::memory_order_acquire);
    if (!gimbal) throw std::logic_error("Gimbal singleton is not initialized");
    return *gimbal;
}

Gimbal::Gimbal(const GimbalConfig& config) : config_(config) {
    config_.validate();
    worker_ = std::thread(&Gimbal::run, this);
}

Gimbal::~Gimbal() {
    shutdown();
    singleton.store(nullptr, std::memory_order_release);
}

void Gimbal::shutdown() {
    if (in_gimbal_worker)
        throw std::logic_error("Gimbal shutdown cannot run in its communication callback");
    ErrorCallback callback;  // 锁释放后再销毁回调捕获的对象。
    std::lock_guard<std::mutex> shutdown_lock(shutdown_mutex_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ && !worker_.joinable()) return;
        stopping_ = true;
        status_.ready = false;
        status_.heart.reset();
        reset_inputs_locked();
    }
    wake_.notify_one();
    if (worker_.joinable()) worker_.join();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // 等待期间已在处理的心跳可能更新状态，join 后统一落为停用状态。
        status_.ready = false;
        status_.heart.reset();
        callback.swap(error_callback_);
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
    const auto now = monotonic_us();
    const std::array<std::optional<std::int32_t>, 2> inputs{pan, tilt};
    for (std::size_t axis = 0; axis < inputs.size(); ++axis) {
        if (!inputs[axis]) continue;
        if (*inputs[axis] == 0 && targets_[axis].velocity != 0)
            immediate_send_ = true;
        targets_[axis] = {*inputs[axis], now};
    }
    if (current_error_ && current_error_->code == GimbalErrorCode::TargetTimeout)
        current_error_.reset();
    wake_.notify_one();
    return true;
}

bool Gimbal::set_velocity(double pan, double tilt,
                          std::optional<std::uint64_t> generation) {
    // 两轴都验证完成才修改缓冲区，避免第二轴非法时留下半条目标。
    const auto encoded_pan = encode_speed(pan);
    const auto encoded_tilt = encode_speed(tilt);
    return submit_target(encoded_pan, encoded_tilt, generation);
}

bool Gimbal::set_pan_velocity(double pan, std::optional<std::uint64_t> generation) {
    return submit_target(encode_speed(pan), {}, generation);
}

bool Gimbal::set_tilt_velocity(double tilt, std::optional<std::uint64_t> generation) {
    return submit_target({}, encode_speed(tilt), generation);
}

void Gimbal::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        reset_inputs_locked();
        if (current_error_ && current_error_->code == GimbalErrorCode::TargetTimeout)
            current_error_.reset();
    }
    wake_.notify_one();
}

void Gimbal::set_error_callback(ErrorCallback callback) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) throw std::logic_error("Gimbal singleton is shut down");
        error_callback_.swap(callback);
        callback_changed_ = true;
    }
    wake_.notify_one();
}

void Gimbal::invoke_callback(const ErrorCallback& callback, const GimbalError& error) {
    if (!callback) return;
    try { callback(error); }
    catch (const std::exception& exception) {
        spdlog::error("Gimbal error callback threw: {}", exception.what());
    } catch (...) {
        spdlog::error("Gimbal error callback threw an unknown exception");
    }
}

void Gimbal::report_error(GimbalErrorCode code, const std::string& message) {
    ErrorCallback callback;
    GimbalError error;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        error = {code, status_, message};
        current_error_ = error;
        callback = error_callback_;
        callback_changed_ = false;
    }
    invoke_callback(callback, error);
}

void Gimbal::deliver_registered_error() {
    ErrorCallback callback;
    std::optional<GimbalError> error;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!callback_changed_) return;
        callback_changed_ = false;
        callback = error_callback_;
        error = current_error_;
    }
    if (error) invoke_callback(callback, *error);
}

std::array<std::int32_t, 2> Gimbal::take_target(bool& immediate, bool& expired) {
    std::array<std::int32_t, 2> result{};
    expired = false;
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
    if (expired) clear_pending();
    return result;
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
    last_heart_us_ = last_command_us_ = -1;
    opened_us_ = now_us_;
    heart_timeout_reported_ = false;
    reset_rx();
    spdlog::info("Gimbal v2 opened: device={}, baud_rate={}", config_.device, config_.baud_rate);
    return true;
}

void Gimbal::clear_pending() {
    pending_velocity_.reset();
    // 已部分发送的包保持完整；尚未发送的旧包可以直接丢弃。
    if (tx_offset_ == 0) tx_offset_ = kCommandSize;
}

void Gimbal::disconnect(const std::string& reason) {
    const bool notify = !connection_error_reported_;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (notify || status_.ready) reset_inputs_locked();
        status_.ready = false;
        status_.heart.reset();
    }
    clear_pending();
    tx_offset_ = kCommandSize;
    reset_rx();
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
    retry_since_us_ = now_us_;
    last_heart_us_ = opened_us_ = -1;
    connection_error_reported_ = true;
    if (notify) {
        spdlog::warn("Gimbal disconnected: {}", reason);
        report_error(GimbalErrorCode::Connection, reason);
    }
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
    bool reset = false;
    bool abnormal = false;
    bool restarted = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto previous = status_.heart;
        const bool ready = state != GimbalHeartState::Fault;
        abnormal = previous != state &&
            (state == GimbalHeartState::CommandTimeout ||
             state == GimbalHeartState::Fault || state == GimbalHeartState::ReceiveError);
        restarted = state == GimbalHeartState::Waiting && previous && previous != state;
        reset = status_.ready != ready || abnormal || restarted;
        status_.ready = ready;
        status_.heart = state;
        if (reset) reset_inputs_locked();
        if (current_error_ && current_error_->code != GimbalErrorCode::TargetTimeout &&
            state <= GimbalHeartState::Zero)
            current_error_.reset();
    }
    last_heart_us_ = now_us_;
    heart_timeout_reported_ = connection_error_reported_ = false;
    if (reset) clear_pending();
    if (abnormal) {
        const auto code = state == GimbalHeartState::CommandTimeout ? GimbalErrorCode::CommandTimeout :
            state == GimbalHeartState::Fault ? GimbalErrorCode::LocalFault : GimbalErrorCode::ReceiveError;
        report_error(code, "ESP32 heart reports state " + std::to_string(static_cast<unsigned>(state)));
    }
    if (restarted) report_error(GimbalErrorCode::DeviceReset, "ESP32 returned to waiting state");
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

void Gimbal::check_heart_timeout() {
    const auto since = last_heart_us_ >= 0 ? last_heart_us_ : opened_us_;
    if (since < 0 || heart_timeout_reported_ || now_us_ - since < config_.heart_timeout_us)
        return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_.ready = false;
        status_.heart.reset();
        reset_inputs_locked();
    }
    clear_pending();
    heart_timeout_reported_ = true;
    report_error(GimbalErrorCode::HeartTimeout, "ESP32 heart timed out");
}

void Gimbal::run() noexcept {
    in_gimbal_worker = true;
    try {
        while (!stopping()) {
            deliver_registered_error();
            now_us_ = monotonic_us();
            try {
                if (fd_ < 0 && (retry_since_us_ < 0 ||
                    now_us_ - retry_since_us_ >= config_.reconnect_interval_us)) {
                    if (!open_serial()) disconnect(std::strerror(errno));
                }
                if (fd_ >= 0) {
                    expire_rx();
                    // 先判断旧心跳是否超时，再处理本轮恢复，避免漏掉快速失联/恢复。
                    check_heart_timeout();
                    read_available();
                    // 用户回调可能耗时，不能用进入本轮前的时间判断目标仍然有效。
                    now_us_ = monotonic_us();
                    bool immediate = false;
                    bool expired = false;
                    auto target = take_target(immediate, expired);
                    if (immediate || last_command_us_ < 0 ||
                        now_us_ - last_command_us_ >= kGimbalCommandPeriodUs) {
                        queue_velocity(target[0], target[1]);
                        last_command_us_ = now_us_;
                    }
                    write_pending();
                    if (expired)
                        report_error(GimbalErrorCode::TargetTimeout, "control target update timed out");
                }
            } catch (const std::runtime_error& error) {
                disconnect(error.what());
            }
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait_for(lock, std::chrono::milliseconds(2), [this] {
                return stopping_ || callback_changed_ || (fd_ >= 0 && immediate_send_);
            });
        }
    } catch (const std::exception& error) {
        // 未预期的本地错误也不能逃出线程入口导致进程 terminate。
        try {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                stopping_ = true;
                status_.ready = false;
                reset_inputs_locked();
            }
            report_error(GimbalErrorCode::Connection, error.what());
        } catch (...) {}
    }
    if (fd_ >= 0) {
        try {
            clear_pending();
            queue_velocity(0, 0);
            write_pending();
        } catch (...) {}  // 本地写入失败仍关闭设备，C3 依靠独立看门狗停止。
        ::close(fd_);
        fd_ = -1;
    }
    in_gimbal_worker = false;
}

}  // namespace lingmu::controller
