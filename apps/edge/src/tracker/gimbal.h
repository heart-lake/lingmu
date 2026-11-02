#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace lingmu {

inline constexpr std::int64_t kGimbalCommandTimeoutUs = 100000;
inline constexpr std::int64_t kGimbalCommandPeriodUs = 20000;

struct GimbalConfig {
    std::string device;
    std::uint32_t baud_rate = 0;
    std::int64_t heart_timeout_us = 0;
    std::int64_t reconnect_interval_us = 0;

    void validate() const;
};

// 对应 heart 唯一的业务字段；不是测得的机械状态。
enum class GimbalHeartState : std::uint8_t {
    Waiting = 0, Active = 1, Zero = 2, CommandTimeout = 3, Fault = 4, ReceiveError = 5
};

struct GimbalStatus {
    bool ready = false;
    std::optional<GimbalHeartState> heart;
};

// 主线程依次调用。process_io 处理 heart 和失联期间的零目标，
// 正常 command 由每个新控制周期的 set_velocity 提交，不后台重复旧非零目标。
class Gimbal {
public:
    explicit Gimbal(const GimbalConfig& config);
    ~Gimbal();
    Gimbal(const Gimbal&) = delete;
    Gimbal& operator=(const Gimbal&) = delete;

    // 首次就绪、失联、故障及恢复时返回一次输入清除请求。
    bool process_io(std::int64_t now_us);
    // true 只表示本地接纳当前目标；heart 不逐条确认 command。
    bool set_velocity(double pan_deg_s, double tilt_deg_s);
    void stop();
    GimbalStatus status() const { return status_; }

private:
    static constexpr std::size_t kCommandSize = 14;
    static constexpr std::size_t kHeartSize = 7;
    using Command = std::array<std::uint8_t, kCommandSize>;
    enum class RxState { WaitA5, Wait5A, Version, Type, Payload, Crc };

    bool open_serial();
    void disconnect(const std::string& reason);
    void clear_target();
    void queue_velocity(std::int32_t pan, std::int32_t tilt);
    void write_pending();
    void read_available();
    void receive_byte(std::uint8_t byte);
    void reset_rx();
    void expire_rx();
    void receive_heart(GimbalHeartState state);

    GimbalConfig config_;
    int fd_ = -1;
    GimbalStatus status_;
    bool input_reset_pending_ = false;
    std::int64_t now_us_ = -1;
    std::int64_t retry_since_us_ = -1;
    std::int64_t last_heart_us_ = -1;
    std::int64_t last_zero_us_ = -1;
    Command tx_{};
    std::size_t tx_offset_ = kCommandSize;
    std::optional<std::array<std::int32_t, 2>> pending_velocity_;
    std::array<std::uint8_t, kHeartSize> rx_{};
    std::size_t rx_size_ = 0;
    RxState rx_state_ = RxState::WaitA5;
    std::int64_t rx_state_since_us_ = 0;
};

}  // namespace lingmu
