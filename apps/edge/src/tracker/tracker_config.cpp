#include "tracker_config.h"

#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <string>
#include <system_error>
#include <unistd.h>

namespace lingmu {
namespace {

using Json = nlohmann::json;

constexpr std::int64_t kMicrosecondsPerMillisecond = 1000;

std::int64_t read_milliseconds(const Json& document, const char* name) {
    const auto& value = document.at(name);
    constexpr auto kMaxMilliseconds =
        std::numeric_limits<std::int64_t>::max() / kMicrosecondsPerMillisecond;
    // 先检查范围，再转换和相乘，避免截断小数或整数溢出。
    if (!value.is_number_integer() || value <= 0 || value > kMaxMilliseconds)
        throw std::invalid_argument(std::string(name) +
            ": must be a positive integer in ms convertible to microseconds");
    return value.get<std::int64_t>() * kMicrosecondsPerMillisecond;
}

double read_axis_number(const Json& document, const char* axis,
                        const char* name) {
    try {
        const auto& value = document.at(axis).at(name);
        if (!value.is_number())
            throw std::invalid_argument("must be a number");
        return value.get<double>();
    } catch (const std::exception& error) {
        throw std::invalid_argument(std::string(axis) + "." + name +
                                     ": " + error.what());
    }
}

}  // namespace

TrackerConfig TrackerConfig::load(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input)
        throw std::runtime_error(path.string() +
            ": cannot open configuration file; "
            "run tracker from the project root");
    try {
        const auto document = Json::parse(input);
        if (input.bad())
            throw std::runtime_error("failed while reading configuration file");
        if (!document.is_object())
            throw std::invalid_argument("root: must be a JSON object");

        TrackerConfig config;
        config.control_period_us =
            read_milliseconds(document, "control_period_ms");
        config.parameters.detection_timeout_us =
            read_milliseconds(document, "detection_timeout_ms");
        config.parameters.manual_timeout_us =
            read_milliseconds(document, "manual_timeout_ms");
        config.parameters.pan_control = {
            read_axis_number(document, "pan", "kp"),
            read_axis_number(document, "pan", "deadzone_pixels"),
            read_axis_number(document, "pan", "max_speed_deg_s")};
        config.parameters.tilt_control = {
            read_axis_number(document, "tilt", "kp"),
            read_axis_number(document, "tilt", "deadzone_pixels"),
            read_axis_number(document, "tilt", "max_speed_deg_s")};
        const auto& gimbal = document.at("gimbal");
        config.gimbal.device = gimbal.at("device").get<std::string>();
        const auto& baud_rate = gimbal.at("baud_rate");
        if (!baud_rate.is_number_integer() || baud_rate <= 0 ||
            baud_rate > std::numeric_limits<std::uint32_t>::max())
            throw std::invalid_argument(
                "gimbal.baud_rate: must be a positive uint32 integer");
        config.gimbal.baud_rate = baud_rate.get<std::uint32_t>();
        config.gimbal.status_timeout_us =
            read_milliseconds(gimbal, "status_timeout_ms");
        config.gimbal.reconnect_interval_us =
            read_milliseconds(gimbal, "reconnect_interval_ms");
        config.validate();
        return config;
    } catch (const std::exception& error) {
        throw std::runtime_error(path.string() + ": " + error.what());
    }
}

