#include "logging.h"
#include "supervisor.h"

#include <climits>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <string>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace {

std::filesystem::path executable_path() {
    std::string buffer(PATH_MAX, '\0');
    const ssize_t size = ::readlink("/proc/self/exe", buffer.data(), buffer.size());
    if (size < 0)
        throw std::system_error(errno, std::generic_category(),
                                "readlink /proc/self/exe");
    if (static_cast<size_t>(size) >= buffer.size())
        throw std::runtime_error("executable path is too long");
    buffer.resize(static_cast<size_t>(size));
    return std::filesystem::path(buffer);
}

}  // namespace

int main() {
    int exit_code = 0;
    try {
        lingmu::common::init_logging("launcher");

        const auto directory = executable_path().parent_path();
        const std::vector<lingmu::launcher::ChildProcess> processes{
            // controller 与 detector 启动后等待输入，video 最后创建共享帧并采集；
            // 与三终端联调时的启动顺序一致。
            {"controller", (directory / "controller").string()},
            {"detector", (directory / "detector").string()},
            {"video", (directory / "video").string()},
        };
        spdlog::info("Edge launcher starting: children=controller,detector,video");
        exit_code = lingmu::launcher::supervise(processes);
    } catch (const std::exception& error) {
        spdlog::error("Edge launcher failed: {}", error.what());
        exit_code = 1;
    }

    spdlog::default_logger()->flush();
    spdlog::shutdown();
    return exit_code;
}
