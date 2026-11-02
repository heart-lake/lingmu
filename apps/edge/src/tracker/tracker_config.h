#pragma once

#include "gimbal.h"
#include "tracker_controller.h"

#include <cstdint>
#include <filesystem>

namespace lingmu {

class TrackerConfig {
public:
    // JSON 时间以毫秒填写，加载后转换为微秒；所有字段必须存在。
    static TrackerConfig load(const std::filesystem::path& path);
    // 校验后写入同目录临时文件，完整写入并关闭后替换目标文件。
    void save(const std::filesystem::path& path) const;
    void validate() const;
    void log_info() const;

    // 零初值用于初始化，不是缺少 JSON 字段时的回退值。
    TrackerParameters parameters{};
    std::int64_t control_period_us = 0;
    GimbalConfig gimbal;

private:
    static void validate_axis(const char* name,
                              const PControlParameters& control);
};

}  // namespace lingmu
