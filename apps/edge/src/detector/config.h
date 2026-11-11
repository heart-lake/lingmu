#pragma once

#include <string>

namespace lingmu::detector {

class Config {
public:
    // 首次调用时从 config/edge.json 加载进程内只读配置。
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
