#include "config.h"
#include "config_json.h"

#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <system_error>
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>

namespace lingmu {

static Json read_root(const std::filesystem::path& path) {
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

static void write_root_atomic(const std::filesystem::path& path, const Json& root) {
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
        // 外部编辑者持锁时立即失败，控制线程不能卡住全局退出。
        while (::flock(fd_, LOCK_EX | LOCK_NB) < 0) {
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


static std::int64_t read_period(const Json& object, const char* name) {
    const auto ms = read_u64(object, name);
    if (ms == 0 || ms > std::uint64_t(std::numeric_limits<std::int64_t>::max() / 1000))
        throw std::invalid_argument(std::string(name) + ": invalid milliseconds");
    return static_cast<std::int64_t>(ms) * 1000;
}

static std::uint32_t read_max_behind_frames(const Json& object, const char* section,
                                            std::uint32_t default_value) {
    // 旧配置中的 step 表示固定跳帧间隔，迁移时使用积压阈值的默认值。
    if (!object.contains("max_behind_frames") && object.contains("step"))
        return default_value;

    try {
        return read_u32(object, "max_behind_frames");
    } catch (const std::invalid_argument& error) {
        throw std::invalid_argument(std::string(section) + "." + error.what());
    }
}

static void validate_config_path(const std::string& value, const char* name) {
    if (value.find_first_not_of(" \t\r\n") == std::string::npos ||
        value.find('\0') != std::string::npos)
        throw std::invalid_argument(std::string(name) + ": invalid path");
}

static PControlParameters read_config_axis(const Json& object, const char* name) {
    const auto& axis = required_object(object, name);
    return {read_number<double>(axis, "kp"), read_number<double>(axis, "deadzone_pixels"),
            read_number<double>(axis, "max_speed_deg_s")};
}

Config& Config::instance() {
    static Config config;
    return config;
}

Config::Config() {
    const auto root = read_root(path_);
    const auto& video = required_object(root, "video");
    video_.device = read_string(video, "device");
    video_.width = read_u32(video, "width");
    video_.height = read_u32(video, "height");
    video_.fps = read_u32(video, "fps");
    video_.bitrate = read_u32(video, "bitrate");
    video_.gop = read_u32(video, "gop");
    video_.buffers = read_u32(video, "buffers");
    video_.rotation = read_u32(video, "rotation");
    video_.max_behind_frames = read_max_behind_frames(video, "video", video_.max_behind_frames);
    validate_config_path(video_.device, "video.device");
    for (const auto value : {video_.width, video_.height, video_.fps, video_.bitrate, video_.gop}) {
        if (value == 0 || value > std::uint32_t(std::numeric_limits<std::int32_t>::max()))
            throw std::invalid_argument("video: sizes and rates must be positive int32 values");
    }
    if (video_.width % 2 != 0 || video_.height % 2 != 0 ||
        video_.width > std::uint32_t(std::numeric_limits<std::int32_t>::max() / 2) ||
        std::uint64_t(video_.width) * video_.height * 2 > std::numeric_limits<std::size_t>::max() ||
        std::uint64_t(video_.bitrate) * 17 / 16 > std::uint64_t(std::numeric_limits<std::int32_t>::max()))
        throw std::invalid_argument("video: dimensions or bitrate exceed encoder limits");
    if (video_.buffers < 2 || video_.buffers > 32 ||
        (video_.rotation != 0 && video_.rotation != 180))
        throw std::invalid_argument("video: invalid buffers or rotation");

    const auto& detector = required_object(root, "detector");
    detector_.model = read_string(detector, "model");
    detector_.target = read_string(detector, "target");
    detector_.confidence_threshold = read_number<float>(detector, "confidence_threshold");
    detector_.nms_threshold = read_number<float>(detector, "nms_threshold");
    detector_.max_behind_frames = read_max_behind_frames(detector, "detector",
                                                        detector_.max_behind_frames);
    validate_config_path(detector_.model, "detector.model");
    if (detector_.confidence_threshold < 0 || detector_.confidence_threshold > 1 ||
        detector_.nms_threshold < 0 || detector_.nms_threshold > 1)
        throw std::invalid_argument("detector: thresholds must be within [0, 1]");

    const auto& server = required_object(root, "server");
    server_.bind_address = read_string(server, "bind_address");
    const auto port = read_u32(server, "port");
    if (server_.bind_address.empty() || server_.bind_address.find_first_of(" \t\r\n") != std::string::npos ||
        server_.bind_address.find('\0') != std::string::npos || port == 0 || port > 65535)
        throw std::invalid_argument("server: invalid bind_address or port");
    server_.port = static_cast<std::uint16_t>(port);

    const auto& controller = required_object(root, "controller");
    control_period_us_ = read_period(controller, "control_period_ms");
    parameters_.detection_timeout_us = read_period(controller, "detection_timeout_ms");
    parameters_.manual_timeout_us = read_period(controller, "manual_timeout_ms");
    parameters_.pan_control = read_config_axis(controller, "pan");
    parameters_.tilt_control = read_config_axis(controller, "tilt");
    parameter_version_ = read_u64(controller, "parameter_version");
    if (parameter_version_ == 0 || parameter_version_ > kMaxParameterVersion)
        throw std::invalid_argument("controller: invalid parameter_version");
    validate_tunable_parameters({parameters_.pan_control, parameters_.tilt_control});
    const auto& gimbal = required_object(controller, "gimbal");
    gimbal_.device = read_string(gimbal, "device");
    gimbal_.baud_rate = read_u32(gimbal, "baud_rate");
    gimbal_.heart_timeout_us = read_period(gimbal, "heart_timeout_ms");
    gimbal_.validate();
    if (control_period_us_ >= parameters_.detection_timeout_us ||
        control_period_us_ >= parameters_.manual_timeout_us ||
        control_period_us_ >= kGimbalTargetTimeoutUs || control_period_us_ >= gimbal_.heart_timeout_us)
        throw std::invalid_argument("controller: control period must be shorter than input timeouts");
}

ControlParameters Config::control_parameters() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return parameters_;
}

std::uint64_t Config::parameter_version() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return parameter_version_;
}

void Config::update_parameters(const TunableParameters& parameters) {
    validate_tunable_parameters(parameters);
    const std::lock_guard<std::mutex> lock(mutex_);
    if (parameter_version_ >= kMaxParameterVersion)
        throw std::runtime_error("controller.parameter_version: exhausted");
    const ConfigLock file_lock(path_);
    auto root = read_root(path_);
    const auto& current = required_object(root, "controller");
    if (read_u64(current, "parameter_version") != parameter_version_)
        throw std::runtime_error("configuration changed on disk while edge was running");
    const auto values = parameters_json(parameters);
    for (const auto* axis : {"pan", "tilt"}) {
        required_object(current, axis);
        for (const auto& field : values.at(axis).items())
            root["controller"][axis][field.key()] = field.value();
    }
    root["controller"]["parameter_version"] = parameter_version_ + 1;
    write_root_atomic(path_, root);
    parameters_.pan_control = parameters.pan;
    parameters_.tilt_control = parameters.tilt;
    ++parameter_version_;
}

void Config::log_info() const {
    spdlog::info("Edge configuration: video={}x{}@{} YUYV, bitrate={}, GOP={}, rotation={}, "
                 "video.max_behind_frames={}; model={}, detector.max_behind_frames={}; "
                 "server={}:{}; control period={} us, parameter version={}",
                 video_.width, video_.height, video_.fps, video_.bitrate, video_.gop,
                 video_.rotation, video_.max_behind_frames, detector_.model, detector_.max_behind_frames,
                 server_.bind_address, server_.port,
                 control_period_us_, parameter_version());
}

}  // namespace lingmu