void TrackerConfig::save(const std::filesystem::path& path) const {
    validate();
    // JSON 只接收整数毫秒；不能把内存中的微秒值截断后保存。
    for (const auto microseconds : {control_period_us,
             parameters.detection_timeout_us, parameters.manual_timeout_us,
             gimbal.status_timeout_us, gimbal.reconnect_interval_us}) {
        if (microseconds % kMicrosecondsPerMillisecond != 0)
            throw std::invalid_argument(
                "tracker times must be whole milliseconds to save");
    }

    const Json document = {
        {"control_period_ms", control_period_us / kMicrosecondsPerMillisecond},
        {"detection_timeout_ms",
         parameters.detection_timeout_us / kMicrosecondsPerMillisecond},
        {"manual_timeout_ms",
         parameters.manual_timeout_us / kMicrosecondsPerMillisecond},
        {"pan", {
            {"kp", parameters.pan_control.kp},
            {"deadzone_pixels", parameters.pan_control.deadzone_pixels},
            {"max_speed_deg_s", parameters.pan_control.max_speed_deg_s}}},
        {"tilt", {
            {"kp", parameters.tilt_control.kp},
            {"deadzone_pixels", parameters.tilt_control.deadzone_pixels},
            {"max_speed_deg_s", parameters.tilt_control.max_speed_deg_s}}},
        {"gimbal", {
            {"device", gimbal.device},
            {"baud_rate", gimbal.baud_rate},
            {"status_timeout_ms",
             gimbal.status_timeout_us / kMicrosecondsPerMillisecond},
            {"reconnect_interval_ms",
             gimbal.reconnect_interval_us / kMicrosecondsPerMillisecond}}}};
    const auto contents = document.dump(2) + '\n';
    // mkstemp 替换末尾六个 X，创建并打开本次保存独有的临时文件。
    auto temporary_path = path.string() + ".tmp.XXXXXX";
    int fd = ::mkstemp(temporary_path.data());
    if (fd < 0)
        throw std::system_error(errno, std::generic_category(),
                                path.string() + ": create temporary config");
    try {
        std::size_t written = 0;
        while (written < contents.size()) {
            const auto count = ::write(fd, contents.data() + written,
                                        contents.size() - written);
            if (count <= 0)
                throw std::system_error(count < 0 ? errno : EIO,
                    std::generic_category(), path.string() + ": write config");
            written += static_cast<std::size_t>(count);
        }
        const int result = ::close(fd);
        fd = -1;  // close 后不再持有描述符，异常清理时不重复关闭。
        if (result < 0)
            throw std::system_error(errno, std::generic_category(),
                                    path.string() + ": close config");
        std::filesystem::rename(temporary_path, path);
    } catch (...) {
        if (fd >= 0) ::close(fd);
        ::unlink(temporary_path.c_str());
        throw;
    }
}

void TrackerConfig::validate_axis(const char* name,
                                 const PControlParameters& control) {
    try {
        // 复用控制计算的规则，不在配置层另写一套数值校验。
        calculate_angular_velocity(0, control);
    } catch (const std::invalid_argument& error) {
        throw std::invalid_argument(std::string(name) + ": " + error.what());
    }
}

void TrackerConfig::validate() const {
    if (control_period_us <= 0 || parameters.detection_timeout_us <= 0 ||
        parameters.manual_timeout_us <= 0)
        throw std::invalid_argument(
            "tracker periods and timeouts must be positive");
    if (control_period_us >= parameters.detection_timeout_us ||
        control_period_us >= parameters.manual_timeout_us)
        throw std::invalid_argument(
            "control_period_ms: must be less than both input timeouts");
    validate_axis("pan", parameters.pan_control);
    validate_axis("tilt", parameters.tilt_control);
    gimbal.validate();
    if (control_period_us >= kGimbalCommandTimeoutUs ||
        control_period_us >= gimbal.status_timeout_us)
        throw std::invalid_argument(
            "control_period_ms: must be less than gimbal timeouts");
}

void TrackerConfig::log_info() const {
    spdlog::info("Tracker timing: control_period={} ms, "
                 "detection_timeout={} ms, manual_timeout={} ms",
                 control_period_us / double(kMicrosecondsPerMillisecond),
                 parameters.detection_timeout_us /
                     double(kMicrosecondsPerMillisecond),
                 parameters.manual_timeout_us /
                     double(kMicrosecondsPerMillisecond));
    spdlog::info("Tracker pan: Kp={} deg/(s*px), deadzone={} px, "
                 "max_speed={} deg/s",
                 parameters.pan_control.kp,
                 parameters.pan_control.deadzone_pixels,
                 parameters.pan_control.max_speed_deg_s);
    spdlog::info("Tracker tilt: Kp={} deg/(s*px), deadzone={} px, "
                 "max_speed={} deg/s",
                 parameters.tilt_control.kp,
                 parameters.tilt_control.deadzone_pixels,
                 parameters.tilt_control.max_speed_deg_s);
    spdlog::info("Gimbal serial: device={}, baud_rate={}, 8N1, "
                 "status_timeout={} ms, reconnect_interval={} ms",
                 gimbal.device, gimbal.baud_rate,
                 gimbal.status_timeout_us / kMicrosecondsPerMillisecond,
                 gimbal.reconnect_interval_us / kMicrosecondsPerMillisecond);
}

}  // namespace lingmu
