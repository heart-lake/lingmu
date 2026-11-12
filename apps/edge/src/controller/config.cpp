#include "config.h"
#include "config_json.h"
#include "parameter_protocol.h"

#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <string>
#include <system_error>
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>

namespace lingmu::controller {
namespace {

using Json = common::Json;

constexpr std::int64_t kMicrosecondsPerMillisecond = 1000;

std::int64_t read_milliseconds(const Json& document, const char* name) {
    const auto milliseconds = common::read_u64(document, name);
    constexpr auto kMaxMilliseconds =
        std::numeric_limits<std::int64_t>::max() /
        kMicrosecondsPerMillisecond;
    if (milliseconds == 0 ||
        milliseconds > static_cast<std::uint64_t>(kMaxMilliseconds))
        throw std::invalid_argument(
            std::string(name) +
            ": must be a positive integer in ms convertible to microseconds");
    return static_cast<std::int64_t>(milliseconds) *
           kMicrosecondsPerMillisecond;
}

constexpr char kConfigPath[] = "config/edge.json";

double read_axis_number(const Json& document, const char* axis,
                        const char* name) {
    const auto& axis_object = common::required_object(document, axis);
    try {
        return common::read_number<double>(axis_object, name);
    } catch (const std::invalid_argument& error) {
        const std::string message = error.what();
        const auto separator = message.find(": ");
        const auto reason =
            separator == std::string::npos ? message : message.substr(separator + 2);
        throw std::invalid_argument(std::string(axis) + "." + name + ": " +
                                    reason);
    }
}

Json make_section(const Config& config) {
    return {
        {"parameter_version", config.parameter_version},
        {"signaling_bind_address", config.signaling_bind_address},
        {"signaling_port", config.signaling_port},
        {"control_period_ms",
         config.control_period_us / kMicrosecondsPerMillisecond},
        {"detection_timeout_ms",
         config.parameters.detection_timeout_us / kMicrosecondsPerMillisecond},
        {"manual_timeout_ms",
         config.parameters.manual_timeout_us / kMicrosecondsPerMillisecond},
        {"pan", {
            {"kp", config.parameters.pan_control.kp},
            {"deadzone_pixels", config.parameters.pan_control.deadzone_pixels},
            {"max_speed_deg_s", config.parameters.pan_control.max_speed_deg_s}}},
        {"tilt", {
            {"kp", config.parameters.tilt_control.kp},
            {"deadzone_pixels", config.parameters.tilt_control.deadzone_pixels},
            {"max_speed_deg_s", config.parameters.tilt_control.max_speed_deg_s}}},
        {"gimbal", {
            {"device", config.gimbal.device},
            {"baud_rate", config.gimbal.baud_rate},
            {"heart_timeout_ms",
             config.gimbal.heart_timeout_us / kMicrosecondsPerMillisecond},
            {"reconnect_interval_ms",
             config.gimbal.reconnect_interval_us / kMicrosecondsPerMillisecond}}}};
}

Json read_root(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input)
        throw std::runtime_error(path.string() + ": cannot open configuration file");
    const auto root = Json::parse(input);
    if (input.bad())
        throw std::runtime_error("failed while reading configuration file");
    if (!root.is_object())
        throw std::invalid_argument("root: must be a JSON object");
    return root;
}

void write_root_atomic(const std::filesystem::path& path, const Json& root) {
    const auto contents = root.dump(2) + '\n';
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
            if (count < 0 && errno == EINTR)
                continue;
            if (count <= 0)
                throw std::system_error(count < 0 ? errno : EIO,
                    std::generic_category(), path.string() + ": write config");
            written += static_cast<std::size_t>(count);
        }
        while (::fsync(fd) < 0) {
            if (errno == EINTR)
                continue;
            throw std::system_error(errno, std::generic_category(),
                                    path.string() + ": sync config");
        }
        const int result = ::close(fd);
        fd = -1;
        if (result < 0)
            throw std::system_error(errno, std::generic_category(),
                                    path.string() + ": close config");
        std::filesystem::rename(temporary_path, path);
    } catch (...) {
        if (fd >= 0)
            ::close(fd);
        ::unlink(temporary_path.c_str());
        throw;
    }
}

class ConfigLock {
public:
    explicit ConfigLock(const std::filesystem::path& config_path) {
        const auto lock_path = config_path.string() + ".lock";
        fd_ = ::open(lock_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd_ < 0)
            throw std::system_error(errno, std::generic_category(),
                                    lock_path + ": open configuration lock");
        while (::flock(fd_, LOCK_EX) < 0) {
            if (errno == EINTR)
                continue;
            const int error = errno;
            ::close(fd_);
            fd_ = -1;
            throw std::system_error(error, std::generic_category(),
                                    lock_path + ": lock configuration");
        }
    }

    ConfigLock(const ConfigLock&) = delete;
    ConfigLock& operator=(const ConfigLock&) = delete;

    ~ConfigLock() {
        if (fd_ >= 0) {
            ::flock(fd_, LOCK_UN);
            ::close(fd_);
        }
    }

private:
    int fd_ = -1;
};

}  // namespace

