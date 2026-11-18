#include "manual_control_command.h"

#include <cmath>
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace lingmu {

ManualControlCommand parse_control_command(const std::string& text,
                                           std::int64_t received_us) {
    if (received_us < 0)
        throw std::invalid_argument("control receive timestamp must be nonnegative");
    const auto message = nlohmann::json::parse(text);
    if (!message.is_object() || !message.contains("type") || !message.at("type").is_string())
        throw std::invalid_argument("control message requires a type string");

    const auto type = message.at("type").get<std::string>();
    ManualControlCommand command{};
    command.received_us = received_us;
    if (type == "mode") {
        command.type = ManualControlCommandType::Mode;
        if (!message.contains("mode") || !message.at("mode").is_string())
            throw std::invalid_argument("mode command requires a mode string");
        const auto mode = message.at("mode").get<std::string>();
        if (mode == "auto")
            command.mode = ControlMode::Auto;
        else if (mode == "manual")
            command.mode = ControlMode::Manual;
        else
            throw std::invalid_argument("mode must be auto or manual");
    } else if (type == "stop") {
        command.type = ManualControlCommandType::Stop;
    } else if (type == "manual") {
        command.type = ManualControlCommandType::Manual;
        if (!message.contains("pan_deg_s") || !message.at("pan_deg_s").is_number() ||
            !message.contains("tilt_deg_s") || !message.at("tilt_deg_s").is_number())
            throw std::invalid_argument("manual command requires numeric velocities");
        command.pan_deg_s = message.at("pan_deg_s").get<double>();
        command.tilt_deg_s = message.at("tilt_deg_s").get<double>();
        if (!std::isfinite(command.pan_deg_s) || !std::isfinite(command.tilt_deg_s))
            throw std::invalid_argument("manual velocities must be finite");
    } else if (type == "set_parameters") {
        command.type = ManualControlCommandType::SetParameters;
        command.parameters = parse_parameter_request(message)->parameters;
    } else {
        throw std::invalid_argument("unsupported control message type: " + type);
    }
    return command;
}

}  // namespace lingmu
