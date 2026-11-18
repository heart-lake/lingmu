#include "manual_control_command.h"
#include "parameter_protocol.h"

#include <iostream>
#include <stdexcept>

namespace lingmu {

static void require_parameter(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}

static void parameter_protocol_test() {
    nlohmann::json message = {{"type", "set_parameters"}, {"protocol_version", 1},
        {"request_id", "test:1"}, {"parameters", {
            {"pan", {{"kp", 0.1}, {"deadzone_pixels", 10}, {"max_speed_deg_s", 20}}},
            {"tilt", {{"kp", -0.2}, {"deadzone_pixels", 5}, {"max_speed_deg_s", 15}}}}}};
    const auto command = parse_control_command(message.dump(), 123);
    require_parameter(command.type == ManualControlCommandType::SetParameters,
                      "set_parameters needs no client version");
    require_parameter(command.parameters.tilt.kp == -0.2, "complete axis values preserved");
    auto invalid = message;
    invalid["parameters"]["tilt"].erase("kp");
    bool rejected = false;
    try { parse_control_command(invalid.dump(), 123); }
    catch (const std::exception&) { rejected = true; }
    require_parameter(rejected, "incomplete parameter update rejected");
    for (const auto& text : {R"({"type":"get_parameters"})", R"({"type":"manual","pan_deg_s":1})",
                            R"({"type":"mode","mode":"other"})", "not json"}) {
        rejected = false;
        try { parse_control_command(text, 123); }
        catch (const std::exception&) { rejected = true; }
        require_parameter(rejected, "invalid control request must throw");
    }
    for (const auto& field : {"protocol_version", "request_id"}) {
        invalid = message;
        invalid.erase(field);
        rejected = false;
        try { parse_control_command(invalid.dump(), 123); }
        catch (const std::exception&) { rejected = true; }
        require_parameter(rejected, "protocol and request id remain required");
    }
    invalid = message;
    invalid["parameters"]["pan"]["max_speed_deg_s"] = 88;
    rejected = false;
    try { parse_control_command(invalid.dump(), 123); }
    catch (const std::exception&) { rejected = true; }
    require_parameter(rejected, "firmware speed limit enforced");
}

}  // namespace lingmu

int main() {
    try {
        lingmu::parameter_protocol_test();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
