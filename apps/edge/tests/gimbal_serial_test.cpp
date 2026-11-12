#include "gimbal.h"
#include "logging.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <pty.h>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <unistd.h>
#include <vector>

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Code = lingmu::controller::GimbalErrorCode;
using Heart = std::array<std::uint8_t, 7>;
using Command = std::array<std::uint8_t, 14>;

static_assert(!std::is_constructible_v<lingmu::controller::Gimbal, const lingmu::controller::GimbalConfig&>);
static_assert(!std::is_destructible_v<lingmu::controller::Gimbal>);
static_assert(!std::is_copy_constructible_v<lingmu::controller::Gimbal>);
static_assert(!std::is_move_constructible_v<lingmu::controller::Gimbal>);

// 每个测试在独立进程获取唯一实例；局部回调依赖销毁前必须回收线程。
struct Shutdown {
    lingmu::controller::Gimbal& gimbal;
    ~Shutdown() { gimbal.shutdown(); }
};

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

const std::array<Heart, 6> hearts{{
    {0xa5, 0x5a, 2, 0x20, 0, 0x1a, 0xa4},
    {0xa5, 0x5a, 2, 0x20, 1, 0x3b, 0xb4},
    {0xa5, 0x5a, 2, 0x20, 2, 0x58, 0x84},
    {0xa5, 0x5a, 2, 0x20, 3, 0x79, 0x94},
    {0xa5, 0x5a, 2, 0x20, 4, 0x9e, 0xe4},
    {0xa5, 0x5a, 2, 0x20, 5, 0xbf, 0xf4},
}};
const Command zero{0xa5, 0x5a, 2, 0x10, 0, 0, 0, 0, 0, 0, 0, 0, 0x4d, 0x6c};
const Command moving{0xa5, 0x5a, 2, 0x10, 0x70, 0x17, 0, 0,
                     0x30, 0xf8, 0xff, 0xff, 0x6b, 0x89};

std::uint16_t crc(const std::uint8_t* bytes, std::size_t size) {
    std::uint16_t value = 0xffff;
    for (std::size_t i = 0; i < size; ++i) {
        value ^= std::uint16_t(bytes[i]) << 8;
        for (int bit = 0; bit < 8; ++bit)
            value = std::uint16_t((value << 1) ^ ((value & 0x8000) ? 0x1021 : 0));
    }
    return value;
}

std::int32_t speed(const Command& frame, std::size_t offset) {
    std::uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i) value |= std::uint32_t(frame[offset + i]) << (8 * i);
    return value <= INT32_MAX ? std::int32_t(value) : -1 - std::int32_t(UINT32_MAX - value);
}

// 伪终端仅替代物理 UART；pump 仿真心跳和收集 command，不推进 Gimbal 通信。
struct Serial {
    int master = -1, slave = -1;
    std::string path;
    int heart_state = -1;
    bool corrupt_heart = false;
    Clock::time_point next_heart{};
    std::vector<std::uint8_t> received;
    std::vector<Command> commands;
    unsigned invalid_frames = 0;

    Serial() {
        char name[128]{};
        require(::openpty(&master, &slave, name, nullptr, nullptr) == 0, "openpty");
        path = name;
        require(::fcntl(master, F_SETFL, O_NONBLOCK) == 0, "nonblocking pty");
    }
    ~Serial() {
        if (master >= 0) ::close(master);
        if (slave >= 0) ::close(slave);
    }
    lingmu::controller::GimbalConfig config() const { return {path, 115200, 150000, 40000}; }
    void send(const std::uint8_t* data, std::size_t size) {
        require(::write(master, data, size) == static_cast<ssize_t>(size), "send heart");
    }
    void pump() {
        std::array<std::uint8_t, 1024> bytes{};
        for (;;) {
            const auto count = ::read(master, bytes.data(), bytes.size());
            if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            require(count > 0, "read command");
            received.insert(received.end(), bytes.begin(), bytes.begin() + count);
        }
        while (received.size() >= 14) {
            if (received[0] != 0xa5 || received[1] != 0x5a || received[2] != 2 || received[3] != 0x10) {
                received.erase(received.begin());
                ++invalid_frames;
                continue;
            }
            Command frame{};
            std::copy_n(received.begin(), frame.size(), frame.begin());
            require(crc(frame.data() + 2, 10) == (std::uint16_t(frame[12]) | std::uint16_t(frame[13]) << 8),
                    "command CRC");
            commands.push_back(frame);
            received.erase(received.begin(), received.begin() + 14);
        }
        if (heart_state >= 0 && Clock::now() >= next_heart) {
            auto heart = hearts.at(static_cast<std::size_t>(heart_state));
            if (corrupt_heart) heart[5] ^= 1;
            send(heart.data(), heart.size());
            next_heart = Clock::now() + 20ms;
        }
    }
    bool has(std::int32_t pan, std::int32_t tilt, std::size_t from) const {
        for (std::size_t i = from; i < commands.size(); ++i)
            if (speed(commands[i], 4) == pan && speed(commands[i], 8) == tilt) return true;
        return false;
    }
};

