#pragma once

#include "control_math.h"

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>

namespace lingmu {

constexpr std::uint32_t kParameterProtocolVersion = 1;
constexpr std::uint64_t kMaxParameterVersion = 9007199254740991ULL;

struct TunableParameters {
    PControlParameters pan;
    PControlParameters tilt;
};

struct ParameterRequest {
    std::string request_id;
    TunableParameters parameters{};
};

// 只识别 set_parameters；客户端不读取或提交配置版本。
std::optional<ParameterRequest> parse_parameter_request(const nlohmann::json& message);
void validate_tunable_parameters(const TunableParameters& parameters);
nlohmann::json parameters_json(const TunableParameters& parameters);

}  // namespace lingmu
