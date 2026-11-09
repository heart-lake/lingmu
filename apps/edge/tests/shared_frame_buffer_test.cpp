#include "shared_frame_buffer.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>

namespace {

constexpr std::uint32_t kWidth = 640;
constexpr std::uint32_t kHeight = 480;
constexpr std::size_t kFrameBytes = 614400;  // 640×480，YUYV 每像素 2 字节。
constexpr std::uint64_t kStressFrames = 512;

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

// 测试用管道只传帧编号和阶段确认，像素必须通过被测共享内存传递。
class Pipe {
public:
    Pipe() { if (::pipe(fds_) < 0) throw std::runtime_error("pipe failed"); }
    ~Pipe() { close_read(); close_write(); }
    void close_read() { if (fds_[0] >= 0) ::close(fds_[0]); fds_[0] = -1; }
    void close_write() { if (fds_[1] >= 0) ::close(fds_[1]); fds_[1] = -1; }
    void send(std::uint64_t value) {
        if (::write(fds_[1], &value, sizeof(value)) != sizeof(value))
            throw std::runtime_error("pipe write failed");
    }
    std::uint64_t receive() {
        std::uint64_t value = 0;
        if (::read(fds_[0], &value, sizeof(value)) != sizeof(value))
            throw std::runtime_error("pipe read failed");
        return value;
    }
private:
    int fds_[2]{-1, -1};
};

template <typename Action>
pid_t start_child(Action action) {
    const auto process = ::fork();
    if (process < 0) throw std::runtime_error("fork failed");
    if (process == 0) {
        try {
            action();
            // 不析构 fork 继承的创建方对象；子进程只清理自己打开的实例。
            ::_exit(0);
        } catch (const std::exception& error) {
            spdlog::error("shared frame child: {}", error.what());
            ::_exit(1);
        }
    }
    return process;
}

void wait_child(pid_t process) {
    int status = 0;
    expect(::waitpid(process, &status, 0) == process, "waitpid failed");
    expect(WIFEXITED(status) && WEXITSTATUS(status) == 0, "shared frame child failed");
}

std::string object_name(const char* suffix) {
    return "/lingmu_frames_test_" + std::to_string(::getpid()) + "_" + suffix;
}

lingmu::FrameDescriptor description(const std::string& name, std::uint64_t frame_id) {
    // 单槽位进程测试使用槽位 0；采集时间与编号有确定关系，便于验证。
    return lingmu::FrameDescriptor(frame_id, static_cast<std::int64_t>(frame_id) * 1000,
        name, 0, kWidth, kHeight, V4L2_PIX_FMT_YUYV, 1280, kFrameBytes);
}

void fill_frame(std::vector<std::uint8_t>& pixels, std::uint64_t frame_id) {
    pixels.resize(kFrameBytes);
    std::fill(pixels.begin(), pixels.end(), static_cast<std::uint8_t>(frame_id));
    // 前八字节保存完整编号，后续字节填入本帧特有的模式，检查整帧是否混入其他帧。
    std::memcpy(pixels.data(), &frame_id, sizeof(frame_id));
}

void check_process_round_trip_and_lifetime() {
    const auto name = object_name("lifetime");
    Pipe ready;
    Pipe notification;
    pid_t process = -1;
    {
        auto writer = lingmu::common::SharedFrameBuffer::create(name, 1, kWidth, kHeight);
        process = start_child([&] {
            ready.close_read();
            notification.close_write();
            std::vector<std::uint8_t> pixels;
            {
                auto reader = lingmu::common::SharedFrameBuffer::open(name);
                ready.send(1);
                const auto frame_id = notification.receive();
                expect(reader.try_read(description(name, frame_id), pixels),
                       "child could not read the frame written after fork");
            }
            std::vector<std::uint8_t> expected;
            fill_frame(expected, 1);
            expect(pixels == expected, "copied pixels changed after closing the mapping");
        });
        ready.close_write();
        notification.close_read();
        expect(ready.receive() == 1, "reader did not open shared memory");
        std::vector<std::uint8_t> pixels;
        fill_frame(pixels, 1);
        expect(writer.try_write(1, 1000, pixels.data(), pixels.size()).has_value(),
               "initial shared write failed");
    }
    // 创建方已经解除映射并移除名称；子进程已有的映射仍应读取到正确图像。
    notification.send(1);
    wait_child(process);
    const int fd = ::shm_open(name.c_str(), O_RDWR, 0);
    const int error = errno;
    if (fd >= 0) ::close(fd);
    expect(fd < 0 && error == ENOENT, "creator did not unlink its shared object");
}

void check_ring_and_stale_descriptors() {
    const auto name = object_name("ring");
    auto writer = lingmu::common::SharedFrameBuffer::create(name, 2, kWidth, kHeight);
    {
        auto reader = lingmu::common::SharedFrameBuffer::open(name);
    }
    // 关闭打开方不能删除创建方仍在使用的对象。
    auto reader = lingmu::common::SharedFrameBuffer::open(name);
    try {
        auto duplicate = lingmu::common::SharedFrameBuffer::create(name, 2, kWidth, kHeight);
        throw std::runtime_error("duplicate creator unexpectedly succeeded");
    } catch (const std::system_error& error) {
        expect(error.code().value() == EEXIST, "duplicate creation failed unexpectedly");
    }

    std::vector<std::uint8_t> source;
    fill_frame(source, 1);
    const auto first = writer.try_write(1, 1000, source.data(), source.size());
    fill_frame(source, 2);
    const auto second = writer.try_write(2, 2000, source.data(), source.size());
    fill_frame(source, 3);
    const auto third = writer.try_write(3, 3000, source.data(), source.size());
    expect(first && second && third, "uncontended ring write failed");
    expect(first->slot_index() == 0 && second->slot_index() == 1 && third->slot_index() == 0,
           "writer did not cycle through the slots");

    std::vector<std::uint8_t> pixels{17, 18};
    expect(!reader.try_read(*first, pixels), "overwritten frame descriptor was accepted");
    expect(pixels == std::vector<std::uint8_t>({17, 18}), "failed read changed its destination");
    auto mismatch = *third;
    mismatch.stride(1282);
    expect(!reader.try_read(mismatch, pixels), "mismatched format metadata was accepted");
    expect(reader.try_read(*third, pixels), "latest valid frame was discarded with an old notice");
    expect(pixels == source, "latest frame pixels differ");
    expect(!reader.try_read(*third, pixels), "same reader accepted a duplicate frame");
    fill_frame(source, 4);
    expect(writer.try_write(4, 4000, source.data(), source.size()).has_value(), "frame 4 failed");
    fill_frame(source, 5);
    expect(writer.try_write(5, 5000, source.data(), source.size()).has_value(), "frame 5 failed");
    std::vector<std::uint8_t> expected;
    fill_frame(expected, 3);
    expect(pixels == expected, "slot reuse changed the previously copied image");
}

void check_concurrent_copies() {
    const auto name = object_name("concurrent");
    auto writer = lingmu::common::SharedFrameBuffer::create(name, 1, kWidth, kHeight);
    Pipe notification;
    Pipe response;
    const auto process = start_child([&] {
        notification.close_write();
        response.close_read();
        auto reader = lingmu::common::SharedFrameBuffer::open(name);
        response.send(1);
        std::vector<std::uint8_t> pixels;
        std::vector<std::uint8_t> expected;
        const auto initial_id = notification.receive();
        expect(reader.try_read(description(name, initial_id), pixels), "initial concurrent read failed");
        fill_frame(expected, initial_id);
        expect(pixels == expected, "initial concurrent pixels differ");
        response.send(1);

        std::uint64_t copied = 0;
        for (auto id = notification.receive(); id != 0; id = notification.receive()) {
            if (reader.try_read(description(name, id), pixels)) {
                fill_frame(expected, id);
                expect(pixels == expected, "concurrent read contains pixels from another frame");
                ++copied;
            }
        }
        response.send(copied);  // 已处理完所有并发通知，等待最后一帧。
        const auto final_id = notification.receive();
        expect(reader.try_read(description(name, final_id), pixels), "final concurrent read failed");
        fill_frame(expected, final_id);
        expect(pixels == expected, "final concurrent pixels differ");
    });
    notification.close_read();
    response.close_write();
    expect(response.receive() == 1, "concurrent reader did not open");
    std::vector<std::uint8_t> pixels;
    fill_frame(pixels, 1);
    expect(writer.try_write(1, 1000, pixels.data(), pixels.size()).has_value(), "initial write failed");
    notification.send(1);
    expect(response.receive() == 1, "initial read was not acknowledged");

    std::uint64_t busy = 0;
    for (std::uint64_t id = 2; id < kStressFrames + 2; ++id) {
        fill_frame(pixels, id);
        if (writer.try_write(id, static_cast<std::int64_t>(id) * 1000, pixels.data(), pixels.size()))
            notification.send(id);
        else
            ++busy;
    }
    notification.send(0);
    const auto copied = response.receive();
    const auto final_id = kStressFrames + 2;
    fill_frame(pixels, final_id);
    expect(writer.try_write(final_id, static_cast<std::int64_t>(final_id) * 1000,
                           pixels.data(), pixels.size()).has_value(), "final write failed");
    notification.send(final_id);
    wait_child(process);
    spdlog::info("shared_frame_buffer: concurrent copies={}, busy writes skipped={}",
                 copied, busy);
}

}  // namespace

int main() {
    try {
        // 使用 spdlog 默认同步 logger，fork 前不启动后台日志线程。
        // 子进程失败时让管道写入报告错误，确保父进程仍能析构并清理共享对象。
        std::signal(SIGPIPE, SIG_IGN);
        check_process_round_trip_and_lifetime();
        check_ring_and_stale_descriptors();
        check_concurrent_copies();
        spdlog::info("shared_frame_buffer: all checks passed");
        return 0;
    } catch (const std::exception& error) {
        spdlog::error("shared_frame_buffer: {}", error.what());
        return 1;
    }
}
