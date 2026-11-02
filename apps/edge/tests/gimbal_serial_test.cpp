#include "gimbal.h"

#include <array>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <limits>
#include <poll.h>
#include <pty.h>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

using Heart = std::array<std::uint8_t, 7>;
const std::array<Heart, 6> hearts{{
    {0xa5, 0x5a, 2, 0x20, 0, 0x1a, 0xa4},
    {0xa5, 0x5a, 2, 0x20, 1, 0x3b, 0xb4},
    {0xa5, 0x5a, 2, 0x20, 2, 0x58, 0x84},
    {0xa5, 0x5a, 2, 0x20, 3, 0x79, 0x94},
    {0xa5, 0x5a, 2, 0x20, 4, 0x9e, 0xe4},
    {0xa5, 0x5a, 2, 0x20, 5, 0xbf, 0xf4},
}};
const std::vector<std::uint8_t> zero{
    0xa5, 0x5a, 2, 0x10, 0, 0, 0, 0, 0, 0, 0, 0, 0x4d, 0x6c};
const std::vector<std::uint8_t> moving{
    0xa5, 0x5a, 2, 0x10, 0x70, 0x17, 0, 0, 0x30, 0xf8, 0xff, 0xff, 0x6b, 0x89};

// 使用真实 Gimbal 和 Linux 伪终端，仅替代物理串口；不提供运行时模拟后端。
struct Serial {
    int master = -1;
    int slave = -1;
    std::string path;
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
    lingmu::GimbalConfig config() const { return {path, 115200, 300000, 500000}; }
    void send(const std::uint8_t* bytes, std::size_t count) {
        require(::write(master, bytes, count) == static_cast<ssize_t>(count), "send heart");
        pollfd descriptor{slave, POLLIN, 0};
        require(::poll(&descriptor, 1, 100) == 1, "heart available to receiver");
    }
    void send(const Heart& heart) { send(heart.data(), heart.size()); }
    std::vector<std::uint8_t> drain() {
        std::vector<std::uint8_t> result;
        std::array<std::uint8_t, 1024> bytes{};
        pollfd descriptor{master, POLLIN, 0};
        require(::poll(&descriptor, 1, 5) >= 0, "poll command");
        for (;;) {
            const auto count = ::read(master, bytes.data(), bytes.size());
            if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            require(count > 0, "read command");
            result.insert(result.end(), bytes.begin(), bytes.begin() + count);
        }
        return result;
    }
};

void basic_commands_and_recovery() {
    Serial serial;
    lingmu::Gimbal gimbal(serial.config());
    require(!gimbal.process_io(0) && !gimbal.status().ready, "startup waiting");
    require(serial.drain() == zero, "startup zero frame");
    require(!gimbal.set_velocity(6, -2), "no nonzero before first heart");
    gimbal.process_io(10000);
    require(serial.drain().empty(), "zero is periodic, not every call");
    serial.send(hearts[0]);
    require(gimbal.process_io(20000) && gimbal.status().ready, "first heart resets input");
    serial.drain();
    require(gimbal.set_velocity(6, -2), "accept fresh target");
    require(serial.drain() == moving, "command bytes and CRC match contract");
    serial.send(hearts[1]);
    require(!gimbal.process_io(40000), "normal heart must not reset input");
    require(serial.drain().empty(), "process_io must not replay old nonzero target");
    serial.send(hearts[4]);
    require(gimbal.process_io(60000) && !gimbal.status().ready, "fault disables motion");
    require(serial.drain() == zero, "fault zero command");
    serial.send(hearts[2]);
    require(gimbal.process_io(80000) && gimbal.status().ready, "fault recovery resets input");
    require(serial.drain().empty(), "recovery has no cached nonzero target");
    require(gimbal.set_velocity(6, -2), "fresh target after recovery");
    serial.drain();
    auto corrupt = hearts[1];
    corrupt[5] ^= 1;
    serial.send(corrupt);
    gimbal.process_io(300000);
    require(gimbal.status().ready, "bad CRC does not immediately stop link");
    require(gimbal.process_io(380000) && !gimbal.status().ready, "bad heart must not refresh 300ms timeout");
    require(serial.drain() == zero, "heart timeout sends zero");
    serial.send(hearts[3]);
    require(gimbal.process_io(400000) && gimbal.status().ready, "command timeout heart is not local fault");
    gimbal.stop();
    require(serial.drain() == zero, "explicit stop frame");
    serial.send(hearts[5]);
    require(!gimbal.process_io(420000) && gimbal.status().ready,
            "UART receive-error heart allows fresh command recovery");
    require(gimbal.status().heart == lingmu::GimbalHeartState::ReceiveError,
            "receive-error heart state retained");
    require(gimbal.set_velocity(6, -2), "next command after receive error");
    require(serial.drain() == moving, "receive-error recovery frame");
    for (const auto invalid : {std::numeric_limits<double>::quiet_NaN(),
             std::numeric_limits<double>::infinity(), 2147484.0}) {
        bool rejected = false;
        try { gimbal.set_velocity(invalid, 0); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "invalid speed rejected");
    }
}

