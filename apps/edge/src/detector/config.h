#pragma once

#include <filesystem>
#include <string>

namespace lingmu::detector {

class Config {
public:
    // 路径相对程序的工作目录；加载配置时不打开模型文件。
    static Config load(const std::filesystem::path& path);
    // main() 在启动业务线程前调用一次；重复初始化视为程序错误。
    static void init(const std::filesystem::path& path);
    // 返回进程内只读配置；初始化前访问是程序错误。
    static const Config& instance();
    void validate() const;

    std::string model;
    std::string target;
    float confidence_threshold = 0.0F;
    float nms_threshold = 0.0F;

private:
    static void validate_path(const std::string& value, const char* field);
};

}  // namespace lingmu::detector
