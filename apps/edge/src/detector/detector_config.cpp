#include "detector_config.h"

#include <cmath>
#include <fstream>
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace lingmu {

DetectorConfig DetectorConfig::load(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input)
        throw std::runtime_error(path.string() + ": cannot open configuration file; run detector from the project root");
    try {
        const auto document = nlohmann::json::parse(input);
        if (input.bad()) throw std::runtime_error("failed while reading configuration file");
        if (!document.is_object()) throw std::invalid_argument("root: must be a JSON object");
        DetectorConfig config;
        // at 要求字段存在，get<std::string> 要求值是字符串，不提供隐式默认值。
        config.model = document.at("model").get<std::string>();
        config.target = document.at("target").get<std::string>();
        const auto& threshold = document.at("confidence_threshold");
        if (!threshold.is_number())
            throw std::invalid_argument("confidence_threshold: must be a number");
        config.confidence_threshold = threshold.get<float>();
        const auto& nms_threshold = document.at("nms_threshold");
        if (!nms_threshold.is_number())
            throw std::invalid_argument("nms_threshold: must be a number");
        config.nms_threshold = nms_threshold.get<float>();
        config.validate();
        return config;
    } catch (const std::exception& error) {
        throw std::runtime_error(path.string() + ": " + error.what());
    }
}

void DetectorConfig::validate_path(const std::string& value, const char* field) {
    if (value.find_first_not_of(" \t\r\n") == std::string::npos ||
        value.find('\0') != std::string::npos)
        throw std::invalid_argument(std::string(field) + ": must be a non-empty path without NUL bytes");
}

void DetectorConfig::validate() const {
    validate_path(model, "model");
    if (!std::isfinite(confidence_threshold) || confidence_threshold < 0.0F ||
        confidence_threshold > 1.0F)
        throw std::invalid_argument("confidence_threshold: must be between 0 and 1");
    if (!std::isfinite(nms_threshold) || nms_threshold < 0.0F || nms_threshold > 1.0F)
        throw std::invalid_argument("nms_threshold: must be between 0 and 1");
}

}  // namespace lingmu
