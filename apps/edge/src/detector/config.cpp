#include "config.h"
#include "config_json.h"

#include <cmath>
#include <fstream>
#include <stdexcept>

namespace lingmu::detector {
namespace {

using Json = common::Json;

constexpr char kConfigPath[] = "config/edge.json";

// 模型路径相对程序的工作目录；加载配置时不打开模型文件。
Config load_config(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input)
        throw std::runtime_error(path.string() + ": cannot open configuration file; run detector from the project root");
    try {
        const auto root = Json::parse(input);
        if (input.bad()) throw std::runtime_error("failed while reading configuration file");
        if (!root.is_object()) throw std::invalid_argument("root: must be a JSON object");
        const auto& section =
            common::required_object(root, "detector");
        Config config;
        // 公共读取函数要求字段存在且类型匹配，不提供隐式默认值。
        config.model = common::read_string(section, "model");
        config.target = common::read_string(section, "target");
        config.confidence_threshold =
            common::read_number<float>(section, "confidence_threshold");
        config.nms_threshold =
            common::read_number<float>(section, "nms_threshold");
        config.validate();
        return config;
    } catch (const std::exception& error) {
        throw std::runtime_error(path.string() + ": " + error.what());
    }
}

}  // namespace

const Config& Config::instance() {
    static const Config config = load_config(kConfigPath);
    return config;
}

void Config::validate_path(const std::string& value, const char* field) {
    if (value.find_first_not_of(" \t\r\n") == std::string::npos ||
        value.find('\0') != std::string::npos)
        throw std::invalid_argument(std::string(field) + ": must be a non-empty path without NUL bytes");
}

void Config::validate() const {
    validate_path(model, "model");
    if (!std::isfinite(confidence_threshold) || confidence_threshold < 0.0F ||
        confidence_threshold > 1.0F)
        throw std::invalid_argument("confidence_threshold: must be between 0 and 1");
    if (!std::isfinite(nms_threshold) || nms_threshold < 0.0F || nms_threshold > 1.0F)
        throw std::invalid_argument("nms_threshold: must be between 0 and 1");
}

}  // namespace lingmu::detector
