#pragma once

#include "gimbal.h"
#include "control_math.h"

#include <cstdint>
#include <filesystem>
#include <string>

namespace lingmu::tracker {

class Config {
public:
    // JSON 时间以毫秒填写，加载后转换为微秒；所有字段必须存在。
    static Config load(const std::filesystem::path& path);
    // 首次调用时从 config/edge.json 加载进程内只读配置。
    static const Config& instance();
    // 独占配置锁后只替换 tracker 分节，再完整写入临时文件并原子替换。
    void save(const std::filesystem::path& path) const;
    void validate() const;
    void log_info() const;

    // 零初值用于初始化，不是缺少 JSON 字段时的回退值。
    ControlParameters parameters{};
    std::string signaling_bind_address;
    std::uint32_t signaling_port = 0;
    std::int64_t control_period_us = 0;
    GimbalConfig gimbal;

private:
    static void validate_axis(const char* name,
                              const PControlParameters& control);
    static void validate_signaling(const std::string& bind_address,
                                   std::uint32_t port);
};

}  // namespace lingmu::tracker
