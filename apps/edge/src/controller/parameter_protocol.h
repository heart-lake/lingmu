#pragma once

#include "control_math.h"

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>

namespace lingmu::controller {

constexpr std::uint32_t kParameterProtocolVersion = 1;
constexpr std::uint64_t kMaxParameterVersion = 9007199254740991ULL;

struct TunableParameters {
    PControlParameters pan;
    PControlParameters tilt;
};

struct ParameterRequest {
    enum class Type { Get, Set };

    Type type;
    std::string request_id;
    std::uint64_t version = 0;
    TunableParameters parameters{};
};

// 其他消息返回 nullopt；调参消息缺字段、类型错误或越界时抛 invalid_argument。
std::optional<ParameterRequest> parse_parameter_request(
    const nlohmann::json& message);

void validate_tunable_parameters(const TunableParameters& parameters);
nlohmann::json parameters_json(const TunableParameters& parameters);
nlohmann::json parameter_limits_json();

}  // namespace lingmu::controller
