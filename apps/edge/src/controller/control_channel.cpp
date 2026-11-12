#include "control_channel.h"

#include "control_context.h"

#include <cmath>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

namespace lingmu::controller {

ControlChannelHandler::ControlChannelHandler(ControlContext& context)
    : context_(context) {}

void ControlChannelHandler::handle_message(const std::string& text,
                                           std::int64_t received_us) {
    try {
        const auto message = nlohmann::json::parse(text);
        if (!message.is_object() || !message.contains("type") ||
            !message["type"].is_string())
            throw std::invalid_argument("control message requires a type string");

        const auto& type = message["type"].get<std::string>();
        if (type == "get_parameters" || type == "set_parameters") {
            context_.handle_parameter_request(message);
        } else if (type == "mode") {
            if (!message.contains("mode") || !message["mode"].is_string())
                throw std::invalid_argument("mode command requires a mode string");
            const auto& mode = message["mode"].get<std::string>();
            if (mode == "auto")
                context_.commands.request_mode(ControlStrategy::Mode::Auto);
            else if (mode == "manual")
                context_.commands.request_mode(ControlStrategy::Mode::Manual);
            else
                throw std::invalid_argument("mode must be auto or manual");
            spdlog::info("Control channel requested mode: {}", mode);
        } else if (type == "stop") {
            context_.commands.request_stop();
            spdlog::info("Control channel requested stop");
        } else if (type == "manual") {
            if (!message.contains("pan_deg_s") || !message.contains("tilt_deg_s") ||
                !message["pan_deg_s"].is_number() ||
                !message["tilt_deg_s"].is_number())
                throw std::invalid_argument(
                    "manual command requires numeric pan_deg_s and tilt_deg_s");
            const auto pan = message["pan_deg_s"].get<double>();
            const auto tilt = message["tilt_deg_s"].get<double>();
            if (!std::isfinite(pan) || !std::isfinite(tilt))
                throw std::invalid_argument("manual velocity must be finite");
            // 新的手动输入是显式运动意图，解除停止；松杆或超时仍会回到零速度。
            context_.stop_active.store(false);
            context_.manual_inputs.submit(pan, tilt, received_us);
        } else {
            throw std::invalid_argument("unsupported control message type: " + type);
        }
    } catch (const std::exception& error) {
        spdlog::warn("Ignoring invalid control message: {}", error.what());
    }
}

}  // namespace lingmu::controller
