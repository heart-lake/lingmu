#include "control_channel.h"

#include <cmath>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

namespace lingmu::tracker {

ControlChannelHandler::ControlChannelHandler(CommandBuffer& commands,
                                             ManualInputBuffer& manual_inputs,
                                             std::atomic_bool& stop_active)
    : commands_(commands), manual_inputs_(manual_inputs),
      stop_active_(stop_active) {}

void ControlChannelHandler::handle_message(const std::string& text) {
    try {
        const auto message = nlohmann::json::parse(text);
        if (!message.is_object() || !message.contains("type") ||
            !message["type"].is_string())
            throw std::invalid_argument("control message requires a type string");

        const auto& type = message["type"].get<std::string>();
        if (type == "mode") {
            if (!message.contains("mode") || !message["mode"].is_string())
                throw std::invalid_argument("mode command requires a mode string");
            const auto& mode = message["mode"].get<std::string>();
            if (mode == "auto")
                commands_.request_mode(Mode::Auto);
            else if (mode == "manual")
                commands_.request_mode(Mode::Manual);
            else
                throw std::invalid_argument("mode must be auto or manual");
            spdlog::info("Control channel requested mode: {}", mode);
        } else if (type == "stop") {
            commands_.request_stop();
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
            stop_active_.store(false);
            manual_inputs_.submit(pan, tilt, to_microseconds(monotonic_time()));
        } else {
            throw std::invalid_argument("unsupported control message type: " + type);
        }
    } catch (const std::exception& error) {
        spdlog::warn("Ignoring invalid control message: {}", error.what());
    }
}

}  // namespace lingmu::tracker
