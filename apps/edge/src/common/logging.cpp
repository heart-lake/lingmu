#include "logging.h"

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <spdlog/async.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>
#include <utility>

namespace lingmu::common {
namespace {

constexpr std::size_t kLogQueueSize = 8192;  // 沿用 spdlog 默认容量，单位为条。
constexpr std::size_t kLogWorkerCount = 1;  // 单个输出线程按入队顺序处理日志。
constexpr std::size_t kMaxLogFileSize = 10 * 1024 * 1024;  // 单文件 10 MiB。
constexpr std::size_t kMaxLogFiles = 3;  // 旧文件数，另外保留当前日志文件。
constexpr int kFlushIntervalSeconds = 1;  // 空闲时也定期刷新文件缓冲。

}  // namespace

void init_logging(const std::string& process_name) {
    auto console = std::make_shared<spdlog::sinks::stderr_color_sink_mt>();
    console->set_level(spdlog::level::debug);
    // %e 为毫秒，%n 为名称，%l 为级别，%v 为正文；%^/%$ 标记着色范围。
    console->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%n] [%^%l%$] %v");

    // 文件初始化失败时，也能通过 spdlog 向终端报告错误。
    auto startup_logger = std::make_shared<spdlog::logger>(process_name, console);
    startup_logger->set_level(spdlog::level::debug);
    spdlog::set_default_logger(std::move(startup_logger));

    const std::filesystem::path directory = "tmp/logs";
    std::filesystem::create_directories(directory);
    auto file = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
        (directory / (process_name + ".log")).string(),
        kMaxLogFileSize, kMaxLogFiles);
    file->set_level(spdlog::level::debug);
    file->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%n] [%l] %v");

    spdlog::init_thread_pool(kLogQueueSize, kLogWorkerCount);
    auto logger = std::make_shared<spdlog::async_logger>(process_name,
        spdlog::sinks_init_list{console, file}, spdlog::thread_pool(),
        // 队列满时等待空位，保留待输出的日志。
        spdlog::async_overflow_policy::block);
    logger->set_level(spdlog::level::debug);
    logger->flush_on(spdlog::level::err);
    spdlog::set_default_logger(std::move(logger));
    // spdlog 使用独立定时线程提交刷新请求，实际输出仍由日志线程完成。
    spdlog::flush_every(std::chrono::seconds(kFlushIntervalSeconds));
}

}  // namespace lingmu::common
