#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace lingmu {

inline constexpr std::int64_t kGimbalCommandPeriodUs = 20000;
inline constexpr std::int64_t kGimbalTargetTimeoutUs = 100000;

struct GimbalConfig {
    std::string device;
    std::uint32_t baud_rate = 0;
    std::int64_t heart_timeout_us = 0;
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

struct GimbalAxisTarget {
    std::int32_t velocity = 0;
    std::int64_t updated_us = -1;
};

// 内部线程独占串口，按协议周期发送当前目标。
// 非零目标须持续更新；每个轴超过目标有效期未更新时独立清零。
class Gimbal {
public:
    // 首次调用以 config 创建进程内唯一实例并启动线程。
    static Gimbal& instance(const GimbalConfig& config);
    Gimbal(const Gimbal&) = delete;
    Gimbal& operator=(const Gimbal&) = delete;
    Gimbal(Gimbal&&) = delete;
    Gimbal& operator=(Gimbal&&) = delete;

    // 可提前停用：尝试发送零速度、关闭串口并回收线程，可重复调用。
    // 正常退出由单例析构自动执行；停用后不能重启。
    void shutdown();

    // 仅更新最新目标；true 不表示已发出、已获 C3 确认或已完成运动。
    // expected_generation 拒绝跨首次就绪或输入清空边界计算出的旧目标。
    bool set_velocity(double pan_deg_s, double tilt_deg_s,
                      std::optional<std::uint64_t> expected_generation = {});
    bool set_pan_velocity(double pan_deg_s,
                          std::optional<std::uint64_t> expected_generation = {});
    bool set_tilt_velocity(double tilt_deg_s,
                           std::optional<std::uint64_t> expected_generation = {});
    // 清零缓冲区并唤醒线程尝试发送；不等待机械停稳。
    void stop();
    GimbalStatus status() const;

private:
    explicit Gimbal(const GimbalConfig& config);
    ~Gimbal();

    static constexpr std::size_t kCommandSize = 14;
    static constexpr std::size_t kHeartSize = 7;
    using Command = std::array<std::uint8_t, kCommandSize>;
    enum class RxState { WaitA5, Wait5A, Version, Type, Payload, Crc };

    bool submit_target(std::optional<std::int32_t> pan,
                       std::optional<std::int32_t> tilt,
                       std::optional<std::uint64_t> expected_generation);
    void run() noexcept;
    bool stopping() const;
    void reset_inputs_locked();
    std::array<std::int32_t, 2> take_target(bool& immediate);
    void check_heart_timeout();

    void open_serial();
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
    GimbalStatus status_;
    std::array<GimbalAxisTarget, 2> targets_{};

    // 以下串口和协议状态仅由通信线程访问。
    int fd_ = -1;
    bool heart_timed_out_ = false;
    std::int64_t now_us_ = -1;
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

}  // namespace lingmu
