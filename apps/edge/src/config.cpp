#include "config.h"

#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <spdlog/spdlog.h>
#include <sys/file.h>
#include <unistd.h>

namespace lingmu {

using Json = nlohmann::json;

static Json read_root(const std::filesystem::path& path) {
    std::ifstream input(path);
    return Json::parse(input);
}

static bool write_root_atomic(const std::filesystem::path& path, const Json& root) {
    const auto contents = root.dump(2) + '\n';
    auto temporary_path = path.string() + ".tmp.XXXXXX";
    const int fd = ::mkstemp(temporary_path.data());
    if (fd < 0)
        return false;

    std::size_t written = 0;
    while (written < contents.size()) {
        const auto count = ::write(fd, contents.data() + written, contents.size() - written);
        if (count <= 0)
            break;
        written += static_cast<std::size_t>(count);
    }
    const bool synced = written == contents.size() && ::fsync(fd) == 0;
    const bool closed = ::close(fd) == 0;
    if (synced && closed && ::rename(temporary_path.c_str(), path.c_str()) == 0)
        return true;

    ::unlink(temporary_path.c_str());
    return false;
}

class ConfigLock {
public:
    explicit ConfigLock(const std::filesystem::path& config_path)
        : fd_(::open((config_path.string() + ".lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644)) {}
    ConfigLock(const ConfigLock&) = delete;
    ConfigLock& operator=(const ConfigLock&) = delete;
    ~ConfigLock() { ::close(fd_); }
    bool acquire() const { return ::flock(fd_, LOCK_EX | LOCK_NB) == 0; }

private:
    int fd_;
};

static std::int64_t read_period(const Json& object, const char* name) {
    return object.at(name).get<std::int64_t>() * 1000;
}

static std::uint32_t read_max_behind_frames(const Json& object, std::uint32_t default_value) {
    // 旧配置中的 step 表示固定跳帧间隔，迁移时使用积压阈值的默认值。
    if (!object.contains("max_behind_frames") && object.contains("step"))
        return default_value;

    return object.at("max_behind_frames").get<std::uint32_t>();
}

static PControlParameters read_config_axis(const Json& object, const char* name) {
    const auto& axis = object.at(name);
    return {axis.at("kp").get<double>(), axis.at("deadzone_pixels").get<double>(),
            axis.at("max_speed_deg_s").get<double>()};
}

Config& Config::instance() {
    static Config config;
    return config;
}

Config::Config() {
    const auto root = read_root(path_);
    const auto& video = root.at("video");
    video_.device = video.at("device").get<std::string>();
    video_.width = video.at("width").get<std::uint32_t>();
    video_.height = video.at("height").get<std::uint32_t>();
    video_.fps = video.at("fps").get<std::uint32_t>();
    video_.bitrate = video.at("bitrate").get<std::uint32_t>();
    video_.gop = video.at("gop").get<std::uint32_t>();
    video_.buffers = video.at("buffers").get<std::uint32_t>();
    video_.rotation = video.at("rotation").get<std::uint32_t>();
    video_.max_behind_frames = read_max_behind_frames(video, video_.max_behind_frames);

    const auto& detector = root.at("detector");
    detector_.model = detector.at("model").get<std::string>();
    detector_.target = detector.at("target").get<std::string>();
    detector_.confidence_threshold = detector.at("confidence_threshold").get<float>();
    detector_.nms_threshold = detector.at("nms_threshold").get<float>();
    detector_.max_behind_frames = read_max_behind_frames(detector, detector_.max_behind_frames);

    const auto& server = root.at("server");
    server_.bind_address = server.at("bind_address").get<std::string>();
    server_.port = server.at("port").get<std::uint16_t>();

    const auto& controller = root.at("controller");
    control_period_us_ = read_period(controller, "control_period_ms");
    parameters_.detection_timeout_us = read_period(controller, "detection_timeout_ms");
    parameters_.manual_timeout_us = read_period(controller, "manual_timeout_ms");
    parameters_.pan_control = read_config_axis(controller, "pan");
    parameters_.tilt_control = read_config_axis(controller, "tilt");
    parameter_version_ = controller.at("parameter_version").get<std::uint64_t>();
    const auto& gimbal = controller.at("gimbal");
    gimbal_.device = gimbal.at("device").get<std::string>();
    gimbal_.baud_rate = gimbal.at("baud_rate").get<std::uint32_t>();
    gimbal_.heart_timeout_us = read_period(gimbal, "heart_timeout_ms");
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
    const std::lock_guard<std::mutex> lock(mutex_);
    const ConfigLock file_lock(path_);
    if (!file_lock.acquire())
        return;

    auto root = read_root(path_);
    auto& controller = root.at("controller");
    const auto next_version = controller.at("parameter_version").get<std::uint64_t>() + 1;
    const auto values = parameters_json(parameters);
    for (const auto* axis : {"pan", "tilt"}) {
        for (const auto& field : values.at(axis).items())
            controller.at(axis)[field.key()] = field.value();
    }
    controller["parameter_version"] = next_version;
    if (write_root_atomic(path_, root)) {
        parameters_.pan_control = parameters.pan;
        parameters_.tilt_control = parameters.tilt;
        parameter_version_ = next_version;
    }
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
