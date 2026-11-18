#pragma once
#include "control_math.h"
#include "gimbal.h"
#include "parameter_protocol.h"
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>

namespace lingmu {

struct VideoSettings {
    std::string device;
    std::uint32_t width = 0, height = 0, fps = 0, bitrate = 0, gop = 0;
    std::uint32_t buffers = 0, rotation = 0;
    std::uint32_t max_behind_frames = 5;
};
struct DetectorSettings {
    std::string model;
    std::string target;
    float confidence_threshold = 0;
    float nms_threshold = 0;
    std::uint32_t max_behind_frames = 5;
};
struct ServerSettings {
    std::string bind_address;
    std::uint16_t port = 0;
};

class Config final {
public:
    static Config& instance();
    Config(const Config&) = delete;
    Config& operator=(const Config&) = delete;
    Config(Config&&) = delete;
    Config& operator=(Config&&) = delete;
    const VideoSettings& video() const noexcept { return video_; }
    const DetectorSettings& detector() const noexcept { return detector_; }
    const ServerSettings& server() const noexcept { return server_; }
    const GimbalConfig& gimbal() const noexcept { return gimbal_; }
    std::int64_t control_period_us() const noexcept { return control_period_us_; }
    ControlParameters control_parameters() const;
    std::uint64_t parameter_version() const;
    // 整体校验、原子保存后更新同一个实例；失败抛异常，版本和运行值不变。
    void update_parameters(const TunableParameters& parameters);
    void log_info() const;
private:
    Config();
    VideoSettings video_;
    DetectorSettings detector_;
    ServerSettings server_;
    GimbalConfig gimbal_;
    std::int64_t control_period_us_ = 0;
    ControlParameters parameters_{};
    std::uint64_t parameter_version_ = 0;
    const std::filesystem::path path_{"config/edge.json"};
    mutable std::mutex mutex_;
};
}  // namespace lingmu