bool until(const std::function<bool()>& predicate, Serial* serial = nullptr,
           std::chrono::milliseconds timeout = 500ms) {
    const auto deadline = Clock::now() + timeout;
    do {
        if (serial) serial->pump();
        if (predicate()) return true;
        std::this_thread::sleep_for(1ms);
    } while (Clock::now() < deadline);
    return false;
}

void pump_for(Serial& serial, std::chrono::milliseconds duration) {
    until([] { return false; }, &serial, duration);
}

void connect(Serial& serial, lingmu::controller::Gimbal& gimbal) {
    require(until([&] { return serial.has(0, 0, 0); }, &serial), "background startup zero");
    serial.heart_state = 2;
    require(until([&] { return gimbal.status().ready; }, &serial), "background receives heart");
}

struct Events {
    mutable std::mutex mutex;
    std::vector<lingmu::controller::GimbalError> entries;
    void add(const lingmu::controller::GimbalError& error) {
        std::lock_guard<std::mutex> lock(mutex);
        entries.push_back(error);
    }
    std::size_t count(Code code) const {
        std::lock_guard<std::mutex> lock(mutex);
        std::size_t result = 0;
        for (const auto& error : entries) if (error.code == code) ++result;
        return result;
    }
};

void background_targets() {
    Serial serial;
    Events events;
    auto& gimbal = lingmu::controller::Gimbal::instance(serial.config());
    Shutdown shutdown{gimbal};
    gimbal.set_error_callback([&](const auto& error) { events.add(error); });
    require(!gimbal.set_velocity(6, -2), "no target accepted before first heart");
    connect(serial, gimbal);
    const auto generation = gimbal.status().input_generation;
    const auto first = serial.commands.size();
    require(gimbal.set_velocity(6, -2, generation), "accept fresh pair");
    require(until([&] { return serial.has(6000, -2000, first); }, &serial), "send pair without caller IO");
    require(serial.commands.back() == moving, "wire bytes match protocol golden frame");
    pump_for(serial, 45ms);
    std::size_t repeated = 0;
    for (std::size_t i = first; i < serial.commands.size(); ++i)
        if (serial.commands[i] == moving) ++repeated;
    require(repeated >= 2, "worker periodically sends live target");
    const auto expiry = serial.commands.size();
    require(until([&] { return events.count(Code::TargetTimeout) == 1 && serial.has(0, 0, expiry); }, &serial),
            "stale producer becomes zero while hearts continue");
    require(gimbal.status().ready, "target timeout does not imply serial loss");
    require(!gimbal.set_velocity(6, -2, generation), "old computation rejected after target expiry");

    const auto axes = serial.commands.size();
    require(gimbal.set_velocity(6, -2), "start separate-axis updates");
    const auto end = Clock::now() + 180ms;
    while (Clock::now() < end) {
        require(gimbal.set_pan_velocity(3), "update pan only");
        pump_for(serial, 10ms);
    }
    require(serial.has(3000, -2000, axes), "axis setter preserves fresh other axis");
    require(serial.has(3000, 0, axes), "pan updates do not keep stale tilt alive");
    const auto stopped = serial.commands.size();
    gimbal.stop();
    require(until([&] { return serial.has(0, 0, stopped); }, &serial), "stop wakes worker");
    for (double invalid : {std::numeric_limits<double>::quiet_NaN(),
             std::numeric_limits<double>::infinity(), 2147484.0}) {
        bool rejected = false;
        try { gimbal.set_velocity(1, invalid); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "invalid second axis rejects entire update");
    }
    const auto after_invalid = serial.commands.size();
    pump_for(serial, 35ms);
    for (std::size_t i = after_invalid; i < serial.commands.size(); ++i)
        require(serial.commands[i] == zero, "invalid update leaves no partial target");
    require(events.count(Code::Connection) == 0 && events.count(Code::HeartTimeout) == 0,
            "normal heart stream has no link error callbacks");
}

