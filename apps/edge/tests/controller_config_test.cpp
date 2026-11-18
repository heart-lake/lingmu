#include "config.h"

#include <array>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <fcntl.h>
#include <sys/file.h>
#include <chrono>
#include <future>
#include <iostream>
#include <limits>
#include <nlohmann/json.hpp>
#include <type_traits>
#include <system_error>
#include <unistd.h>

using namespace lingmu;
using nlohmann::json;

static_assert(!std::is_default_constructible_v<Config>);
static_assert(!std::is_copy_constructible_v<Config>);
static_assert(!std::is_move_constructible_v<Config>);
static_assert(std::is_same_v<decltype(VideoSettings::max_behind_frames), std::uint32_t>);
static_assert(std::is_same_v<decltype(DetectorSettings::max_behind_frames), std::uint32_t>);

int main(int argc, char** argv) {
    assert(argc == 2);
    const auto original = std::filesystem::current_path();
    const auto source = std::filesystem::absolute(argv[1]);
    char name[] = "/tmp/lingmu-config-test-XXXXXX";
    const char* directory = mkdtemp(name);
    assert(directory);
    const std::filesystem::path temporary(directory);
    try {
        std::filesystem::create_directories(temporary / "config");
        json document;
        std::ifstream(source) >> document;
        document["preserved"] = "unknown data";
        document["video"]["max_behind_frames"] = 12;
        std::filesystem::current_path(temporary);

        const auto check_invalid_lag = [](const json& invalid, const char* section) {
            std::ofstream("config/edge.json") << invalid.dump();
            bool rejected = false;
            try {
                (void)Config::instance();
            } catch (const std::invalid_argument& error) {
                rejected = true;
                assert(std::string(error.what()).find(std::string(section) + ".max_behind_frames") !=
                       std::string::npos);
            }
            assert(rejected);
        };
        const auto maximum_lag = std::numeric_limits<std::uint32_t>::max();
        const std::array<json, 3> invalid_lags{
            -1, 0.5, std::uint64_t(maximum_lag) + 1};
        for (const auto* section : {"video", "detector"}) {
            auto invalid = document;
            invalid[section].erase("max_behind_frames");
            check_invalid_lag(invalid, section);
            for (const auto& value : invalid_lags) {
                invalid[section]["max_behind_frames"] = value;
                check_invalid_lag(invalid, section);
            }
        }

        document["detector"].erase("max_behind_frames");
        document["detector"]["step"] = 7;
        std::ofstream("config/edge.json") << document.dump(2);
        auto& config = Config::instance();
        assert(config.video().max_behind_frames == 12);
        assert(config.detector().max_behind_frames == 5);
        std::array<std::future<Config*>, 8> readers;
        for (auto& reader : readers)
            reader = std::async(std::launch::async, [] { return &Config::instance(); });
        for (auto& reader : readers)
            assert(reader.get() == &config);
        assert(config.server().port == 8081);
        const auto version = config.parameter_version();
        auto before = config.control_parameters();
        TunableParameters next{before.pan_control, before.tilt_control};
        next.pan.kp = 1.25;
        next.tilt.kp = -1.5;
        config.update_parameters(next);
        assert(config.parameter_version() == version + 1);
        assert(config.control_parameters().pan_control.kp == 1.25);
        assert(config.video().max_behind_frames == 12);
        assert(config.detector().max_behind_frames == 5);
        json saved;
        std::ifstream("config/edge.json") >> saved;
        assert(saved["controller"]["parameter_version"] == version + 1);
        assert(saved["controller"]["tilt"]["kp"] == -1.5);
        assert(saved["preserved"] == "unknown data");
        assert(saved["video"] == document["video"]);
        assert(saved["detector"] == document["detector"]);
        assert(saved["server"] == document["server"]);
        const int held_lock = ::open("config/edge.json.lock", O_RDWR | O_CLOEXEC);
        assert(held_lock >= 0 && ::flock(held_lock, LOCK_EX | LOCK_NB) == 0);
        const auto before_lock = std::chrono::steady_clock::now();
        bool lock_rejected = false;
        try { config.update_parameters(next); } catch (const std::system_error&) { lock_rejected = true; }
        ::flock(held_lock, LOCK_UN);
        ::close(held_lock);
        assert(lock_rejected && std::chrono::steady_clock::now() - before_lock < std::chrono::seconds(1));
        assert(config.parameter_version() == version + 1);
        next.pan.kp = 101;
        bool rejected = false;
        try { config.update_parameters(next); } catch (const std::invalid_argument&) { rejected = true; }
        assert(rejected && config.parameter_version() == version + 1);
        next.pan.kp = 2;
        saved["controller"]["parameter_version"] = version + 10;
        std::ofstream("config/edge.json") << saved.dump();
        rejected = false;
        try { config.update_parameters(next); } catch (const std::runtime_error&) { rejected = true; }
        assert(rejected && config.parameter_version() == version + 1);
        assert(config.control_parameters().pan_control.kp == 1.25);
        std::filesystem::current_path(original);
        std::filesystem::remove_all(temporary);
        std::cout << "Unique config, lag thresholds and legacy fallback, parameter persistence "
                     "and failure rollback verified\n";
    } catch (...) {
        std::filesystem::current_path(original);
        std::filesystem::remove_all(temporary);
        throw;
    }
}
