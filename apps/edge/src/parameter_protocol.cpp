#include "parameter_protocol.h"

namespace lingmu {

using Json = nlohmann::json;

// 执行端 500 steps/s 按 2048 steps/rev 转换并截断为整数毫度。
constexpr double kMaxSpeedDegS = 87.89;

static std::optional<PControlParameters> read_axis(const Json& axis) {
    const auto kp = axis.find("kp");
    const auto deadzone = axis.find("deadzone_pixels");
    const auto max_speed = axis.find("max_speed_deg_s");
    if (kp == axis.end() || deadzone == axis.end() || max_speed == axis.end() ||
        !kp->is_number() || !deadzone->is_number() || !max_speed->is_number())
        return std::nullopt;

    const PControlParameters values{kp->get<double>(), deadzone->get<double>(),
                                    max_speed->get<double>()};
    if (values.kp < -100 || values.kp > 100 ||
        values.deadzone_pixels < 0 || values.deadzone_pixels > 4096 ||
        values.max_speed_deg_s < 0 || values.max_speed_deg_s > kMaxSpeedDegS)
        return std::nullopt;
    return values;
}

static Json parameter_axis_json(const PControlParameters& parameters) {
    return {{"kp", parameters.kp},
            {"deadzone_pixels", parameters.deadzone_pixels},
            {"max_speed_deg_s", parameters.max_speed_deg_s}};
}

std::optional<ParameterRequest> parse_parameter_request(const Json& message) {
    const auto type = message.find("type");
    const auto version = message.find("protocol_version");
    const auto request_id = message.find("request_id");
    const auto parameters = message.find("parameters");
    if (type == message.end() || *type != "set_parameters" ||
        version == message.end() || !version->is_number_integer() ||
        *version != kParameterProtocolVersion ||
        request_id == message.end() || !request_id->is_string() ||
        parameters == message.end())
        return std::nullopt;

    const auto pan = parameters->find("pan");
    const auto tilt = parameters->find("tilt");
    if (pan == parameters->end() || tilt == parameters->end())
        return std::nullopt;
    const auto pan_axis = read_axis(*pan);
    const auto tilt_axis = read_axis(*tilt);
    if (!pan_axis || !tilt_axis)
        return std::nullopt;
    return ParameterRequest{request_id->get<std::string>(), {*pan_axis, *tilt_axis}};
}

Json parameters_json(const TunableParameters& parameters) {
    return {{"pan", parameter_axis_json(parameters.pan)},
            {"tilt", parameter_axis_json(parameters.tilt)}};
}

}  // namespace lingmu
