#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace lingmu::video {

// JSON 是外部文件格式；后续采集和编码代码只接收这个有明确类型的配置对象。
// 零初值不作为缺字段时的默认值，配置文件中的所有字段都必须存在。
class Config {
public:
    // 加载并校验配置，不打开摄像头或视频输出文件。
    static Config load(const std::filesystem::path& path);
    // main() 在启动业务线程前调用一次；重复初始化视为程序错误。
    static void init(const std::filesystem::path& path);
    // 返回进程内只读配置；初始化前访问是程序错误。
    static const Config& instance();
    // 非法配置抛出带字段名的异常。
    void validate() const;
    void log_info() const;

    std::string device;
    std::string output;
    std::string signaling_server_url;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t fps = 0;
    std::uint32_t bitrate = 0;  // bit/s
    std::uint32_t gop = 0;
    std::uint32_t buffers = 0;
    std::uint64_t frames = 0;  // 编码帧数上限，0 表示持续运行。
    std::uint32_t rotation = 0;  // 旋转角度，单位为度；支持 0（不旋转）和 180。
    std::string shared_memory_name;
    std::uint32_t shared_memory_slots = 0;  // 供 detector 读取的共享槽位，与 buffers 独立。

private:
    static void validate_path(const std::string& value, const char* field);
    static void validate_positive(std::uint32_t value, const char* field);
};

}  // namespace lingmu::video
