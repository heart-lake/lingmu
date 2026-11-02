#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace lingmu {

// 与串口协议 v1 一致；ESP32 独立执行 100 ms 运动看门狗。
inline constexpr std::int64_t kGimbalCommandTimeoutUs = 100000;

struct GimbalConfig {
    std::string device;
    std::uint32_t baud_rate = 0;
    std::int64_t status_timeout_us = 0;
    std::int64_t reconnect_interval_us = 0;

    void validate() const;
};

enum class GimbalState : std::uint8_t {
    NotReady = 0, Ready = 1, Stopped = 2, Fault = 3
};

enum class GimbalReason : std::uint8_t {
    None = 0, ZeroCommand = 1, CommandTimeout = 2,
    SessionRequired = 3, LocalFault = 4
};

struct GimbalExecutionStatus {
    std::uint64_t session_id;
    std::uint32_t last_accepted_sequence;
    GimbalState state;
    GimbalReason reason;
};

struct GimbalStatus {
    bool ready = false;
    std::optional<GimbalExecutionStatus> execution;
};

// 主线程依次调用；真实串口在 process_io 中打开，握手后才接受运动。
class Gimbal {
public:
    explicit Gimbal(const GimbalConfig& config);
    ~Gimbal();
    Gimbal(const Gimbal&) = delete;
    Gimbal& operator=(const Gimbal&) = delete;

    // 返回一次性的输入清除请求：链路失效或新会话就绪。
    bool process_io(std::int64_t now_us);
    // true 仅表示本地接纳，不表示 ESP32 已确认或电机已完成运动。
    bool set_velocity(double pan_deg_s, double tilt_deg_s);
    void stop();
    GimbalStatus status() const { return status_; }

private:
    static constexpr std::size_t kPacketSize = 26;
    using Packet = std::array<std::uint8_t, kPacketSize>;
    enum class Phase { Disconnected, AwaitOffer, AwaitReady, Active };

    bool open_serial();
    void begin_handshake();
    void recover(const std::string& reason, bool close_port);
    void queue_packet(std::uint8_t type, std::uint64_t payload);
    void write_pending();
    void read_available();
    void receive_byte(std::uint8_t byte);
    bool receive_packet();
    void discard_rx_prefix();

    GimbalConfig config_;
    int fd_ = -1;
    Phase phase_ = Phase::Disconnected;
    GimbalStatus status_;
    bool input_reset_pending_ = false;
    std::int64_t now_us_ = -1;
    std::int64_t retry_since_us_ = -1;
    std::int64_t phase_since_us_ = 0;
    std::uint64_t request_id_ = 0;
    std::uint64_t session_id_ = 0;
    std::uint32_t next_sequence_ = 1;
    std::uint32_t last_sent_sequence_ = 0;
    std::uint32_t last_status_sequence_ = 0;
    Packet tx_{};
    std::size_t tx_offset_ = kPacketSize;
    std::int64_t tx_since_us_ = 0;
    std::optional<std::array<std::int32_t, 2>> pending_velocity_;
    Packet rx_{};
    // 保留读到各字节的时间，重同步后按新帧头判断候选超时。
    std::array<std::int64_t, kPacketSize> rx_times_{};
    std::size_t rx_size_ = 0;
};

}  // namespace lingmu