void errors_and_callbacks() {
    Serial serial;
    Events events;
    auto& gimbal = lingmu::controller::Gimbal::instance(serial.config());
    Shutdown shutdown{gimbal};
    require(until([&] { return serial.has(0, 0, 0); }, &serial), "open for error tests");
    // 首个心跳缺失也报超时；后注册回调补发当前异常，回调可重入且允许抛出。
    std::this_thread::sleep_for(180ms);
    gimbal.set_error_callback([&](const auto& error) {
        require(!gimbal.status().ready, "callback reenters status");
        gimbal.stop();
        events.add(error);
        throw std::runtime_error("intentional callback exception");
    });
    require(until([&] { return events.count(Code::HeartTimeout) == 1; }, &serial), "late callback registration");
    pump_for(serial, 65ms);
    require(events.count(Code::HeartTimeout) == 1, "timeout notified once per outage");
    serial.heart_state = 2;
    require(until([&] { return gimbal.status().ready; }, &serial), "throwing callback does not kill worker");
    gimbal.set_error_callback([&](const auto& error) { events.add(error); });
    for (const auto state : {4, 3, 5}) {
        const auto code = state == 4 ? Code::LocalFault : state == 3 ? Code::CommandTimeout : Code::ReceiveError;
        const auto before = events.count(code);
        const auto frames = serial.commands.size();
        serial.heart_state = state;
        require(until([&] { return events.count(code) == before + 1; }, &serial), "abnormal heart callback");
        require(until([&] { return serial.has(0, 0, frames); }, &serial), "abnormal heart clears target");
        pump_for(serial, 45ms);
        require(events.count(code) == before + 1, "abnormal heart is deduplicated");
        if (state == 4)
            require(!gimbal.status().ready && !gimbal.set_pan_velocity(1), "local fault rejects movement");
        else
            require(gimbal.status().ready && gimbal.set_tilt_velocity(1), "state 3/5 allows fresh recovery command");
        serial.heart_state = 2;
        require(until([&] { return gimbal.status().heart == lingmu::controller::GimbalHeartState::Zero; }, &serial),
                "normal heart recovers");
    }
    require(gimbal.set_velocity(6, -2), "fresh target before heart loss");
    const auto old_generation = gimbal.status().input_generation;
    serial.corrupt_heart = true;
    require(until([&] { return !gimbal.status().ready && events.count(Code::HeartTimeout) == 2; }, &serial),
            "bad CRC does not refresh heartbeat timeout");
    serial.corrupt_heart = false;
    require(until([&] { return gimbal.status().ready; }, &serial), "heart recovery");
    require(!gimbal.set_velocity(6, -2, old_generation), "cross-recovery computation rejected");
    const auto recovered = serial.commands.size();
    pump_for(serial, 40ms);
    for (std::size_t i = recovered; i < serial.commands.size(); ++i)
        require(serial.commands[i] == zero, "recovery does not replay buffered motion");
    serial.heart_state = 0;
    require(until([&] { return events.count(Code::DeviceReset) == 1; }, &serial), "waiting heart detects reset");
}

void framing_states() {
    Serial serial;
    auto& gimbal = lingmu::controller::Gimbal::instance(serial.config());
    Shutdown shutdown{gimbal};
    require(until([&] { return serial.has(0, 0, 0); }, &serial), "open for framing tests");
    for (std::size_t i = 0; i < hearts[0].size(); ++i) {
        serial.send(&hearts[0][i], 1);
        pump_for(serial, 6ms);
    }
    require(until([&] { return gimbal.status().ready; }, &serial), "per-state limit is not total-packet limit");
    require(until([&] { return !gimbal.status().ready; }, &serial), "idle heartbeat expiry");
    const std::array<std::uint8_t, 8> overlap{0xa5, 0xa5, 0x5a, 2, 0x20, 0, 0x1a, 0xa4};
    serial.send(overlap.data(), overlap.size());
    pump_for(serial, 35ms);
    require(!gimbal.status().ready, "invalid byte is not reused as header");
    serial.send(hearts[0].data(), 5);
    pump_for(serial, 13ms);
    serial.send(&hearts[0][5], 1);
    pump_for(serial, 14ms);
    serial.send(&hearts[0][6], 1);
    pump_for(serial, 10ms);
    require(!gimbal.status().ready, "partial CRC does not refresh state dwell deadline");
    serial.send(hearts[0].data(), hearts[0].size());
    require(until([&] { return gimbal.status().ready; }, &serial), "full frame recovers parser");
}

