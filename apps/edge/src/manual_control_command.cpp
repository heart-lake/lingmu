#include "manual_control_command.h"

#include <nlohmann/json.hpp>

namespace lingmu {

std::optional<ManualControlCommand> parse_control_command(const std::string& text,
                                                          std::int64_t received_us) {
    const auto message = nlohmann::json::parse(text, nullptr, false);
    const auto type = message.find("type");
    if (type == message.end())
        return std::nullopt;

    ManualControlCommand command{};
    command.received_us = received_us;
    if (*type == "mode") {
        command.type = ManualControlCommandType::Mode;
        const auto mode = message.find("mode");
        if (mode == message.end())
            return std::nullopt;
        if (*mode == "auto")
            command.mode = ControlMode::Auto;
        else if (*mode == "manual")
            command.mode = ControlMode::Manual;
        else
            return std::nullopt;
    } else if (*type == "stop") {
        command.type = ManualControlCommandType::Stop;
    } else if (*type == "manual") {
        command.type = ManualControlCommandType::Manual;
        const auto pan = message.find("pan_deg_s");
        const auto tilt = message.find("tilt_deg_s");
        if (pan == message.end() || tilt == message.end() || !pan->is_number() || !tilt->is_number())
            return std::nullopt;
        command.pan_deg_s = pan->get<double>();
        command.tilt_deg_s = tilt->get<double>();
    } else if (*type == "set_parameters") {
        const auto request = parse_parameter_request(message);
        if (!request)
            return std::nullopt;
        command.type = ManualControlCommandType::SetParameters;
        command.parameters = request->parameters;
    } else {
        return std::nullopt;
    }
    return command;
}

}  // namespace lingmu
