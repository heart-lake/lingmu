#include "config.h"
#include "config_json.h"

#include <fstream>
#include <spdlog/spdlog.h>
#include <stdexcept>

namespace lingmu::video {
namespace {

using Json = common::Json;

constexpr char kConfigPath[] = "config/edge.json";

}  // namespace

Config Config::load(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input)
        throw std::runtime_error(path.string() + ": cannot open configuration file; run video from the project root");
    try {
        // parse 会检查整个文件，拒绝合法 JSON 后面的额外内容。
        const auto root = Json::parse(input);
        if (input.bad()) throw std::runtime_error("failed while reading configuration file");
        if (!root.is_object()) throw std::invalid_argument("root: must be a JSON object");
        const auto& document =
            common::required_object(root, "video");
        Config config;
        config.device = common::read_string(document, "device");
        config.output = common::read_string(document, "output");
        config.signaling_bind_address =
            common::read_string(document, "signaling_bind_address");
        config.signaling_port =
            common::read_u32(document, "signaling_port");
        config.width = common::read_u32(document, "width");
        config.height = common::read_u32(document, "height");
        config.fps = common::read_u32(document, "fps");
        config.bitrate = common::read_u32(document, "bitrate");
        config.gop = common::read_u32(document, "gop");
        config.buffers = common::read_u32(document, "buffers");
        config.frames = common::read_u64(document, "frames");
        config.rotation = common::read_u32(document, "rotation");
        config.shared_memory_name =
            common::read_string(document, "shared_memory_name");
        config.shared_memory_slots =
            common::read_u32(document, "shared_memory_slots");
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

void Config::validate_path(const std::string& value, const char* field) {
    if (value.empty() || value.find_first_not_of(" \t\r\n") == std::string::npos)
        throw std::invalid_argument(std::string(field) + ": must be a non-empty path");
    if (value.find('\0') != std::string::npos)
        throw std::invalid_argument(std::string(field) + ": must not contain a NUL byte");
}

void Config::validate_positive(std::uint32_t value, const char* field) {
    if (value == 0 || value > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()))
        throw std::invalid_argument(std::string(field) + ": must be between 1 and 2147483647");
}

void Config::validate_signaling() const {
    if (signaling_bind_address.empty() ||
        signaling_bind_address.find_first_of(" \t\r\n") !=
            std::string::npos)
        throw std::invalid_argument(
            "signaling_bind_address: must be a non-empty address without whitespace");
    if (signaling_bind_address.find('\0') != std::string::npos)
        throw std::invalid_argument(
            "signaling_bind_address: must not contain a NUL byte");
    if (signaling_port == 0 ||
        signaling_port > std::numeric_limits<std::uint16_t>::max())
        throw std::invalid_argument(
            "signaling_port: must be between 1 and 65535");
}

void Config::validate() const {
    validate_path(device, "device");
    validate_path(output, "output");
    validate_signaling();
    validate_positive(width, "width");
    validate_positive(height, "height");
    if (width % 2 != 0)
        throw std::invalid_argument("width: must be even for YUYV input");
    if (height % 2 != 0)
        throw std::invalid_argument("height: must be even for the H.264 output configuration");
    // YUYV 一行占 width * 2 字节；MPP 的 stride 使用有符号 32 位整数。
    if (width > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()) / 2)
        throw std::invalid_argument("width: YUYV row size exceeds the MPP stride range");
    const std::uint64_t frame_bytes = std::uint64_t(width) * height * 2;
    if (frame_bytes > std::numeric_limits<std::size_t>::max())
        throw std::invalid_argument("width/height: YUYV frame size exceeds the addressable range");
    validate_positive(fps, "fps");
    validate_positive(bitrate, "bitrate");
    validate_positive(gop, "gop");
    // 这是第一版的应用限制，用于避免配置意外申请大量摄像头缓冲。
    if (buffers < 2 || buffers > 32)
        throw std::invalid_argument("buffers: must be between 2 and 32");
    if (rotation != 0 && rotation != 180)
        throw std::invalid_argument("rotation: must be 0 or 180 degrees");
    validate_path(shared_memory_name, "shared_memory_name");
    if (shared_memory_name.size() < 2 || shared_memory_name[0] != '/' ||
        shared_memory_name.find('/', 1) != std::string::npos)
        throw std::invalid_argument("shared_memory_name: must have the form /name");
    validate_positive(shared_memory_slots, "shared_memory_slots");
}

void Config::log_info() const {
    spdlog::info("Video signaling: bind={}, port={}",
                 signaling_bind_address, signaling_port);
    spdlog::info("Video capture: device={}, image={}x{}, format=YUYV, fps={}, "
                 "rotation={} degrees, buffers={}",
                 device, width, height, fps, rotation, buffers);
    spdlog::info("Video encoder: H.264, CBR={} bit/s, GOP={}, no B frames, output={}",
                 bitrate, gop, output);
    spdlog::info("Shared memory: name={}, slots={}",
                 shared_memory_name, shared_memory_slots);
    if (frames == 0)
        spdlog::info("Encoded frame limit: unlimited");
    else
        spdlog::info("Encoded frame limit: {}", frames);
}

}  // namespace lingmu::video
