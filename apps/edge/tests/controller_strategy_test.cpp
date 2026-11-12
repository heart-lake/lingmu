#include "auto_control_strategy.h"
#include "control_context.h"
#include "dds_detection_subscriber.h"
#include "gimbal.h"
#include "manual_control_strategy.h"
#include "peer_connection.h"
#include "signaling_server.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <functional>
#include <limits>
#include <memory>
#include <pty.h>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using lingmu::DetectionBox;
using lingmu::DetectionResult;
using lingmu::controller::AutoControlStrategy;
using lingmu::controller::ControlContext;
using lingmu::controller::ControlStrategy;
using lingmu::controller::Gimbal;
using lingmu::controller::GimbalHeartState;
using lingmu::controller::ManualControlStrategy;
using Mode = ControlStrategy::Mode;
using lingmu::controller::Velocity;
using Command = std::array<std::uint8_t, 14>;
using Heart = std::array<std::uint8_t, 7>;

void expect(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

std::int64_t now_us() {
    return lingmu::controller::to_microseconds(lingmu::controller::monotonic_time());
}

std::uint16_t crc(const std::uint8_t* bytes, std::size_t size) {
    std::uint16_t value = 0xffff;
    for (std::size_t index = 0; index < size; ++index) {
        value ^= std::uint16_t(bytes[index]) << 8;
        for (int bit = 0; bit < 8; ++bit)
            value = std::uint16_t((value << 1) ^ ((value & 0x8000) ? 0x1021 : 0));
    }
    return value;
}

std::int32_t speed(const Command& command, std::size_t offset) {
    std::uint32_t value = 0;
    for (unsigned index = 0; index < 4; ++index)
        value |= std::uint32_t(command[offset + index]) << (8 * index);
    return value <= INT32_MAX ? std::int32_t(value)
        : -1 - std::int32_t(UINT32_MAX - value);
}

// 只替代 UART 对端；Context 始终提交到真实 Gimbal 及其通信线程。
class SerialPeer {
public:
    SerialPeer() {
        char name[128]{};
        expect(::openpty(&master_, &slave_, name, nullptr, nullptr) == 0,
               "open strategy test pty");
        path_ = name;
        expect(::fcntl(master_, F_SETFL, O_NONBLOCK) == 0,
               "make strategy test pty nonblocking");
    }

    ~SerialPeer() {
        if (master_ >= 0)
            ::close(master_);
        if (slave_ >= 0)
            ::close(slave_);
    }

    lingmu::controller::GimbalConfig config() const {
        return {path_, 115200, 150000, 40000};
    }

    void pump() {
        std::array<std::uint8_t, 1024> bytes{};
        for (;;) {
            const auto count = ::read(master_, bytes.data(), bytes.size());
            if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                break;
            if (count < 0 && errno == EINTR)
                continue;
            expect(count > 0, "read strategy command");
            received_.insert(received_.end(), bytes.begin(), bytes.begin() + count);
        }
        while (received_.size() >= Command{}.size()) {
            expect(received_[0] == 0xa5 && received_[1] == 0x5a &&
                       received_[2] == 2 && received_[3] == 0x10,
                   "strategy command framing");
            Command command{};
            std::copy_n(received_.begin(), command.size(), command.begin());
            const auto received_crc = std::uint16_t(command[12]) |
                (std::uint16_t(command[13]) << 8);
            expect(crc(command.data() + 2, 10) == received_crc,
                   "strategy command CRC");
            commands_.push_back(command);
            received_.erase(received_.begin(), received_.begin() + command.size());
        }

        if (heart_state >= 0 && Clock::now() >= next_heart_) {
            Heart heart{0xa5, 0x5a, 2, 0x20,
                        static_cast<std::uint8_t>(heart_state), 0, 0};
            const auto value = crc(heart.data() + 2, 3);
            heart[5] = static_cast<std::uint8_t>(value);
            heart[6] = static_cast<std::uint8_t>(value >> 8);
            expect(::write(master_, heart.data(), heart.size()) ==
                       static_cast<ssize_t>(heart.size()),
                   "send strategy heart");
            next_heart_ = Clock::now() + 20ms;
        }
    }

    std::size_t mark() {
        pump();
        return commands_.size();
    }

    bool has(std::int32_t pan, std::int32_t tilt, std::size_t from) const {
        return std::any_of(commands_.begin() + from, commands_.end(),
                           [&](const Command& command) {
                               return speed(command, 4) == pan &&
                                   speed(command, 8) == tilt;
                           });
    }

    bool only_zero(std::size_t from) const {
        return commands_.size() > from &&
            std::all_of(commands_.begin() + from, commands_.end(),
                        [](const Command& command) {
                            return speed(command, 4) == 0 && speed(command, 8) == 0;
                        });
    }

    int heart_state = -1;

private:
    int master_ = -1;
    int slave_ = -1;
    std::string path_;
    Clock::time_point next_heart_{};
    std::vector<std::uint8_t> received_;
    std::vector<Command> commands_;
};

bool until(SerialPeer& serial, const std::function<bool()>& condition,
           std::chrono::milliseconds timeout = 1s) {
    const auto deadline = Clock::now() + timeout;
    do {
        serial.pump();
        if (condition())
            return true;
        std::this_thread::sleep_for(1ms);
    } while (Clock::now() < deadline);
    return false;
}

void pump_for(SerialPeer& serial, std::chrono::milliseconds duration) {
    until(serial, [] { return false; }, duration);
}

struct Fixture {
    SerialPeer serial;
    Gimbal& gimbal;
    lingmu::common::SignalingServer signaling;
    lingmu::controller::PeerConnection peer;
    lingmu::controller::DDSDetectionSubscriber subscriber;
    ControlContext context;

    Fixture()
        : gimbal(Gimbal::instance(serial.config())),
          context(gimbal, signaling, peer, subscriber) {
        context.control_period_us = 1000;
        context.parameters = {
            {0.4, 5, 60},
            {-0.2, 5, 20},
            200000,
            100000,
        };
        expect(until(serial, [&] { return serial.has(0, 0, 0); }),
               "Gimbal startup did not send a zero command");
        serial.heart_state = 2;
        expect(until(serial, [&] { return gimbal.status().ready; }),
               "Gimbal did not accept the PTY heart");
    }

    ~Fixture() {
        context.stop();
        gimbal.shutdown();
    }

    void reset() {
        context.stop();
        context.stop_active.store(false);
        context.manual_inputs.clear();
        gimbal.stop();
        serial.heart_state = 2;
        expect(until(serial, [&] { return gimbal.status().ready; }),
               "Gimbal did not recover before the next strategy case");
        pump_for(serial, 5ms);
    }

    void wait_updates() {
        const auto before = context.status.updates.load();
        expect(until(serial, [&] { return context.status.updates.load() >= before + 3; }),
               "control strategy did not advance");
    }

    void wait_speed(std::int32_t pan, std::int32_t tilt, std::size_t from,
                    const char* message) {
        expect(until(serial, [&] { return serial.has(pan, tilt, from); }), message);
    }
};

DetectionResult make_detection(std::uint64_t frame_id,
                               std::int64_t capture_timestamp_us) {
    DetectionBox box;
    box.left(320);
    box.top(270);
    box.right(400);
    box.bottom(330);
    DetectionResult detection;
    detection.frame_id(frame_id);
    detection.capture_timestamp_us(capture_timestamp_us);
    detection.image_width(640);
    detection.image_height(480);
    detection.target("person");
    detection.boxes({box});
    return detection;
}

void check_mode_alternation(Fixture& fixture) {
    fixture.reset();
    auto& context = fixture.context;
    context.set_strategy(std::make_unique<AutoControlStrategy>());
    context.start();
    context.manual_inputs.submit(20, -20, now_us());
    auto from = fixture.serial.mark();
    pump_for(fixture.serial, 40ms);
    expect(fixture.serial.only_zero(from),
           "AUTO used a manual input");
    context.set_strategy(std::make_unique<ManualControlStrategy>());
    from = fixture.serial.mark();
    pump_for(fixture.serial, 40ms);
    expect(fixture.serial.only_zero(from),
           "MANUAL replayed the input submitted in AUTO");
    context.manual_inputs.submit(20, -20, now_us());
    fixture.wait_speed(20000, -20000, from,
                       "MANUAL did not send the submitted velocity");
    from = fixture.serial.mark();
    context.stop();
    fixture.wait_speed(0, 0, from, "MANUAL stop did not send zero velocity");

    context.set_strategy(std::make_unique<AutoControlStrategy>());
    context.start();
    from = fixture.serial.mark();
    pump_for(fixture.serial, 40ms);
    expect(fixture.serial.only_zero(from),
           "a new AUTO strategy retained a previous input");
    context.stop();
}

void check_auto_control_and_timeout(Fixture& fixture) {
    fixture.reset();
    auto& context = fixture.context;
    context.set_strategy(std::make_unique<AutoControlStrategy>());
    context.start();

    // 框中心向右 40、向下 60 像素，预期 pan=16、tilt=-12 度/秒。
    const auto received = context.status.detections_received.load();
    const auto fresh = now_us();
    context.on_detection(make_detection(1, fresh));
    expect(context.status.detections_received.load() == received + 1,
           "detection listener did not update the receive counter");
    expect(context.detections.latest()->frame_id() == 1,
           "detection listener did not publish into the context buffer");
    auto from = fixture.serial.mark();
    fixture.wait_speed(16000, -12000, from,
                       "AUTO did not send the velocity computed from pixel error");

    pump_for(fixture.serial, 250ms);
    from = fixture.serial.mark();
    fixture.wait_speed(0, 0, from, "AUTO did not stop on stale detection");

    const auto old_capture = now_us();
    context.on_detection(make_detection(2, old_capture));
    from = fixture.serial.mark();
    fixture.wait_speed(16000, -12000, from,
                       "AUTO did not accept a fresh detection after timeout");
    fixture.gimbal.stop();
    fixture.wait_updates();
    context.on_detection(make_detection(3, old_capture));
    from = fixture.serial.mark();
    pump_for(fixture.serial, 40ms);
    expect(fixture.serial.only_zero(from),
           "AUTO accepted a detection captured before input invalidation");

    context.on_detection(make_detection(4, now_us()));
    from = fixture.serial.mark();
    fixture.wait_speed(16000, -12000, from,
                       "AUTO did not accept a new detection after invalidation");
    context.stop();
}

void check_manual_limits_stop_and_timeout(Fixture& fixture) {
    fixture.reset();
    auto& context = fixture.context;
    context.set_strategy(std::make_unique<ManualControlStrategy>());
    context.start();

    auto from = fixture.serial.mark();
    context.manual_inputs.submit(100, -100, now_us());
    fixture.wait_speed(60000, -20000, from,
                       "MANUAL did not clamp each axis to its speed limit");

    context.stop_active.store(true);
    context.manual_inputs.clear();
    from = fixture.serial.mark();
    fixture.wait_speed(0, 0, from, "MANUAL did not stop after stop_active");

    context.manual_inputs.submit(20, 20, now_us());
    context.stop_active.store(false);
    from = fixture.serial.mark();
    fixture.wait_speed(20000, 20000, from,
                       "MANUAL did not resume after a fresh input");
    pump_for(fixture.serial, 150ms);
    from = fixture.serial.mark();
    fixture.wait_speed(0, 0, from, "MANUAL did not stop when its input expired");

    context.manual_inputs.submit(20, 20, now_us());
    from = fixture.serial.mark();
    fixture.wait_speed(20000, 20000, from,
                       "MANUAL did not accept an input before invalidation");
    fixture.gimbal.stop();
    fixture.wait_updates();
    expect(!context.manual_inputs.latest(),
           "MANUAL retained an input after the Gimbal input version changed");
    from = fixture.serial.mark();
    pump_for(fixture.serial, 40ms);
    expect(fixture.serial.only_zero(from),
           "MANUAL replayed an invalidated input");
    context.stop();
}

void check_gimbal_not_ready(Fixture& fixture) {
    fixture.reset();
    auto& context = fixture.context;
    fixture.serial.heart_state = 4;
    expect(until(fixture.serial, [&] {
        const auto status = fixture.gimbal.status();
        return !status.ready && status.heart == GimbalHeartState::Fault;
    }), "Gimbal did not enter the not-ready state");
    context.set_strategy(std::make_unique<ManualControlStrategy>());
    context.start();
    context.manual_inputs.submit(20, 20, now_us());
    fixture.wait_updates();
    auto from = fixture.serial.mark();
    pump_for(fixture.serial, 40ms);
    expect(fixture.serial.only_zero(from),
           "strategy sent a nonzero command while Gimbal was not ready");

    fixture.serial.heart_state = 2;
    expect(until(fixture.serial, [&] { return fixture.gimbal.status().ready; }),
           "Gimbal did not recover after a healthy heart");
    fixture.wait_updates();
    expect(!context.manual_inputs.latest(),
           "recovery retained an old manual input");
    from = fixture.serial.mark();
    pump_for(fixture.serial, 40ms);
    expect(fixture.serial.only_zero(from),
           "recovery replayed a manual input from the fault interval");
    context.manual_inputs.submit(20, 20, now_us());
    from = fixture.serial.mark();
    fixture.wait_speed(20000, 20000, from,
                       "MANUAL did not accept a new input after Gimbal recovery");
    context.stop();
}

struct StrategyCalls {
    std::atomic<std::uint64_t> count{0};
    std::atomic_bool destroyed{false};
    std::thread::id worker;
};

// 只实现 execute 的第三种算法，用于验证 Context 不依赖 AUTO/MANUAL 类型。
class FixedStrategy final : public ControlStrategy {
public:
    FixedStrategy(Mode mode, Velocity velocity, std::shared_ptr<StrategyCalls> calls)
        : ControlStrategy(mode), velocity_(velocity), calls_(std::move(calls)) {}

    ~FixedStrategy() override {
        calls_->destroyed.store(true);
    }

    Velocity execute(ControlContext&, std::int64_t) override {
        if (calls_->count.load() == 0)
            calls_->worker = std::this_thread::get_id();
        calls_->count.fetch_add(1);
        return velocity_;
    }

private:
    Velocity velocity_;
    std::shared_ptr<StrategyCalls> calls_;
};

void check_context_delegates_and_replaces_strategy(Fixture& fixture) {
    fixture.reset();
    auto& context = fixture.context;
    const auto first = std::make_shared<StrategyCalls>();
    const auto second = std::make_shared<StrategyCalls>();
    context.set_strategy(std::make_unique<FixedStrategy>(
        Mode::Auto, Velocity{7, -8}, first));
    expect(context.status.mode.load() == Mode::Auto,
           "Context did not take the initial mode from the strategy");
    auto from = fixture.serial.mark();
    context.start();
    fixture.wait_speed(7000, -8000, from,
                       "Context did not delegate to a third-party strategy");
    expect(first->count.load() > 0,
           "Context did not invoke the injected strategy execute method");

    context.set_strategy(std::make_unique<FixedStrategy>(
        Mode::Manual, Velocity{-9, 10}, second));
    const auto old_calls = first->count.load();
    expect(first->destroyed.load(),
           "Context retained the replaced strategy");
    from = fixture.serial.mark();
    fixture.wait_speed(-9000, 10000, from,
                       "Context did not use the replacement strategy while running");
    pump_for(fixture.serial, 40ms);
    expect(first->count.load() == old_calls,
           "Context executed an old strategy after replacement returned");
    expect(second->count.load() > 0 && first->worker == second->worker,
           "strategy replacement restarted or bypassed the Context worker");
    expect(context.status.mode.load() == Mode::Manual,
           "strategy replacement did not update mode metadata");

    context.stop();
    const auto stopped_calls = second->count.load();
    from = fixture.serial.mark();
    fixture.wait_speed(0, 0, from,
                       "Context stop did not send zero after a custom strategy");
    pump_for(fixture.serial, 40ms);
    expect(second->count.load() == stopped_calls,
           "Context continued to execute its strategy after stop returned");
}

void check_auto_before_worker_and_after_stop(Fixture& fixture) {
    fixture.reset();
    auto& context = fixture.context;
    context.set_strategy(std::make_unique<AutoControlStrategy>());
    const auto capture_us = now_us();
    context.on_detection(make_detection(201, capture_us));

    // 尚未 start，策略仍应接受 set_strategy 之后到达的检测。
    const auto velocity = context.execute_strategy(now_us());
    expect(velocity.pan_deg_s == 16 && velocity.tilt_deg_s == -12,
           "AUTO discarded a detection received before the first worker tick");
    const auto accepted = context.status.detections_accepted.load();
    expect(accepted > 0,
           "AUTO did not record the detection accepted before the worker started");

    // 确保停止边界严格晚于检测采集时间，而非依赖同一微秒内的时钟舍入。
    while (now_us() <= capture_us)
        std::this_thread::yield();
    context.stop();
    expect(context.input_reset_us() > capture_us,
           "Context stop did not advance the input invalidation boundary");
    const auto after_stop = context.execute_strategy(now_us());
    expect(after_stop.pan_deg_s == 0 && after_stop.tilt_deg_s == 0 &&
               context.status.pan_deg_s.load() == 0 &&
               context.status.tilt_deg_s.load() == 0,
           "AUTO reused a cached detection after Context stop invalidated inputs");
    expect(context.status.detections_accepted.load() == accepted,
           "AUTO accepted the old detection again after Context stop");
}

class ThrowingStrategy final : public ControlStrategy {
public:
    ThrowingStrategy() : ControlStrategy(Mode::Auto) {}

    Velocity execute(ControlContext&, std::int64_t) override {
        ++calls_;
        if (calls_ == 1)
            throw std::runtime_error("expected standard strategy exception");
        if (calls_ == 2)
            throw 42;
        return {3, 4};
    }

private:
    unsigned calls_ = 0;
};

void check_strategy_exceptions_are_per_cycle(Fixture& fixture) {
    fixture.reset();
    auto& context = fixture.context;
    context.set_strategy(std::make_unique<ThrowingStrategy>());
    for (unsigned failure = 0; failure < 2; ++failure) {
        context.status.pan_deg_s.store(23);
        context.status.tilt_deg_s.store(-11);
        const auto velocity = context.execute_strategy(now_us());
        expect(velocity.pan_deg_s == 0 && velocity.tilt_deg_s == 0,
               "a strategy exception did not produce zero velocity for its cycle");
        expect(context.status.pan_deg_s.load() == 0 &&
                   context.status.tilt_deg_s.load() == 0,
               "a strategy exception retained an old velocity in the snapshot");
    }

    const auto from = fixture.serial.mark();
    const auto velocity = context.execute_strategy(now_us());
    expect(velocity.pan_deg_s == 3 && velocity.tilt_deg_s == 4 &&
               context.status.pan_deg_s.load() == 3 &&
               context.status.tilt_deg_s.load() == 4,
           "Context did not recover on a successful cycle after strategy exceptions");
    fixture.wait_speed(3000, 4000, from,
                       "a successful cycle after strategy exceptions did not reach Gimbal");
    context.stop();
}

}  // namespace

int main() {
    try {
        const auto configuration =
            "<CycloneDDS><Domain><Discovery><Tag>lingmu-controller-strategy-test-" +
            std::to_string(::getpid()) + "</Tag></Discovery></Domain></CycloneDDS>";
        expect(::setenv("CYCLONEDDS_URI", configuration.c_str(), 1) == 0,
               "isolate strategy test DDS discovery");
        Fixture fixture;
        check_mode_alternation(fixture);
        check_auto_control_and_timeout(fixture);
        check_manual_limits_stop_and_timeout(fixture);
        check_gimbal_not_ready(fixture);
        check_context_delegates_and_replaces_strategy(fixture);
        check_auto_before_worker_and_after_stop(fixture);
        check_strategy_exceptions_are_per_cycle(fixture);
        spdlog::info("controller strategy: real Gimbal/PTY checks passed");
        return 0;
    } catch (const std::exception& error) {
        spdlog::error("controller strategy: {}", error.what());
        return 1;
    }
}
