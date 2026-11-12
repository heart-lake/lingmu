#include "auto_control_strategy.h"
#include "config.h"
#include "control_context.h"
#include "control_strategy.h"
#include "dds_detection_subscriber.h"
#include "gimbal.h"
#include "manual_control_strategy.h"
#include "peer_connection.h"
#include "signaling_server.h"

#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

using Json = nlohmann::json;
using lingmu::controller::Config;
using lingmu::controller::ControlContext;
using lingmu::controller::ControlParameters;

void expect(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

class TemporaryConfiguration {
public:
    TemporaryConfiguration() {
        auto name = (std::filesystem::temp_directory_path() /
                     "lingmu_controller_parameters_XXXXXX").string();
        const auto directory = ::mkdtemp(name.data());
        if (!directory)
            throw std::runtime_error("cannot create temporary parameter directory");
        directory_ = directory;
        path = directory_ / "edge.json";
        write({
            {"video", {{"preserved", 42}}},
            {"detector", {{"preserved", "detector settings"}}},
            {"controller", {
                {"parameter_version", 1},
                {"signaling_bind_address", "127.0.0.1"},
                {"signaling_port", 18082},
                {"control_period_ms", 20},
                {"detection_timeout_ms", 200},
                {"manual_timeout_ms", 100},
                {"pan", {{"kp", 0.4}, {"deadzone_pixels", 5.0},
                         {"max_speed_deg_s", 60.0}}},
                {"tilt", {{"kp", -0.2}, {"deadzone_pixels", 5.0},
                          {"max_speed_deg_s", 20.0}}},
                {"gimbal", {
                    {"device", "/tmp/lingmu-controller-parameters-no-device-" +
                                   std::to_string(::getpid())},
                    {"baud_rate", 115200},
                    {"heart_timeout_ms", 300},
                    {"reconnect_interval_ms", 1000}}}}}});
    }

    ~TemporaryConfiguration() {
        std::error_code error;
        std::filesystem::remove_all(directory_, error);
    }

    Json read() const {
        return Json::parse(std::ifstream(path));
    }

    void write(const Json& document) const {
        std::ofstream output(path);
        output << document.dump(2) << '\n';
        expect(bool(output), "cannot write temporary parameter configuration");
    }

    std::filesystem::path path;

private:
    std::filesystem::path directory_;
};

Json parameter_group(const ControlParameters& parameters) {
    return {
        {"pan", {{"kp", parameters.pan_control.kp},
                 {"deadzone_pixels", parameters.pan_control.deadzone_pixels},
                 {"max_speed_deg_s", parameters.pan_control.max_speed_deg_s}}},
        {"tilt", {{"kp", parameters.tilt_control.kp},
                  {"deadzone_pixels", parameters.tilt_control.deadzone_pixels},
                  {"max_speed_deg_s", parameters.tilt_control.max_speed_deg_s}}}};
}

Json changed_parameters(double pan_kp, double tilt_kp) {
    return {
        {"pan", {{"kp", pan_kp}, {"deadzone_pixels", 7.0},
                 {"max_speed_deg_s", 45.0}}},
        {"tilt", {{"kp", tilt_kp}, {"deadzone_pixels", 9.0},
                  {"max_speed_deg_s", 19.0}}}};
}

Json write_request(const char* request_id, std::uint64_t version,
                   const Json& parameters) {
    return {{"type", "set_parameters"}, {"protocol_version", 1},
            {"request_id", request_id}, {"version", version},
            {"parameters", parameters}};
}

void receive(ControlContext& context, const Json& request) {
    context.on_control_message(request.dump());
    context.consume_message();
}

class RecordingStrategy final : public lingmu::controller::ControlStrategy {
public:
    RecordingStrategy() : ControlStrategy(Mode::Auto) {}

    lingmu::controller::Velocity execute(ControlContext& context,
                                         std::int64_t) override {
        observed.push_back(context.parameters);
        return {};
    }

    std::vector<ControlParameters> observed;
};

lingmu::controller::Gimbal& test_gimbal() {
    return lingmu::controller::Gimbal::instance({
        "/tmp/lingmu-controller-parameters-no-device-" + std::to_string(::getpid()),
        115200, 300000, 1000000});
}

struct ContextFixture {
    lingmu::common::SignalingServer server;
    lingmu::controller::PeerConnection peer;
    lingmu::controller::DDSDetectionSubscriber subscriber;
    ControlContext context{test_gimbal(), server, peer, subscriber};
};

void check_cycle_boundary() {
    TemporaryConfiguration temporary;
    const auto initial_document = temporary.read();
    const auto initial = Config::load(temporary.path);
    const auto original_group = parameter_group(initial.parameters);
    ContextFixture fixture;
    auto& context = fixture.context;
    context.configure_parameters(initial, temporary.path);
    expect(context.control_period_us == initial.control_period_us &&
               parameter_group(context.parameters) == original_group,
           "configuration did not initialize control timing and both axes");

    const auto first = changed_parameters(0.8, -0.3);
    receive(context, write_request("not-ready", 1, first));
    expect(temporary.read() == initial_document &&
               context.parameter_snapshot().at("version") == 1,
           "a Context without an executable strategy saved a parameter request");

    auto strategy = std::make_unique<RecordingStrategy>();
    auto* observations = strategy.get();
    context.set_strategy(std::move(strategy));
    receive(context, write_request("boundary-first", 1, first));
    const auto saved = Config::load(temporary.path);
    expect(saved.parameter_version == 2 && parameter_group(saved.parameters) == first,
           "validated request was not saved as a complete parameter group");
    expect(context.parameter_snapshot().at("version") == 1 &&
               context.parameter_snapshot().at("parameters") == original_group &&
               parameter_group(context.parameters) == original_group,
           "parameters became visible before the next control-cycle boundary");
    expect(observations->observed.empty(),
           "processing a parameter message unexpectedly executed the strategy");

    const auto second = changed_parameters(-0.7, 0.6);
    receive(context, write_request("pending-write", 1, second));
    expect(Config::load(temporary.path).parameter_version == 2 &&
               parameter_group(Config::load(temporary.path).parameters) == first,
           "a second request overwrote a parameter transaction awaiting application");

    context.execute_strategy(
        lingmu::controller::to_microseconds(lingmu::controller::monotonic_time()));
    expect(observations->observed.size() == 1 &&
               parameter_group(observations->observed.back()) == first &&
               context.parameter_snapshot().at("version") == 2 &&
               context.parameter_snapshot().at("parameters") == first,
           "the control cycle did not see all six saved parameters together");
    expect(observations->observed.back().detection_timeout_us ==
               initial.parameters.detection_timeout_us &&
               observations->observed.back().manual_timeout_us ==
                   initial.parameters.manual_timeout_us,
           "online parameter application changed an input timeout");
    context.consume_message();

    receive(context, write_request("boundary-second", 2, second));
    expect(context.parameter_snapshot().at("version") == 2 &&
               context.parameter_snapshot().at("parameters") == first &&
               Config::load(temporary.path).parameter_version == 3,
           "a later transaction bypassed the control-cycle boundary");
    context.execute_strategy(
        lingmu::controller::to_microseconds(lingmu::controller::monotonic_time()));
    expect(observations->observed.size() == 2 &&
               parameter_group(observations->observed.back()) == second &&
               context.parameter_snapshot().at("version") == 3 &&
               context.parameter_snapshot().at("parameters") == second,
           "the second control cycle saw a partial or stale parameter group");
    context.consume_message();

    const auto final_document = temporary.read();
    expect(final_document.at("video") == initial_document.at("video") &&
               final_document.at("detector") == initial_document.at("detector") &&
               final_document.at("controller").at("gimbal") ==
                   initial_document.at("controller").at("gimbal"),
           "online parameter persistence changed another component's settings");
}

void check_rejected_writes() {
    TemporaryConfiguration temporary;
    const auto initial = Config::load(temporary.path);
    const auto original = temporary.read();
    ContextFixture fixture;
    auto& context = fixture.context;
    context.configure_parameters(initial, temporary.path);
    context.set_strategy(std::make_unique<RecordingStrategy>());
    const auto changed = changed_parameters(0.8, -0.3);
    const auto assert_unchanged = [&] {
        context.execute_strategy(
            lingmu::controller::to_microseconds(lingmu::controller::monotonic_time()));
        context.consume_message();
        expect(context.parameter_snapshot().at("version") == 1 &&
                   context.parameter_snapshot().at("parameters") ==
                       parameter_group(initial.parameters) &&
                   temporary.read() == original,
               "a rejected request changed active or persisted parameters");
    };

    auto request = write_request("bad-range", 1, changed);
    request["parameters"]["pan"]["deadzone_pixels"] = -1;
    receive(context, request);
    assert_unchanged();
    request = write_request("bad-type", 1, changed);
    request["parameters"]["tilt"]["kp"] = true;
    receive(context, request);
    assert_unchanged();
    request = write_request("bad-version", 2, changed);
    receive(context, request);
    assert_unchanged();
    request = write_request("bad-protocol", 1, changed);
    request["protocol_version"] = 2;
    receive(context, request);
    assert_unchanged();
}

void check_storage_failures() {
    TemporaryConfiguration temporary;
    const auto initial = Config::load(temporary.path);
    const auto original = temporary.read();
    ContextFixture fixture;
    auto& context = fixture.context;
    const auto missing_path = temporary.path.parent_path() / "missing" / "edge.json";
    context.configure_parameters(initial, missing_path);
    context.set_strategy(std::make_unique<RecordingStrategy>());
    receive(context, write_request("save-failed", 1, changed_parameters(0.8, -0.3)));
    context.execute_strategy(
        lingmu::controller::to_microseconds(lingmu::controller::monotonic_time()));
    expect(context.parameter_snapshot().at("version") == 1 &&
               context.parameter_snapshot().at("parameters") ==
                   parameter_group(initial.parameters) &&
               !std::filesystem::exists(missing_path) && temporary.read() == original,
           "a failed save changed the active group or created a partial configuration");

    context.configure_parameters(initial, temporary.path);
    auto external = temporary.read();
    external["controller"]["parameter_version"] = 5;
    external["controller"]["pan"]["kp"] = -0.9;
    external["video"]["external_edit"] = true;
    temporary.write(external);
    receive(context, write_request("disk-conflict", 1, changed_parameters(0.8, -0.3)));
    context.execute_strategy(
        lingmu::controller::to_microseconds(lingmu::controller::monotonic_time()));
    expect(context.parameter_snapshot().at("version") == 1 &&
               context.parameter_snapshot().at("parameters") ==
                   parameter_group(initial.parameters) && temporary.read() == external,
           "a disk revision conflict overwrote the external edit or changed live state");
}

void check_parameters_change_strategy_output() {
    TemporaryConfiguration temporary;
    auto document = temporary.read();
    document["controller"]["detection_timeout_ms"] = 5000;
    document["controller"]["manual_timeout_ms"] = 5000;
    temporary.write(document);
    const auto initial = Config::load(temporary.path);
    ContextFixture fixture;
    auto& context = fixture.context;
    context.configure_parameters(initial, temporary.path);
    context.set_strategy(std::make_unique<lingmu::controller::AutoControlStrategy>());
    const auto now = [] {
        return lingmu::controller::to_microseconds(lingmu::controller::monotonic_time());
    };
    const auto cycle = [&] { return context.execute_strategy(now()); };
    const auto expect_velocity = [](const lingmu::controller::Velocity& velocity,
                                     double pan, double tilt, const char* message) {
        expect(velocity.pan_deg_s == pan && velocity.tilt_deg_s == tilt, message);
    };

    lingmu::DetectionBox box;
    box.left(350);
    box.right(370);
    box.top(260);
    box.bottom(280);
    lingmu::DetectionResult detection;
    detection.frame_id(100);
    detection.capture_timestamp_us(now());
    detection.image_width(640);
    detection.image_height(480);
    detection.target("person");
    detection.boxes({box});
    context.on_detection(detection);
    expect_velocity(cycle(), 16, -6,
                    "AUTO did not calculate the initial velocity for a valid detection");

    auto gains = parameter_group(initial.parameters);
    gains["pan"]["kp"] = 0.8;
    gains["tilt"]["kp"] = -0.5;
    receive(context, write_request("algorithm-gains", 1, gains));
    expect(context.status.pan_deg_s.load() == 16 &&
               context.status.tilt_deg_s.load() == -6,
           "staging online gains changed the previous control-cycle output");
    expect_velocity(cycle(), 32, -15,
                    "online pan and tilt gains did not affect AUTO's cached detection");
    context.consume_message();

    auto deadzones = gains;
    deadzones["pan"]["deadzone_pixels"] = 40;
    deadzones["tilt"]["deadzone_pixels"] = 30;
    receive(context, write_request("algorithm-deadzones", 2, deadzones));
    expect_velocity(cycle(), 0, 0,
                    "online pan and tilt deadzones did not suppress the same detection");
    context.consume_message();

    auto limits = gains;
    limits["pan"]["max_speed_deg_s"] = 10;
    limits["tilt"]["max_speed_deg_s"] = 8;
    receive(context, write_request("algorithm-auto-limits", 3, limits));
    expect_velocity(cycle(), 10, -8,
                    "online pan and tilt speed limits did not clamp AUTO output");
    expect(context.detections.latest()->frame_id() == 100 &&
               context.status.detections_accepted.load() == 1,
           "parameter updates replaced or reaccepted the original detection");
    context.consume_message();

    context.set_strategy(std::make_unique<lingmu::controller::ManualControlStrategy>());
    const auto received_us = now();
    context.manual_inputs.submit(100, -100, received_us);
    expect_velocity(cycle(), 10, -8,
                    "MANUAL did not inherit the currently confirmed online speed limits");
    auto manual_limits = limits;
    manual_limits["pan"]["max_speed_deg_s"] = 25;
    manual_limits["tilt"]["max_speed_deg_s"] = 12;
    receive(context, write_request("algorithm-manual-limits", 4, manual_limits));
    expect_velocity(cycle(), 25, -12,
                    "online speed limits did not update MANUAL's buffered input output");
    expect(context.manual_inputs.latest()->received_us == received_us &&
               context.parameter_snapshot().at("version") == 5 &&
               Config::load(temporary.path).parameter_version == 5,
           "MANUAL parameter application replaced its input or lost its saved revision");
    context.consume_message();
}

}  // namespace

int main() {
    try {
        const auto configuration =
            "<CycloneDDS><Domain><Discovery><Tag>lingmu-controller-parameters-test-" +
            std::to_string(::getpid()) + "</Tag></Discovery></Domain></CycloneDDS>";
        expect(::setenv("CYCLONEDDS_URI", configuration.c_str(), 1) == 0,
               "isolate parameter test DDS participants");
        struct Shutdown {
            ~Shutdown() { test_gimbal().shutdown(); }
        } shutdown;
        check_cycle_boundary();
        check_rejected_writes();
        check_storage_failures();
        check_parameters_change_strategy_output();
        std::cout << "Controller online parameter transactions passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Controller online parameter transactions failed: "
                  << error.what() << '\n';
        return 1;
    }
}
