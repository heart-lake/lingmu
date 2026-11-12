#pragma once

#include "control_math.h"
#include "control_channel.h"
#include "control_strategy.h"
#include "config.h"
#include "dds_detection_subscriber.h"
#include "DetectionResult.hpp"
#include "gimbal.h"
#include "peer_connection.h"
#include "signaling_server.h"
#include "status_reporter.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>
#include <thread>
#include <time.h>
#include <utility>

namespace lingmu::controller {

timespec monotonic_time();
std::int64_t to_microseconds(const timespec& time);

struct ManualInput {
    double pan_deg_s;
    double tilt_deg_s;
    std::int64_t received_us;
};

// 主线程写入最新手动速度，Context 的控制线程按周期读取。
class ManualInputBuffer {
public:
    // 速度必须有限；received_us 为接收时刻的单调时钟微秒。
    void submit(double pan_deg_s, double tilt_deg_s, std::int64_t received_us);
    std::optional<ManualInput> latest() const;
    void clear();

private:
    mutable std::mutex mutex_;
    std::optional<ManualInput> input_;
};

enum class ControlCommandType { SetMode, Stop };

struct ControlCommand {
    ControlCommandType type;
    ControlStrategy::Mode mode = ControlStrategy::Mode::Auto;
};

// 接收消息解码后提交命令，主线程取出并应用；停止会清除此前的模式请求。
class CommandBuffer {
public:
    void request_mode(ControlStrategy::Mode mode);
    void request_stop();
    std::optional<ControlCommand> take();
    void clear();

private:
    mutable std::mutex mutex_;
    std::optional<ControlStrategy::Mode> pending_mode_;
    bool pending_stop_ = false;
};

// DDS Listener 发布最新检测；控制与页面转发分别读取，不互相消费。
class DetectionBuffer {
public:
    void publish(const DetectionResult& detection);
    std::optional<DetectionResult> latest() const;
    std::optional<DetectionResult> take_pending();

private:
    mutable std::mutex mutex_;
    std::optional<DetectionResult> latest_;
    bool pending_ = false;
};

// 网络回调只投递，主线程消费；有界队列拒绝新消息，保留已接收消息的顺序。
template<typename Message>
class ReceiveBuffer {
public:
    bool publish(Message message) {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (messages_.size() >= kCapacity)
            return false;
        messages_.push_back(std::move(message));
        return true;
    }

    std::optional<Message> take() {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (messages_.empty())
            return std::nullopt;
        auto message = std::move(messages_.front());
        messages_.pop_front();
        return message;
    }