Config Config::load(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input)
        throw std::runtime_error(path.string() +
            ": cannot open configuration file; "
            "run controller from the project root");
    try {
        const auto root = Json::parse(input);
        if (input.bad())
            throw std::runtime_error("failed while reading configuration file");
        if (!root.is_object())
            throw std::invalid_argument("root: must be a JSON object");
        const auto& document =
            common::required_object(root, "controller");

        Config config;
        config.parameter_version =
            common::read_u64(document, "parameter_version");
        config.signaling_bind_address =
            common::read_string(document, "signaling_bind_address");
        config.signaling_port =
            common::read_u32(document, "signaling_port");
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
        const auto& gimbal =
            common::required_object(document, "gimbal");
        config.gimbal.device =
            common::read_string(gimbal, "device");
        config.gimbal.baud_rate =
            common::read_u32(gimbal, "baud_rate");
        if (config.gimbal.baud_rate == 0)
            throw std::invalid_argument(
                "gimbal.baud_rate: must be a positive uint32 integer");
        config.gimbal.heart_timeout_us =
            read_milliseconds(gimbal, "heart_timeout_ms");
        config.gimbal.reconnect_interval_us =
            read_milliseconds(gimbal, "reconnect_interval_ms");
        config.validate();
        return config;
    } catch (const std::exception& error) {
        throw std::runtime_error(path.string() + ": " + error.what());
    }
}

const Config& Config::instance() {
    static const Config config = Config::load(kConfigPath);
    return config;
}

void Config::save(const std::filesystem::path& path) const {
    validate();
    // JSON 只接收整数毫秒；不能把内存中的微秒值截断后保存。
    for (const auto microseconds : {control_period_us,
             parameters.detection_timeout_us, parameters.manual_timeout_us,
             gimbal.heart_timeout_us, gimbal.reconnect_interval_us}) {
        if (microseconds % kMicrosecondsPerMillisecond != 0)
            throw std::invalid_argument(
                "controller times must be whole milliseconds to save");
    }

    // 稳定锁文件避免多个保存者同时基于旧 root 做“读-改-写”而丢失其他分节。
    const ConfigLock lock(path);
    Json root = read_root(path);
    root["controller"] = make_section(*this);
    write_root_atomic(path, root);
}

void Config::save_parameters(const std::filesystem::path& path,
                             std::uint64_t expected_version) const {
    validate();

    const ConfigLock lock(path);
    Json root = read_root(path);
    const auto& current = common::required_object(root, "controller");
    const auto current_version = common::read_u64(current, "parameter_version");
    if (current_version != expected_version || expected_version == 0 ||
        expected_version >= kMaxParameterVersion ||
        parameter_version != expected_version + 1)
        throw ParameterVersionConflict(
            "controller.parameter_version: configuration version changed");

    common::required_object(current, "pan");
    common::required_object(current, "tilt");
    auto& controller = root["controller"];
    const auto values = parameters_json(
        {parameters.pan_control, parameters.tilt_control});
    for (const auto* axis : {"pan", "tilt"}) {
        for (const auto& field : values.at(axis).items())
            controller[axis][field.key()] = field.value();
    }
    controller["parameter_version"] = parameter_version;
    write_root_atomic(path, root);
}

void Config::validate_signaling(const std::string& bind_address,
                                std::uint32_t port) {
    if (bind_address.empty() ||
        bind_address.find_first_of(" \t\r\n") != std::string::npos)
        throw std::invalid_argument(
            "signaling_bind_address: must be a non-empty address without whitespace");
    if (bind_address.find('\0') != std::string::npos)
        throw std::invalid_argument(
            "signaling_bind_address: must not contain a NUL byte");
    if (port == 0 || port > std::numeric_limits<std::uint16_t>::max())
        throw std::invalid_argument(
            "signaling_port: must be between 1 and 65535");
}

void Config::validate() const {
    if (parameter_version == 0 || parameter_version > kMaxParameterVersion)
        throw std::invalid_argument(
            "parameter_version: must be between 1 and 9007199254740991");
    validate_signaling(signaling_bind_address, signaling_port);

    if (control_period_us <= 0 || parameters.detection_timeout_us <= 0 ||
        parameters.manual_timeout_us <= 0)
        throw std::invalid_argument(
            "controller periods and timeouts must be positive");
    if (control_period_us >= parameters.detection_timeout_us ||
        control_period_us >= parameters.manual_timeout_us)
        throw std::invalid_argument(
            "control_period_ms: must be less than both input timeouts");
    validate_tunable_parameters(
        {parameters.pan_control, parameters.tilt_control});
    gimbal.validate();
    if (control_period_us >= kGimbalTargetTimeoutUs ||
        control_period_us >= gimbal.heart_timeout_us)
        throw std::invalid_argument(
            "control_period_ms: must be less than gimbal timeouts");
}

void Config::log_info() const {
    spdlog::info("Controller parameter version: {}", parameter_version);
    spdlog::info("Controller signaling: bind={}, port={}",
                 signaling_bind_address, signaling_port);
    spdlog::info("Controller timing: control_period={} ms, "
                 "detection_timeout={} ms, manual_timeout={} ms",
                 control_period_us / double(kMicrosecondsPerMillisecond),
                 parameters.detection_timeout_us /
                     double(kMicrosecondsPerMillisecond),
                 parameters.manual_timeout_us /
                     double(kMicrosecondsPerMillisecond));
    spdlog::info("Controller pan: Kp={} deg/(s*px), deadzone={} px, "
                 "max_speed={} deg/s",
                 parameters.pan_control.kp,
                 parameters.pan_control.deadzone_pixels,
                 parameters.pan_control.max_speed_deg_s);
    spdlog::info("Controller tilt: Kp={} deg/(s*px), deadzone={} px, "
                 "max_speed={} deg/s",
                 parameters.tilt_control.kp,
                 parameters.tilt_control.deadzone_pixels,
                 parameters.tilt_control.max_speed_deg_s);
    spdlog::info("Gimbal serial: device={}, baud_rate={}, 8N1, "
                 "heart_timeout={} ms, reconnect_interval={} ms",
                 gimbal.device, gimbal.baud_rate,
                 gimbal.heart_timeout_us / kMicrosecondsPerMillisecond,
                 gimbal.reconnect_interval_us / kMicrosecondsPerMillisecond);
}

}  // namespace lingmu::controller
