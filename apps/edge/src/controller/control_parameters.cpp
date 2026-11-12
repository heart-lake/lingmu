#include "control_context.h"

#include "parameter_protocol.h"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <utility>

namespace lingmu::controller {

void ControlContext::configure_parameters(const Config& config,
                                           std::filesystem::path path) {
    config.validate();
    if (path.empty())
        throw std::invalid_argument("parameter configuration path must not be empty");

    const std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
    const std::lock_guard<std::mutex> strategy_lock(strategy_mutex_);
    if (worker_.joinable() || pending_parameters_)
        throw std::logic_error("configure parameters before starting control");
    parameters_config_ = config;
    parameters_path_ = std::move(path);
    parameters = config.parameters;
    control_period_us = config.control_period_us;
    completed_parameter_request_.reset();
}

nlohmann::json ControlContext::parameter_snapshot(const std::string& request_id,
                                                  bool ok,
                                                  const std::string& error,
                                                  const std::string& message) {
    const std::lock_guard<std::mutex> lock(strategy_mutex_);
    const bool ready = parameters_config_.has_value();
    auto response = nlohmann::json{
        {"type", "parameters"},
        {"protocol_version", kParameterProtocolVersion},
        {"request_id", request_id.empty() ? nlohmann::json(nullptr)
                                          : nlohmann::json(request_id)},
        {"ok", ok && ready},
        {"version", ready ? parameters_config_->parameter_version : 1},
        {"parameters", parameters_json({parameters.pan_control, parameters.tilt_control})},
        {"limits", parameter_limits_json()},
    };
    if (!error.empty())
        response["error"] = error;
    else if (!ready)
        response["error"] = "not_ready";
    if (!message.empty())
        response["message"] = message;
    else if (!ready)
        response["message"] = "控制参数尚未初始化";
    return response;
}

void ControlContext::report_parameters(const std::string& request_id, bool ok,
                                      const std::string& error,
                                      const std::string& message) {
    peer_connection_.send_control_message(parameter_snapshot(request_id, ok, error, message).dump());
}

void ControlContext::handle_parameter_request(const nlohmann::json& message) {
    std::string request_id;
    const auto id = message.find("request_id");
    if (id != message.end() && id->is_string() && !id->get_ref<const std::string&>().empty() &&
        id->get_ref<const std::string&>().size() <= 64)
        request_id = id->get<std::string>();

    const auto protocol = message.find("protocol_version");
    if (protocol == message.end() || !protocol->is_number_integer() ||
        *protocol != kParameterProtocolVersion) {
        report_parameters(request_id, false, "unsupported_version", "不支持此调参协议版本");
        return;
    }

    std::optional<ParameterRequest> request;
    try {
        request = parse_parameter_request(message);
    } catch (const std::exception& error) {
        report_parameters(request_id, false, "invalid_parameters", error.what());
        return;
    }
    if (!request)
        return;
    if (request->type == ParameterRequest::Type::Get) {
        report_parameters(request_id);
        return;
    }

    std::optional<Config> next;
    std::filesystem::path path;
    std::string rejection;
    std::string reason;
    {
        const std::lock_guard<std::mutex> lock(strategy_mutex_);
        if (!parameters_config_ || !strategy_) {
            rejection = "not_ready";
            reason = "控制器尚未准备好接收参数";
        } else if (pending_parameters_ || completed_parameter_request_) {
            rejection = "busy";
            reason = "上一组参数正在生效，请等待确认后重试";
        } else if (request->version != parameters_config_->parameter_version) {
            rejection = "version_conflict";
            reason = "参数版本已更新，请读取最新参数后重新编辑";
        } else if (request->version >= kMaxParameterVersion) {
            rejection = "invalid_parameters";
            reason = "参数版本号已达到上限";
        } else {
            next = *parameters_config_;
            next->parameters.pan_control = request->parameters.pan;
            next->parameters.tilt_control = request->parameters.tilt;
            next->parameter_version = request->version + 1;
            path = parameters_path_;
        }
    }
    if (!rejection.empty()) {
        report_parameters(request_id, false, rejection, reason);
        return;
    }

    // 持久化在主线程完成，不占控制周期锁；保存失败时运行值与版本均不变化。
    ParameterUpdate prepared{request_id, std::move(*next)};
    try {
        prepared.config.save_parameters(path, request->version);
    } catch (const ParameterVersionConflict& error) {
        report_parameters(request_id, false, "version_conflict", error.what());
        return;
    } catch (const std::exception& error) {
        report_parameters(request_id, false, "save_failed", error.what());
        return;
    }

    const std::lock_guard<std::mutex> lock(strategy_mutex_);
    pending_parameters_.emplace(std::move(prepared));
}

void ControlContext::apply_pending_parameters() {
    // execute_strategy 已持有 strategy_mutex_；在计算任何一轴之前整体换入。
    if (!pending_parameters_)
        return;
    parameters = pending_parameters_->config.parameters;
    parameters_config_ = std::move(pending_parameters_->config);
    completed_parameter_request_.emplace(std::move(pending_parameters_->request_id));
    pending_parameters_.reset();
    spdlog::info("Control parameters applied: version={}, "
                 "pan(Kp={}, deadzone={}, max_speed={}), "
                 "tilt(Kp={}, deadzone={}, max_speed={})",
                 parameters_config_->parameter_version,
                 parameters.pan_control.kp, parameters.pan_control.deadzone_pixels,
                 parameters.pan_control.max_speed_deg_s,
                 parameters.tilt_control.kp, parameters.tilt_control.deadzone_pixels,
                 parameters.tilt_control.max_speed_deg_s);
}

void ControlContext::flush_parameter_completion() {
    std::optional<std::string> request_id;
    {
        const std::lock_guard<std::mutex> lock(strategy_mutex_);
        request_id = std::move(completed_parameter_request_);
        completed_parameter_request_.reset();
    }
    if (request_id)
        report_parameters(*request_id);
}

}  // namespace lingmu::controller