void reconnect_and_shutdown() {
    auto first = std::make_unique<Serial>();
    Events events;
    char directory[] = "/tmp/lingmu-gimbal-XXXXXX";
    require(::mkdtemp(directory) != nullptr, "temporary UART directory");
    const auto path = std::string(directory) + "/uart";
    struct Cleanup {
        std::string path, directory;
        ~Cleanup() { ::unlink(path.c_str()); ::rmdir(directory.c_str()); }
    } cleanup{path, directory};
    auto config = first->config();
    config.device = path;
    auto& gimbal = lingmu::controller::Gimbal::instance(config);
    Shutdown shutdown{gimbal};
    gimbal.set_error_callback([&](const auto& error) { events.add(error); });
    require(until([&] { return events.count(Code::Connection) == 1; }), "missing port reported asynchronously");
    pump_for(*first, 90ms);
    require(events.count(Code::Connection) == 1, "open failure deduplicated");
    require(::symlink(first->path.c_str(), path.c_str()) == 0, "connect first UART");
    connect(*first, gimbal);
    require(gimbal.set_velocity(6, -2), "move before disconnect");
    require(until([&] { return first->has(6000, -2000, 0); }, first.get()), "moving before disconnect");
    const auto old_generation = gimbal.status().input_generation;
    first.reset();
    require(until([&] { return !gimbal.status().ready; }), "hangup handled by worker");
    Serial second;
    ::unlink(path.c_str());
    require(::symlink(second.path.c_str(), path.c_str()) == 0, "connect replacement UART");
    connect(second, gimbal);
    require(!gimbal.set_velocity(6, -2, old_generation), "old generation rejected after reconnect");
    pump_for(second, 50ms);
    for (const auto& frame : second.commands) require(frame == zero, "reconnect waits for fresh target");
    const auto motion = second.commands.size();
    require(gimbal.set_velocity(6, -2), "fresh motion after reconnect");
    require(until([&] { return second.has(6000, -2000, motion); }, &second), "fresh motion transmitted");
    const auto closing = second.commands.size();
    gimbal.shutdown();
    require(until([&] { return second.has(0, 0, closing); }, &second), "shutdown sends zero and joins");
}

void concurrent_updates() {
    Serial serial;
    auto& gimbal = lingmu::controller::Gimbal::instance(serial.config());
    Shutdown shutdown{gimbal};
    connect(serial, gimbal);
    const auto from = serial.commands.size();
    std::atomic_bool running{true};
    std::vector<std::thread> threads;
    struct Join {
        std::atomic_bool& running;
        std::vector<std::thread>& threads;
        ~Join() { running = false; for (auto& thread : threads) thread.join(); }
    } join{running, threads};
    for (const auto& pair : {std::array<double, 2>{6, -2}, std::array<double, 2>{-3, 5}})
        threads.emplace_back([&, pair] {
            while (running.load()) {
                gimbal.set_velocity(pair[0], pair[1]);
                std::this_thread::sleep_for(1ms);
            }
        });
    threads.emplace_back([&] {
        while (running.load()) {
            (void)gimbal.status();
            gimbal.set_error_callback([](const auto&) {});
            std::this_thread::sleep_for(1ms);
        }
    });
    pump_for(serial, 160ms);
    for (std::size_t i = from; i < serial.commands.size(); ++i) {
        const auto pan = speed(serial.commands[i], 4), tilt = speed(serial.commands[i], 8);
        require((pan == 0 && tilt == 0) || (pan == 6000 && tilt == -2000) || (pan == -3000 && tilt == 5000),
                "concurrent pair updates cannot produce torn axis combinations");
    }
    require(serial.invalid_frames == 0, "setters do not interleave serial writes");
}