    void clear() {
        const std::lock_guard<std::mutex> lock(mutex_);
        messages_.clear();
    }

private:
    static constexpr std::size_t kCapacity = 64;
    std::mutex mutex_;
    std::deque<Message> messages_;
};

struct SignalingMessage {
    enum class Type { Request, Offer, Answer };
    Type type;
    std::string sdp;
};

struct PeerMessage {
    enum class Type { Offer, Control, ChannelOpen, ChannelClosed };
    Type type;
    std::string text;
    std::int64_t received_us = 0;
};

// 页面状态快照；各线程以原子量更新，状态发送方组装成 JSON。
struct StatusSnapshot {
    std::atomic<ControlStrategy::Mode> mode{ControlStrategy::Mode::Auto};
    std::atomic_bool stop_active{false};
    std::atomic<double> pan_deg_s{0};
    std::atomic<double> tilt_deg_s{0};
    std::atomic_bool gimbal_ready{false};
    std::atomic<double> control_rate_hz{0};
    std::atomic<std::uint64_t> updates{0};
    std::atomic<std::uint64_t> detections_received{0};
    std::atomic<std::uint64_t> detections_accepted{0};
};

// 持有当前策略，通过统一接口委派计算；独占控制线程及通信接收缓冲。
class ControlContext final : public DDSDetectionSubscriber::Listener,
                             public common::SignalingServer::Listener,
                             public PeerConnection::Listener {
public:
    ControlContext(Gimbal& gimbal, common::SignalingServer& signaling_server,
                   PeerConnection& peer_connection,
                   DDSDetectionSubscriber& detection_subscriber);
    ~ControlContext() override;
    ControlContext(const ControlContext&) = delete;
    ControlContext& operator=(const ControlContext&) = delete;

    // 客户端选择具体策略；与完整控制周期串行，返回后旧策略不再执行或提交。
    // 模式由具体策略提供，Context 不根据模式创建或选择具体策略。
    void set_strategy(std::unique_ptr<ControlStrategy> strategy);
    // 启停 Context 唯一的控制线程；stop 同步等待退出并提交零速度，可重复调用。
    void start();
    void stop();
    // 单周期委派、提交及快照更新；与 set_strategy 串行，不从策略内部重入。
    Velocity execute_strategy(std::int64_t now_us);
    std::int64_t input_reset_us() const noexcept;

    // 启动前初始化在线调参及其持久化位置；实际更新只在控制周期边界切换。
    void configure_parameters(const Config& config,
                              std::filesystem::path path = "config/edge.json");
    nlohmann::json parameter_snapshot(const std::string& request_id = {},
                                      bool ok = true,
                                      const std::string& error = {},
                                      const std::string& message = {});

    // 主线程处理接收缓冲、协商与检测转发；策略不接触 SDP、JSON 或网络类型。
    void consume_message();
    // 主线程和两种策略均可调用的业务接口，通道未打开时丢弃本次状态。
    void report_status();

    // Listener 只复制输入并入缓冲，不在通信线程执行控制或发送消息。
    void on_detection(const DetectionResult& detection) override;
    void on_signaling_request() override;
    void on_signaling_offer(const std::string& sdp) override;
    void on_signaling_answer(const std::string& sdp) override;
    void on_peer_offer(const std::string& sdp) override;
    void on_control_message(const std::string& text) override;
    void on_control_channel_open() override;
    void on_control_channel_closed() override;

    // 策略在 Context 的执行锁内读取；在线调参在同一锁内整体切换。
    ControlParameters parameters{};
    // 周期在 start 前配置，运行中保持不变。
    std::int64_t control_period_us = 0;
    Gimbal& gimbal;
    ManualInputBuffer manual_inputs;
    DetectionBuffer detections;
    ReceiveBuffer<SignalingMessage> signaling_messages;
    ReceiveBuffer<PeerMessage> peer_messages;
    CommandBuffer commands;
    std::atomic_bool stop_active{false};
    StatusSnapshot status;

private:
    friend class ControlChannelHandler;

    struct ParameterUpdate {
        std::string request_id;
        Config config;
    };

    void receive_signaling(SignalingMessage message);
    void receive_peer(PeerMessage message);
    void stop_on_receive_overflow();
    void run_control();
    void handle_parameter_request(const nlohmann::json& message);
    void report_parameters(const std::string& request_id = {}, bool ok = true,
                           const std::string& error = {},
                           const std::string& message = {});
    void flush_parameter_completion();
    void apply_pending_parameters();

    common::SignalingServer& signaling_server_;
    PeerConnection& peer_connection_;
    DDSDetectionSubscriber& detection_subscriber_;
    ControlChannelHandler control_handler_;
    StatusReporter reporter_;
    std::atomic_bool peer_overflow_{false};
    std::optional<std::uint64_t> last_forwarded_frame_;
    std::mutex lifecycle_mutex_;
    std::mutex strategy_mutex_;
    std::unique_ptr<ControlStrategy> strategy_;
    // 以下参数状态与 strategy_ 一样由 strategy_mutex_ 保护。
    std::optional<Config> parameters_config_;
    std::filesystem::path parameters_path_;
    std::optional<ParameterUpdate> pending_parameters_;
    std::optional<std::string> completed_parameter_request_;
    std::atomic<std::int64_t> input_reset_us_{0};
    std::uint64_t observed_generation_ = 0;
    std::atomic_bool stopping_{true};
    std::mutex control_wait_mutex_;
    std::condition_variable control_wake_;
    std::thread worker_;
};

}  // namespace lingmu::controller
