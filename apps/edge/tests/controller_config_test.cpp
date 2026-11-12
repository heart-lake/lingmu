#include "config.h"
#include "parameter_protocol.h"

#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <system_error>

namespace {

using Json = nlohmann::json;
using lingmu::controller::Config;
using lingmu::controller::kMaxParameterVersion;
using lingmu::controller::ParameterVersionConflict;

void expect(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

template<typename Exception = std::invalid_argument, typename Function>
void expect_rejected(Function function, const char* message) {
    try {
        function();
    } catch (const Exception&) {
        return;
    }
    throw std::runtime_error(message);
}

void write_json(const std::filesystem::path& path, const Json& document) {
    std::ofstream output(path);
    output << document.dump(2) << '\n';
    if (!output)
        throw std::runtime_error("cannot write test configuration");
}

std::string read_contents(const std::filesystem::path& path) {
    std::ifstream input(path);
    return {std::istreambuf_iterator<char>(input),
            std::istreambuf_iterator<char>()};
}

class TemporaryDirectory {
public:
    TemporaryDirectory() {
        auto name = (std::filesystem::temp_directory_path() / "lingmu_controller_config_XXXXXX").string();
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
    auto config = lingmu::controller::Config::load(source);
    expect(config.parameter_version ==
               original.at("controller").at("parameter_version"),
           "controller did not load its parameter version");
    expect(config.signaling_bind_address ==
               original.at("controller").at("signaling_bind_address") &&
               config.signaling_port ==
                   original.at("controller").at("signaling_port"),
           "controller did not load its signaling listener");

    TemporaryDirectory temporary;
    const auto destination = temporary.path / "edge.json";
    {
        std::ofstream output(destination);
        output << original.dump(2);
    }
    config.signaling_bind_address = "127.0.0.1";
    config.signaling_port = 18082;
    ++config.parameter_version;
    config.save(destination);
    const auto saved = Json::parse(std::ifstream(destination));
    expect(saved.at("video") == original.at("video") &&
           saved.at("detector") == original.at("detector"),
           "saving controller changed another configuration section");
    const auto reloaded = lingmu::controller::Config::load(destination);
    expect(reloaded.signaling_bind_address == config.signaling_bind_address &&
               reloaded.signaling_port == config.signaling_port,
           "saving controller lost its signaling listener");
    expect(reloaded.control_period_us == config.control_period_us &&
           reloaded.gimbal.device == config.gimbal.device &&
           reloaded.parameter_version == config.parameter_version,
           "saving controller changed existing settings");

    for (const std::string address : {"", "0.0.0.0 ", "bad host"}) {
        config.signaling_bind_address = address;
        bool rejected = false;
        try {
            config.validate();
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        expect(rejected, "controller accepted an invalid signaling bind address");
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
        expect(rejected, "controller accepted an invalid signaling port");
    }
}

void check_parameter_save(const std::filesystem::path& source) {
    auto original = Json::parse(std::ifstream(source));
    original["controller"]["future_setting"] = {{"enabled", true}};
    original["controller"]["pan"]["calibration"] = 17;
    original["future_section"] = {"retain", "all", "values"};

    TemporaryDirectory temporary;
    const auto destination = temporary.path / "edge.json";
    write_json(destination, original);
    auto candidate = Config::load(destination);
    const auto previous_version = candidate.parameter_version;
    ++candidate.parameter_version;
    candidate.parameters.pan_control = {-0.75, 7.5, 50};
    candidate.parameters.tilt_control = {0.5, 2, 12};
    candidate.signaling_port = 18082;
    candidate.gimbal.device = "/dev/test-only";
    candidate.parameters.manual_timeout_us += 1000;
    candidate.save_parameters(destination, previous_version);

    const auto saved = Json::parse(std::ifstream(destination));
    auto expected = original;
    expected["controller"]["parameter_version"] = candidate.parameter_version;
    const auto parameters = lingmu::controller::parameters_json(
        {candidate.parameters.pan_control, candidate.parameters.tilt_control});
    for (const auto* axis : {"pan", "tilt"}) {
        for (const auto& field : parameters.at(axis).items())
            expected["controller"][axis][field.key()] = field.value();
    }
    expect(saved == expected,
           "parameter save changed an unrelated or unknown configuration field");
    const auto reloaded = Config::load(destination);
    expect(reloaded.parameter_version == candidate.parameter_version &&
           reloaded.parameters.pan_control.kp == -0.75 &&
           reloaded.parameters.pan_control.deadzone_pixels == 7.5 &&
           reloaded.parameters.pan_control.max_speed_deg_s == 50 &&
           reloaded.parameters.tilt_control.kp == 0.5 &&
           reloaded.parameters.tilt_control.deadzone_pixels == 2 &&
           reloaded.parameters.tilt_control.max_speed_deg_s == 12,
           "parameter save did not survive reload");

    const auto contents = read_contents(destination);
    expect_rejected<ParameterVersionConflict>(
        [&] { candidate.save_parameters(destination, previous_version); },
        "stale parameter save did not report a version conflict");
    expect(read_contents(destination) == contents,
           "version conflict changed the configuration file");
    expect_rejected<ParameterVersionConflict>(
        [&] { candidate.save_parameters(destination, candidate.parameter_version); },
        "parameter save accepted a non-incrementing candidate version");
    expect(read_contents(destination) == contents,
           "candidate version conflict changed the configuration file");

    auto invalid = reloaded;
    ++invalid.parameter_version;
    invalid.parameters.tilt_control.max_speed_deg_s = 88;
    expect_rejected(
        [&] { invalid.save_parameters(destination, reloaded.parameter_version); },
        "parameter save accepted an invalid axis");
    expect(read_contents(destination) == contents,
           "invalid parameter save changed the configuration file");

    const auto long_name = temporary.path / (std::string(243, 'x') + ".json");
    write_json(long_name, saved);
    auto unsavable = reloaded;
    ++unsavable.parameter_version;
    expect_rejected<std::system_error>(
        [&] { unsavable.save_parameters(long_name, reloaded.parameter_version); },
        "parameter save did not report temporary-file creation failure");
    expect(read_contents(long_name) == read_contents(destination),
           "failed atomic parameter save changed the original file");
}

void check_parameter_validation(const std::filesystem::path& source) {
    auto config = Config::load(source);
    for (const auto version : {std::uint64_t{0}, kMaxParameterVersion + 1}) {
        config.parameter_version = version;
        expect_rejected([&] { config.validate(); },
                        "configuration accepted an invalid parameter version");
    }
    config.parameter_version = kMaxParameterVersion;
    config.validate();

    const auto valid = config.parameters.pan_control;
    for (const auto value : {-100.01, 100.01,
                            std::numeric_limits<double>::quiet_NaN(),
                            std::numeric_limits<double>::infinity()}) {
        config.parameters.pan_control = valid;
        config.parameters.pan_control.kp = value;
        expect_rejected([&] { config.validate(); },
                        "configuration accepted invalid Kp");
    }
    for (const auto value : {-0.01, 4096.01,
                            std::numeric_limits<double>::quiet_NaN()}) {
        config.parameters.pan_control = valid;
        config.parameters.pan_control.deadzone_pixels = value;
        expect_rejected([&] { config.validate(); },
                        "configuration accepted invalid deadzone");
    }
    for (const auto value : {-0.01, 87.89001,
                            std::numeric_limits<double>::infinity()}) {
        config.parameters.pan_control = valid;
        config.parameters.pan_control.max_speed_deg_s = value;
        expect_rejected([&] { config.validate(); },
                        "configuration accepted invalid speed limit");
    }

    TemporaryDirectory temporary;
    const auto destination = temporary.path / "edge.json";
    const auto original = Json::parse(std::ifstream(source));
    auto missing = original;
    missing["controller"].erase("parameter_version");
    write_json(destination, missing);
    expect_rejected<std::runtime_error>([&] { Config::load(destination); },
                                       "configuration accepted a missing version");
    for (const Json version : {Json(0), Json(-1), Json(1.0), Json(true),
                              Json("1"), Json(nullptr),
                              Json(kMaxParameterVersion + 1)}) {
        auto document = original;
        document["controller"]["parameter_version"] = version;
        write_json(destination, document);
        expect_rejected<std::runtime_error>([&] { Config::load(destination); },
                                           "configuration accepted an invalid JSON version");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        expect(argc == 2, "expected path to edge.json");
        check_config(argv[1]);
        check_parameter_save(argv[1]);
        check_parameter_validation(argv[1]);
        std::cout << "Controller configuration round trip passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