void framing_states() {
    Serial serial;
    lingmu::Gimbal gimbal(serial.config());
    gimbal.process_io(0);
    serial.drain();
    // 整包跨越 20 ms，但每个状态内不超过 20 ms，仍应合法。
    for (std::size_t index = 0; index < hearts[0].size(); ++index) {
        serial.send(&hearts[0][index], 1);
        gimbal.process_io(static_cast<std::int64_t>(index + 1) * 10000);
        serial.drain();
    }
    require(gimbal.status().ready, "per-state timeout is not total-packet timeout");
    // A5 A5 5A 不复用第二个 A5。错误输入不应刷新心跳时间。
    const std::array<std::uint8_t, 8> overlap{0xa5, 0xa5, 0x5a, 2, 0x20, 0, 0x1a, 0xa4};
    serial.send(overlap.data(), overlap.size());
    gimbal.process_io(360000);
    serial.drain();
    require(gimbal.process_io(370000) && !gimbal.status().ready, "error byte must not be reused");
    serial.drain();
    // CRC 状态内第一个字节不续时：间隔虽仅 6ms，总驻留已超过20ms。
    serial.send(hearts[0].data(), 5);
    gimbal.process_io(380000);
    serial.drain();
    serial.send(&hearts[0][5], 1);
    gimbal.process_io(395000);
    serial.drain();
    gimbal.process_io(400001); // 无新字节时也执行状态超时。
    serial.drain();
    serial.send(&hearts[0][6], 1);
    gimbal.process_io(401000);
    require(!gimbal.status().ready, "partial bytes do not refresh state dwell timer");
    serial.drain();
    serial.send(hearts[0]);
    require(gimbal.process_io(402000) && gimbal.status().ready, "fresh frame after reset");
}

void reconnect() {
    Serial first;
    char directory[] = "/tmp/lingmu-gimbal-XXXXXX";
    require(::mkdtemp(directory) != nullptr, "create temporary port directory");
    const auto path = std::string(directory) + "/uart";
    struct Cleanup {
        std::string path, directory;
        ~Cleanup() { ::unlink(path.c_str()); ::rmdir(directory.c_str()); }
    } cleanup{path, directory};
    auto config = first.config();
    config.device = path;
    lingmu::Gimbal gimbal(config);
    require(!gimbal.process_io(0), "missing port starts unavailable");
    require(::symlink(first.path.c_str(), path.c_str()) == 0, "connect first port");
    gimbal.process_io(499999);
    require(first.drain().empty(), "retry waits configured interval");
    gimbal.process_io(500000);
    require(first.drain() == zero, "retry opens with zero command");
    first.send(hearts[0]);
    require(gimbal.process_io(501000), "first link ready");
    gimbal.set_velocity(6, -2);
    first.drain();
    ::close(first.master);
    first.master = -1;
    require(gimbal.process_io(502000) && !gimbal.status().ready, "hangup clears input");
    Serial second;
    ::unlink(path.c_str());
    require(::symlink(second.path.c_str(), path.c_str()) == 0, "connect replacement port");
    gimbal.process_io(1001999);
    require(second.drain().empty(), "hangup retry waits 500ms");
    gimbal.process_io(1002000);
    require(second.drain() == zero, "reopen must not replay moving frame");
    second.send(hearts[0]);
    require(gimbal.process_io(1003000) && gimbal.status().ready, "replacement link recovers");
    require(second.drain().empty(), "recovered link waits fresh control input");
}

}  // namespace

int main() {
    try {
        basic_commands_and_recovery();
        framing_states();
        reconnect();
        std::cout << "Gimbal v2 serial checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
