#include "gimbal.h"
#include "runtime.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <fcntl.h>
#include <functional>
#include <iostream>
#include <pty.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <termios.h>
#include <unistd.h>
#include <vector>

namespace lingmu {

using TestClock = std::chrono::steady_clock;
using TestHeart = std::array<std::uint8_t, 7>;

static void require_serial(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

static std::uint16_t test_crc(const std::uint8_t* data, std::size_t length) {
    std::uint16_t crc = 0xffff;
    for (std::size_t i = 0; i < length; ++i) {
        crc ^= std::uint16_t(data[i]) << 8;
        for (int bit = 0; bit < 8; ++bit)
            crc = std::uint16_t((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
    return crc;
}

class TestSerial {
public:
    TestSerial() {
        char name[128]{};
        require_serial(::openpty(&master, &slave, name, nullptr, nullptr) == 0, "openpty");
        path = name;
        termios options{};
        require_serial(::tcgetattr(slave, &options) == 0, "read pty settings");
        ::cfmakeraw(&options);
        require_serial(::tcsetattr(slave, TCSANOW, &options) == 0, "raw pty");
        require_serial(::fcntl(master, F_SETFL, O_NONBLOCK) == 0, "nonblocking master");
    }
    ~TestSerial() {
        if (master >= 0)
            ::close(master);
        if (slave >= 0)
            ::close(slave);
    }
    GimbalConfig config() const { return {path, 115200, 120000}; }
    void send_heart(unsigned state = 2, bool corrupt = false) {
        TestHeart heart{0xa5, 0x5a, 2, 0x20, static_cast<std::uint8_t>(state), 0, 0};
        const auto crc = test_crc(heart.data() + 2, 3);
        heart[5] = static_cast<std::uint8_t>(crc) ^ (corrupt ? 1 : 0);
        heart[6] = static_cast<std::uint8_t>(crc >> 8);
        require_serial(::write(master, heart.data(), heart.size()) == ssize_t(heart.size()), "send heart");
    }
    void pump() {
        if (master < 0)
            return;
        if (heart_enabled && TestClock::now() >= next_heart) {
            send_heart();
            next_heart = TestClock::now() + std::chrono::milliseconds(20);
        }
        std::array<std::uint8_t, 512> buffer{};
        const auto count = ::read(master, buffer.data(), buffer.size());
        if (count > 0)
            received.insert(received.end(), buffer.begin(), buffer.begin() + count);
        while (received.size() >= 14) {
            require_serial(received[0] == 0xa5 && received[1] == 0x5a && received[3] == 0x10,
                           "complete command framing");
            const auto crc = std::uint16_t(received[12]) | (std::uint16_t(received[13]) << 8);
            require_serial(test_crc(received.data() + 2, 10) == crc, "command CRC valid");
            bool zero = true;
            for (std::size_t i = 4; i < 12; ++i)
                zero = zero && received[i] == 0;
            commands_zero.push_back(zero);
            received.erase(received.begin(), received.begin() + 14);
        }
    }
    bool until(const std::function<bool()>& predicate, int timeout_ms = 700) {
        const auto deadline = TestClock::now() + std::chrono::milliseconds(timeout_ms);
        while (TestClock::now() < deadline) {
            pump();
            if (predicate())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return predicate();
    }
    int master = -1;
    int slave = -1;
    std::string path;
    bool heart_enabled = true;
    TestClock::time_point next_heart{};
    std::vector<std::uint8_t> received;
    std::vector<bool> commands_zero;
};

class TestGimbalShutdown {
public:
    explicit TestGimbalShutdown(Gimbal& value) : gimbal(value) {}
    ~TestGimbalShutdown() { gimbal.shutdown(); }
private:
    Gimbal& gimbal;
};

static void gimbal_serial_test(const std::string& test) {
    Runtime runtime;
    std::atomic<int> failures{0};
    std::atomic<GimbalErrorCode> code{GimbalErrorCode::Connection};
    const auto failure = [&](const GimbalError& error) {
        code.store(error.code);
        failures.fetch_add(1);
        runtime.fail(error.message);
    };
    if (test == "startup") {
        auto& gimbal = Gimbal::instance({"/nonexistent/lingmu-test-uart", 115200, 120000}, failure);
        TestGimbalShutdown shutdown(gimbal);
        require_serial(runtime.wait_for(std::chrono::seconds(1)), "startup fault reaches runtime");
        require_serial(failures == 1 && !gimbal.status().ready, "startup fault reported exactly once");
        return;
    }
    TestSerial serial;
    auto& gimbal = Gimbal::instance(serial.config(), failure);
    TestGimbalShutdown shutdown(gimbal);
    require_serial(serial.until([&] { return gimbal.status().ready; }), "initial heart makes link ready");

    if (test == "shutdown") {
        require_serial(gimbal.set_velocity(6, -2), "accept velocity");
        require_serial(serial.until([&] {
            for (const auto zero : serial.commands_zero)
                if (!zero)
                    return true;
            return false;
        }), "nonzero command transmitted");
        const auto before = serial.commands_zero.size();
        gimbal.shutdown();
        require_serial(serial.until([&] { return serial.commands_zero.size() > before; }),
                       "shutdown transmits final command");
        require_serial(serial.commands_zero.back() && failures == 0 && !runtime.stopping(),
                       "normal shutdown sends zero without reporting a fault");
        require_serial(!gimbal.set_velocity(1, 1), "shutdown rejects motion");
        return;
    }
    GimbalErrorCode expected = GimbalErrorCode::InvalidFrame;
    if (test == "crc") {
        serial.send_heart(2, true);
    } else if (test == "malformed") {
        const std::array<std::uint8_t, 3> bad{0xa5, 0x5a, 3};
        require_serial(::write(serial.master, bad.data(), bad.size()) == ssize_t(bad.size()), "bad field write");
    } else if (test == "noise") {
        const std::uint8_t noise = 0x42;
        require_serial(::write(serial.master, &noise, 1) == 1, "noise write");
    } else if (test == "partial") {
        serial.heart_enabled = false;
        const std::uint8_t start = 0xa5;
        require_serial(::write(serial.master, &start, 1) == 1, "partial write");
    } else if (test == "heart_timeout") {
        serial.heart_enabled = false;
        expected = GimbalErrorCode::HeartTimeout;
    } else if (test == "target_timeout") {
        require_serial(gimbal.set_velocity(6, -2), "target accepted before timeout");
        expected = GimbalErrorCode::TargetTimeout;
    } else if (test == "disconnect") {
        ::close(serial.master);
        serial.master = -1;
        expected = GimbalErrorCode::Connection;
    } else if (test == "fault") {
        serial.send_heart(4);
        expected = GimbalErrorCode::LocalFault;
    } else if (test == "command_timeout") {
        serial.send_heart(3);
        expected = GimbalErrorCode::CommandTimeout;
    } else if (test == "receive_error") {
        serial.send_heart(5);
        expected = GimbalErrorCode::ReceiveError;
    } else if (test == "reset") {
        serial.send_heart(0);
        expected = GimbalErrorCode::DeviceReset;
    } else {
        throw std::invalid_argument("unknown serial test case");
    }
    require_serial(serial.until([&] { return runtime.stopping(); }), "serial fault stops entire runtime");
    gimbal.shutdown();
    require_serial(failures == 1 && code == expected, "fatal error category reported exactly once");
    require_serial(!gimbal.status().ready && !gimbal.set_velocity(1, 1), "fatal worker cannot recover motion");
}

}  // namespace lingmu

int main(int argc, char** argv) {
    try {
        lingmu::gimbal_serial_test(argc == 2 ? argv[1] : "shutdown");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
