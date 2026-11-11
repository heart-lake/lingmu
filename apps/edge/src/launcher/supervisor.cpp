#include "supervisor.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <algorithm>
#include <spdlog/spdlog.h>
#include <sys/wait.h>
#include <system_error>
#include <thread>
#include <unistd.h>

namespace lingmu::launcher {
namespace {

constexpr auto kPollInterval = std::chrono::milliseconds(100);
constexpr auto kGracefulStopTimeout = std::chrono::seconds(5);

// 日志库已启动后台线程；信号处理器只写无锁原子停止标志。
std::atomic_bool stop_requested{false};
static_assert(std::atomic_bool::is_always_lock_free,
              "signal handling requires a lock-free stop flag");

void request_stop(int) { stop_requested.store(true); }

void install_stop_handlers() {
    struct sigaction action{};
    action.sa_handler = request_stop;
    ::sigemptyset(&action.sa_mask);
    if (::sigaction(SIGINT, &action, nullptr) < 0 ||
        ::sigaction(SIGTERM, &action, nullptr) < 0 ||
        ::sigaction(SIGHUP, &action, nullptr) < 0)
        throw std::system_error(errno, std::generic_category(), "sigaction");
}

struct RunningProcess {
    ChildProcess spec;
    pid_t pid = -1;
    bool exited = false;
    int exit_code = 0;
};

void verify_executable(const ChildProcess& process) {
    if (::access(process.path.c_str(), X_OK) < 0)
        throw std::system_error(errno, std::generic_category(),
                                "cannot execute " + process.path);
}

pid_t spawn_process(const ChildProcess& process) {
    const pid_t pid = ::fork();
    if (pid < 0)
        throw std::system_error(errno, std::generic_category(), "fork");

    if (pid == 0) {
        ::execl(process.path.c_str(), process.path.c_str(),
                static_cast<char*>(nullptr));
        // execl 仅在失败时返回；直接退出，避免子进程进入监督循环。
        std::fprintf(stderr, "Cannot execute %s: %s\\n", process.path.c_str(),
                     std::strerror(errno));
        std::_Exit(127);
    }
    return pid;
}

int decode_exit_status(int status) {
    if (WIFEXITED(status))
        return WEXITSTATUS(status);
    if (WIFSIGNALED(status))
        return 128 + WTERMSIG(status);
    return 1;
}

}  // namespace

int supervise(const std::vector<ChildProcess>& processes) {
    if (processes.empty())
        throw std::runtime_error("no child process to supervise");

    for (const auto& process : processes)
        verify_executable(process);

    install_stop_handlers();

    std::vector<RunningProcess> running;
    running.reserve(processes.size());
    for (const auto& process : processes) {
        const pid_t pid = spawn_process(process);
        running.push_back({process, pid});
        spdlog::info("Child started: name={}, pid={}, path={}",
                     process.name, pid, process.path);
    }

    const auto stop_running = [&running](int signal) {
        for (const auto& process : running) {
            if (process.exited)
                continue;
            const int result = ::kill(process.pid, signal);
            // 子进程刚退出时可能收到 ESRCH，不视为发信号失败。
            if (result < 0 && errno != ESRCH)
                spdlog::warn("Failed to signal child: name={}, signal={}, error={}",
                             process.spec.name, signal, errno);
        }
    };
    const auto any_exited = [&running]() {
        return std::any_of(running.begin(), running.end(),
                           [](const RunningProcess& process) { return process.exited; });
    };
    const auto all_exited = [&running]() {
        return std::all_of(running.begin(), running.end(),
                           [](const RunningProcess& process) { return process.exited; });
    };
    const auto reap_exited = [&running]() {
        for (auto& process : running) {
            if (process.exited)
                continue;
            int status = 0;
            const pid_t pid = ::waitpid(process.pid, &status, WNOHANG);
            if (pid == 0)
                continue;
            if (pid < 0 && errno == EINTR)
                continue;
            if (pid < 0)
                throw std::system_error(errno, std::generic_category(), "waitpid");

            process.exited = true;
            process.exit_code = decode_exit_status(status);
            spdlog::info("Child exited: name={}, pid={}, code={}",
                         process.spec.name, process.pid, process.exit_code);
        }
    };

    bool stop_signal_sent = false;
    bool kill_signal_sent = false;
    auto stop_requested_at = std::chrono::steady_clock::now();
    while (!all_exited()) {
        reap_exited();
        if (all_exited())
            break;

        // 聚合进程不自动重启；任一子进程退出即停止其余子进程，
        // 由调用方根据退出码决定是否重新启动。
        if (stop_requested.load() || any_exited()) {
            if (!stop_signal_sent) {
                spdlog::info("Stopping remaining children");
                stop_running(SIGTERM);
                stop_signal_sent = true;
                stop_requested_at = std::chrono::steady_clock::now();
            } else if (!kill_signal_sent &&
                       std::chrono::steady_clock::now() - stop_requested_at >=
                           kGracefulStopTimeout) {
                spdlog::warn("Children did not stop in time; killing them");
                stop_running(SIGKILL);
                kill_signal_sent = true;
            }
        }
        std::this_thread::sleep_for(kPollInterval);
    }

    int exit_code = 0;
    for (const auto& process : running) {
        if (process.exit_code == 0)
            continue;
        spdlog::warn("Child failed: name={}, code={}",
                     process.spec.name, process.exit_code);
        if (exit_code == 0)
            exit_code = process.exit_code;
    }
    spdlog::info("All children exited: code={}", exit_code);
    return exit_code;
}

}  // namespace lingmu::launcher
