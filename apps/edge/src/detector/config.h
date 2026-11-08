#pragma once

#include <filesystem>
#include <string>

namespace lingmu::detector {

class Config {
public:
    // 路径相对程序的工作目录；加载配置时不打开模型文件。
    static Config load(const std::filesystem::path& path);
    void validate() const;

    std::string model;
    std::string target;
    float confidence_threshold = 0.0F;
    float nms_threshold = 0.0F;

private:
    static void validate_path(const std::string& value, const char* field);
};

}  // namespace lingmu::detector
