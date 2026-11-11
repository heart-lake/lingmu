#include "supervisor.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace {

constexpr auto kStopTimeout = std::chrono::seconds(5);

void expect(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

class TempDirectory {
public:
    TempDirectory() {
        std::filesystem::path template_path =
            std::filesystem::temp_directory_path() /
            "lingmu-launcher-test-XXXXXX";
        path_ = template_path.string();
        if (::mkdtemp(path_.data()) == nullptr)
            throw std::system_error(errno, std::generic_category(), "mkdtemp");
    }

    ~TempDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }

    std::filesystem::path path() const { return path_; }

private:
    std::string path_;
};

std::string write_script(const std::filesystem::path& directory,
                         const std::string& name, const std::string& content) {
    const auto path = directory / name;
    std::ofstream file(path, std::ios::trunc);
    file << content;
    file.close();
    if (::chmod(path.c_str(), 0755) < 0)
        throw std::system_error(errno, std::generic_category(), "chmod");
    return path.string();
}

void check_failing_child_stops_others() {
    TempDirectory directory;
    const auto marker = directory.path() / "terminated";
    const auto sleeper = write_script(directory.path(), "sleeper",
        "#!/bin/sh\n"
        "trap 'touch " + marker.string() + "; exit 0' TERM\n"
        "while :; do sleep 0.2; done\n");
    const auto failing = write_script(directory.path(), "failing",
        "#!/bin/sh\nexit 7\n");

    const std::vector<lingmu::launcher::ChildProcess> processes{
        {"sleeper", sleeper},
        {"failing", failing},
    };
    const auto started = std::chrono::steady_clock::now();
    const int code = lingmu::launcher::supervise(processes);
    const auto elapsed = std::chrono::steady_clock::now() - started;

    expect(code == 7, "failed child exit code was not propagated");
    expect(std::filesystem::exists(marker),
           "running child was not terminated gracefully");
    expect(elapsed < kStopTimeout,
           "supervisor waited for graceful stop timeout unexpectedly");
    spdlog::info("launcher: fail-fast stop elapsed_ms={}",
                 std::chrono::duration_cast<std::chrono::milliseconds>(elapsed)
                     .count());
}

void check_all_children_succeed() {
    TempDirectory directory;
    const auto exiting = write_script(directory.path(), "exiting",
        "#!/bin/sh\nexit 0\n");

    const std::vector<lingmu::launcher::ChildProcess> processes{
        {"first", exiting},
        {"second", exiting},
    };
    expect(lingmu::launcher::supervise(processes) == 0,
           "successful children produced a failure code");
}

void check_missing_executable_fails_before_start() {
    TempDirectory directory;
    const auto started_marker = directory.path() / "started";
    const auto sleeper = write_script(directory.path(), "sleeper",
        "#!/bin/sh\n"
        "touch " + started_marker.string() + "\n"
        "while :; do sleep 0.2; done\n");
    const auto missing = (directory.path() / "missing").string();

    const std::vector<lingmu::launcher::ChildProcess> processes{
        {"missing", missing},
        {"sleeper", sleeper},
    };
    bool thrown = false;
    try {
        lingmu::launcher::supervise(processes);
    } catch (const std::system_error&) {
        thrown = true;
    }
    expect(thrown, "missing executable did not fail supervise");
    expect(!std::filesystem::exists(started_marker),
           "children were started before executable verification finished");
}

}  // namespace

int main() {
    try {
        check_failing_child_stops_others();
        check_all_children_succeed();
        check_missing_executable_fails_before_start();
        spdlog::info("launcher: all checks passed");
        return 0;
    } catch (const std::exception& error) {
        spdlog::error("launcher: {}", error.what());
        return 1;
    }
}
