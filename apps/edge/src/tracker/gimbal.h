#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace lingmu::tracker {

inline constexpr std::int64_t kGimbalCommandPeriodUs = 20000;
inline constexpr std::int64_t kGimbalTargetTimeoutUs = 100000;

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
    std::uint64_t input_generation = 0;  // 本地旧输入失效版本，不进入串口报文。
};

enum class GimbalErrorCode {
    Connection, HeartTimeout, CommandTimeout, LocalFault, ReceiveError,
    TargetTimeout, DeviceReset
};

struct GimbalError {
    GimbalErrorCode code;
    GimbalStatus status;
    std::string message;
};

// 策略访问云台的抽象接口；生产实现是下方的串口 Gimbal，测试提供 Fake。
class IGimbal {
public:
    virtual ~IGimbal() = default;

    // 仅更新最新目标；true 不表示已发出、已获 C3 确认或已完成运动。
    // expected_generation 可用于拒绝跨失联/恢复或输入超时计算出的旧目标。
    virtual bool set_velocity(double pan_deg_s, double tilt_deg_s,
        std::optional<std::uint64_t> expected_generation) = 0;
    virtual GimbalStatus status() const = 0;
};

// 内部线程独占串口；公共控制、状态和回调注册接口通过互斥锁保护。
// 非零目标须持续更新；每个轴超过目标有效期未更新时独立清零。
class Gimbal : public IGimbal {
public:
    using ErrorCallback = std::function<void(const GimbalError&)>;

    // 首次调用以 config 创建进程内唯一实例并启动线程；后续配置须相同。
    static Gimbal& instance(const GimbalConfig& config);
    // 获取已初始化的实例；初始化之前调用会抛出 logic_error。
    static Gimbal& instance();
    Gimbal(const Gimbal&) = delete;
    Gimbal& operator=(const Gimbal&) = delete;
    Gimbal(Gimbal&&) = delete;
    Gimbal& operator=(Gimbal&&) = delete;

    // 可提前停用：尝试发送零速度、关闭串口并回收线程，可重复调用。
    // 正常退出由单例析构自动执行；停用后不能重启，不可从回调中调用。
    void shutdown();

    // 仅更新最新目标；true 不表示已发出、已获 C3 确认或已完成运动。
    // expected_generation 可用于拒绝跨失联/恢复或输入超时计算出的旧目标。
    bool set_velocity(double pan_deg_s, double tilt_deg_s,
                      std::optional<std::uint64_t> expected_generation = {}) override;
    bool set_pan_velocity(double pan_deg_s,
                          std::optional<std::uint64_t> expected_generation = {});
    bool set_tilt_velocity(double tilt_deg_s,
                           std::optional<std::uint64_t> expected_generation = {});
    // 清零缓冲区并唤醒线程尝试发送；不等待机械停稳。
    void stop();
    GimbalStatus status() const override;
    // 回调在通信线程锁外执行，须短时、非阻塞；抛出的异常会被捕获。
    // 替换回调不等待在途旧回调；shutdown 完成后不会再回调。
    // 注册时若仍有当前异常，通信线程会补发该异常；正常周期心跳不回调。
    // 停用后注册会抛出 logic_error。
    void set_error_callback(ErrorCallback callback);

private:
    explicit Gimbal(const GimbalConfig& config);
    ~Gimbal();

    static constexpr std::size_t kCommandSize = 14;
    static constexpr std::size_t kHeartSize = 7;
    using Command = std::array<std::uint8_t, kCommandSize>;
    enum class RxState { WaitA5, Wait5A, Version, Type, Payload, Crc };
    struct AxisTarget {
        std::int32_t velocity = 0;
        std::int64_t updated_us = -1;
    };

    bool submit_target(std::optional<std::int32_t> pan,
                       std::optional<std::int32_t> tilt,
                       std::optional<std::uint64_t> expected_generation);
    void run() noexcept;
    bool stopping() const;
    void reset_inputs_locked();
    std::array<std::int32_t, 2> take_target(bool& immediate, bool& expired);
    void report_error(GimbalErrorCode code, const std::string& message);
    void deliver_registered_error();
    static void invoke_callback(const ErrorCallback& callback, const GimbalError& error);
    void check_heart_timeout();

    bool open_serial();
    void disconnect(const std::string& reason);
    void clear_pending();
    void queue_velocity(std::int32_t pan, std::int32_t tilt);
    void write_pending();
    void read_available();
    void receive_byte(std::uint8_t byte);
    void reset_rx();
    void expire_rx();
    void receive_heart(GimbalHeartState state);

    GimbalConfig config_;
    // 串行化多方发起的 shutdown/join。
    std::mutex shutdown_mutex_;
    // 以下状态由公共接口和通信线程共享，只在 mutex_ 内访问。
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
    bool immediate_send_ = false;
    bool callback_changed_ = false;
    GimbalStatus status_;
    std::array<AxisTarget, 2> targets_{};
    ErrorCallback error_callback_;
    std::optional<GimbalError> current_error_;

    // 以下串口和协议状态仅由通信线程访问。
    int fd_ = -1;
    bool connection_error_reported_ = false;
    bool heart_timeout_reported_ = false;
    std::int64_t now_us_ = -1;
    std::int64_t retry_since_us_ = -1;
    std::int64_t opened_us_ = -1;
    std::int64_t last_heart_us_ = -1;
    std::int64_t last_command_us_ = -1;
    Command tx_{};
    std::size_t tx_offset_ = kCommandSize;
    std::optional<std::array<std::int32_t, 2>> pending_velocity_;
    std::array<std::uint8_t, kHeartSize> rx_{};
    std::size_t rx_size_ = 0;
    RxState rx_state_ = RxState::WaitA5;
    std::int64_t rx_state_since_us_ = 0;
    std::thread worker_;
};

}  // namespace lingmu::tracker
