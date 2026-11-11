#include "config.h"

#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>

namespace {

using Json = nlohmann::json;

void expect(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

class TemporaryDirectory {
public:
    TemporaryDirectory() {
        auto name = (std::filesystem::temp_directory_path() / "lingmu_tracker_config_XXXXXX").string();
        const auto directory = ::mkdtemp(name.data());
        if (!directory)
            throw std::runtime_error("cannot create temporary config directory");
        path = directory;
    }

    ~TemporaryDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }

    std::filesystem::path path;
};

void check_config(const std::filesystem::path& source) {
    const auto original = Json::parse(std::ifstream(source));
    auto config = lingmu::tracker::Config::load(source);
    expect(config.signaling_bind_address ==
               original.at("tracker").at("signaling_bind_address") &&
               config.signaling_port ==
                   original.at("tracker").at("signaling_port"),
           "tracker did not load its signaling listener");

    TemporaryDirectory temporary;
    const auto destination = temporary.path / "edge.json";
    {
        std::ofstream output(destination);
        output << original.dump(2);
    }
    config.signaling_bind_address = "127.0.0.1";
    config.signaling_port = 18082;
    config.save(destination);
    const auto saved = Json::parse(std::ifstream(destination));
    expect(saved.at("video") == original.at("video") &&
           saved.at("detector") == original.at("detector"),
           "saving tracker changed another configuration section");
    const auto reloaded = lingmu::tracker::Config::load(destination);
    expect(reloaded.signaling_bind_address == config.signaling_bind_address &&
               reloaded.signaling_port == config.signaling_port,
           "saving tracker lost its signaling listener");
    expect(reloaded.control_period_us == config.control_period_us &&
           reloaded.gimbal.device == config.gimbal.device,
           "saving tracker changed existing settings");

    for (const std::string address : {"", "0.0.0.0 ", "bad host"}) {
        config.signaling_bind_address = address;
        bool rejected = false;
        try {
            config.validate();
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        expect(rejected, "tracker accepted an invalid signaling bind address");
    }

    config.signaling_bind_address = "0.0.0.0";
    for (const std::uint32_t port : {0, 65536}) {
        config.signaling_port = port;
        bool rejected = false;
        try {
            config.validate();
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        expect(rejected, "tracker accepted an invalid signaling port");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        expect(argc == 2, "expected path to edge.json");
        check_config(argv[1]);
        std::cout << "Tracker configuration round trip passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
