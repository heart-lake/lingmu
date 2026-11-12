#include "parameter_protocol.h"

#include <cmath>
#include <stdexcept>

namespace lingmu::controller {
namespace {

using Json = nlohmann::json;

constexpr double kMinKp = -100;
constexpr double kMaxKp = 100;
constexpr double kMaxDeadzonePixels = 4096;
// 执行端 500 steps/s 按 2048 steps/rev 转换并截断为整数毫度。
constexpr double kMaxSpeedDegS = 87.89;

const Json& required_field(const Json& object, const char* name) {
    const auto field = object.find(name);
    if (field == object.end())
        throw std::invalid_argument(std::string(name) + ": required field");
    return *field;
}

const Json& required_object(const Json& object, const char* name) {
    const auto& field = required_field(object, name);
    if (!field.is_object())
        throw std::invalid_argument(std::string(name) + ": must be an object");
    return field;
}

double read_number(const Json& object, const char* name) {
    const auto& field = required_field(object, name);
    if (!field.is_number())
        throw std::invalid_argument(std::string(name) + ": must be a number");
    const auto value = field.get<double>();
    if (!std::isfinite(value))
        throw std::invalid_argument(std::string(name) + ": must be finite");
    return value;
}

std::uint64_t read_version(const Json& object, const char* name) {
    const auto& field = required_field(object, name);
    if (!field.is_number_integer())
        throw std::invalid_argument(std::string(name) + ": must be an integer");
    if (field.is_number_unsigned()) {
        const auto value = field.get<std::uint64_t>();
        if (value >= 1 && value <= kMaxParameterVersion)
            return value;
    } else {
        const auto value = field.get<std::int64_t>();
        if (value >= 1 &&
            static_cast<std::uint64_t>(value) <= kMaxParameterVersion)
            return static_cast<std::uint64_t>(value);
    }
    throw std::invalid_argument(std::string(name) +
                                ": must be between 1 and 9007199254740991");
}

bool valid_request_character(char character) {
    return (character >= 'A' && character <= 'Z') ||
           (character >= 'a' && character <= 'z') ||
           (character >= '0' && character <= '9') ||
           character == '_' || character == '.' || character == ':' ||
           character == '-';
}

std::string read_request_id(const Json& message) {
    const auto& field = required_field(message, "request_id");
    if (!field.is_string())
        throw std::invalid_argument("request_id: must be a string");
    const auto& request_id = field.get_ref<const std::string&>();
    if (request_id.empty() || request_id.size() > 64)
        throw std::invalid_argument("request_id: must contain 1 to 64 characters");
    for (const auto character : request_id) {
        if (!valid_request_character(character))
            throw std::invalid_argument(
                "request_id: only letters, digits, _, ., : and - are allowed");
    }
    return request_id;
}

PControlParameters read_axis(const Json& parameters, const char* name) {
    try {
        const auto& axis = required_object(parameters, name);
        return {read_number(axis, "kp"),
                read_number(axis, "deadzone_pixels"),
                read_number(axis, "max_speed_deg_s")};
    } catch (const std::invalid_argument& error) {
        throw std::invalid_argument(std::string(name) + ": " + error.what());
    }
}

void validate_axis(const char* name, const PControlParameters& parameters) {
    if (!std::isfinite(parameters.kp) || parameters.kp < kMinKp ||
        parameters.kp > kMaxKp)
        throw std::invalid_argument(std::string(name) +
                                    ".kp: must be finite and between -100 and 100");
    if (!std::isfinite(parameters.deadzone_pixels) ||
        parameters.deadzone_pixels < 0 ||
        parameters.deadzone_pixels > kMaxDeadzonePixels)
        throw std::invalid_argument(std::string(name) +
            ".deadzone_pixels: must be finite and between 0 and 4096");
    if (!std::isfinite(parameters.max_speed_deg_s) ||
        parameters.max_speed_deg_s < 0 ||
        parameters.max_speed_deg_s > kMaxSpeedDegS)
        throw std::invalid_argument(std::string(name) +
            ".max_speed_deg_s: must be finite and between 0 and 87.89");
}

Json axis_json(const PControlParameters& parameters) {
    return {{"kp", parameters.kp},
            {"deadzone_pixels", parameters.deadzone_pixels},
            {"max_speed_deg_s", parameters.max_speed_deg_s}};
}

}  // namespace

std::optional<ParameterRequest> parse_parameter_request(const Json& message) {
    if (!message.is_object())
        return std::nullopt;
    const auto type = message.find("type");
    if (type == message.end() || !type->is_string())
        return std::nullopt;
    const auto& name = type->get_ref<const std::string&>();
    if (name != "get_parameters" && name != "set_parameters")
        return std::nullopt;

    if (read_version(message, "protocol_version") != kParameterProtocolVersion)
        throw std::invalid_argument("protocol_version: unsupported version");

    ParameterRequest request{};
    request.type = name == "get_parameters" ? ParameterRequest::Type::Get :
                                             ParameterRequest::Type::Set;
    request.request_id = read_request_id(message);
    if (request.type == ParameterRequest::Type::Set) {
        request.version = read_version(message, "version");
        const auto& parameters = required_object(message, "parameters");
        request.parameters = {read_axis(parameters, "pan"),
                              read_axis(parameters, "tilt")};
        validate_tunable_parameters(request.parameters);
    }
    return request;
}

void validate_tunable_parameters(const TunableParameters& parameters) {
    validate_axis("pan", parameters.pan);
    validate_axis("tilt", parameters.tilt);
}

Json parameters_json(const TunableParameters& parameters) {
    validate_tunable_parameters(parameters);
    return {{"pan", axis_json(parameters.pan)},
            {"tilt", axis_json(parameters.tilt)}};
}

Json parameter_limits_json() {
    return {{"kp", {{"min", kMinKp}, {"max", kMaxKp}}},
            {"deadzone_pixels", {{"min", 0}, {"max", kMaxDeadzonePixels}}},
            {"max_speed_deg_s", {{"min", 0}, {"max", kMaxSpeedDegS}}}};
}

}  // namespace lingmu::controller