void singleton_lifecycle() {
    Serial serial;
    bool uninitialized = false;
    try { (void)lingmu::controller::Gimbal::instance(); }
    catch (const std::logic_error&) { uninitialized = true; }
    require(uninitialized, "access before initialization is rejected");
    bool invalid = false;
    try { (void)lingmu::controller::Gimbal::instance(lingmu::controller::GimbalConfig{}); }
    catch (const std::invalid_argument&) { invalid = true; }
    require(invalid, "invalid initial configuration is rejected");

    std::array<lingmu::controller::Gimbal*, 8> instances{};
    std::vector<std::thread> callers;
    for (std::size_t i = 0; i < instances.size(); ++i)
        callers.emplace_back([&, i] { instances[i] = &lingmu::controller::Gimbal::instance(serial.config()); });
    for (auto& caller : callers) caller.join();
    auto& gimbal = lingmu::controller::Gimbal::instance();
    Shutdown shutdown{gimbal};
    for (const auto* instance : instances)
        require(instance == &gimbal, "concurrent initialization returns the same object");
    connect(serial, gimbal);
    auto different = serial.config();
    ++different.baud_rate;
    bool conflict = false;
    try { (void)lingmu::controller::Gimbal::instance(different); }
    catch (const std::logic_error&) { conflict = true; }
    require(conflict && gimbal.status().ready, "configuration conflict preserves active singleton");

    std::atomic_bool callback_checked{false};
    gimbal.set_error_callback([&](const auto&) {
        try { gimbal.shutdown(); }
        catch (const std::logic_error&) { callback_checked = true; }
    });
    serial.heart_state = 4;
    require(until([&] { return callback_checked.load(); }, &serial), "callback cannot join its own thread");
    serial.heart_state = 2;
    require(until([&] { return gimbal.status().ready; }, &serial), "worker survives rejected callback shutdown");

    const auto closing = serial.commands.size();
    std::thread first([&] { gimbal.shutdown(); });
    std::thread second([&] { gimbal.shutdown(); });
    first.join();
    second.join();
    require(until([&] { return serial.has(0, 0, closing); }, &serial), "concurrent shutdown sends final zero");
    require(!gimbal.status().ready && !gimbal.set_velocity(1, 1), "shutdown rejects subsequent motion");
    bool stopped_registration = false;
    try { gimbal.set_error_callback([](const auto&) {}); }
    catch (const std::logic_error&) { stopped_registration = true; }
    require(stopped_registration, "shutdown rejects subsequent callback registration");
    require(&lingmu::controller::Gimbal::instance(serial.config()) == &gimbal, "shutdown never recreates the singleton");
    const auto stopped = serial.commands.size();
    pump_for(serial, 45ms);
    require(serial.commands.size() == stopped, "worker remains stopped after another instance call");
}

void static_exit() {
    // 使用项目真实的异步日志，随后创建依赖日志的静态对象。
    lingmu::common::init_logging("gimbal_static_exit_test");
    static Serial serial;
    struct ExitCheck {
        Serial& serial;
        std::size_t closing = 0;
        bool enabled = false;
        ~ExitCheck() {
            if (!enabled) return;
            // 构造早于 Gimbal，故此处在 Gimbal 静态析构完成后运行。
            serial.pump();
            require(serial.has(0, 0, closing), "static destructor sends final zero");
            spdlog::info("Gimbal static destruction verified");
        }
    };
    static ExitCheck check{serial};
    auto& gimbal = lingmu::controller::Gimbal::instance(serial.config());
    connect(serial, gimbal);
    const auto motion = serial.commands.size();
    require(gimbal.set_velocity(6, -2), "accept target before static exit");
    require(until([&] { return serial.has(6000, -2000, motion); }, &serial),
            "send target before static exit");
    check.closing = serial.commands.size();
    check.enabled = true;
    // 故意不调用 stop/shutdown，依赖返回 main 后的静态析构。
}
}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "pass one Gimbal test case name");
        const std::string name = argv[1];
        if (name == "targets") background_targets();
        else if (name == "callbacks") errors_and_callbacks();
        else if (name == "framing") framing_states();
        else if (name == "reconnect") reconnect_and_shutdown();
        else if (name == "concurrent") concurrent_updates();
        else if (name == "singleton") singleton_lifecycle();
        else if (name == "static_exit") static_exit();
        else throw std::invalid_argument("unknown Gimbal test case");
        std::cout << "Gimbal " << name << " checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
