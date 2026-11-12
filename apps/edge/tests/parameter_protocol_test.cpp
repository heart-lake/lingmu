#include "parameter_protocol.h"

#include <exception>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace {

using Json = nlohmann::json;
using namespace lingmu::controller;

void expect(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void expect_rejected(const Json& message) {
    try {
        parse_parameter_request(message);
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error("parameter protocol accepted malformed request: " +
                             message.dump());
}

Json valid_request() {
    return {{"type", "set_parameters"},
            {"protocol_version", 1},
            {"request_id", "tuning-1:client_a.b"},
            {"version", 5},
            {"parameters", parameters_json({{0.4, 5, 60}, {-0.2, 5, 20}})}};
}

void check_valid_requests() {
    const auto set = parse_parameter_request(valid_request());
    expect(set && set->type == ParameterRequest::Type::Set &&
           set->version == 5 && set->request_id == "tuning-1:client_a.b" &&
           set->parameters.pan.kp == 0.4 && set->parameters.tilt.kp == -0.2,
           "parameter request values did not survive parsing");

    const auto get = parse_parameter_request({{"type", "get_parameters"},
        {"protocol_version", 1}, {"request_id", "get-1"}});
    expect(get && get->type == ParameterRequest::Type::Get &&
           get->request_id == "get-1", "get parameter request was not recognized");
    for (const Json message : {Json(nullptr), Json::array(), Json::object(),
                              Json{{"type", "stop"}}, Json{{"type", true}}})
        expect(!parse_parameter_request(message),
               "unrelated message was claimed by the parameter protocol");

    auto request = valid_request();
    request["version"] = kMaxParameterVersion;
    request["request_id"] = std::string(64, 'a');
    request["parameters"] = parameters_json(
        {{-100, 0, 0}, {100, 4096, 87.89}});
    expect(parse_parameter_request(request).has_value(),
           "parameter protocol rejected inclusive bounds");
    const auto limits = parameter_limits_json();
    expect(limits.at("kp").at("min") == -100 &&
           limits.at("kp").at("max") == 100 &&
           limits.at("deadzone_pixels").at("max") == 4096 &&
           limits.at("max_speed_deg_s").at("max") == 87.89,
           "parameter limits do not match validation bounds");
}

void check_request_metadata() {
    for (const auto* type : {"get_parameters", "set_parameters"}) {
        for (const auto* field : {"protocol_version", "request_id"}) {
            auto request = valid_request();
            request["type"] = type;
            request.erase(field);
            expect_rejected(request);
        }
        for (const Json version : {Json(0), Json(2), Json(-1), Json(1.0),
                                  Json(true), Json("1"), Json(nullptr)}) {
            auto request = valid_request();
            request["type"] = type;
            request["protocol_version"] = version;
            expect_rejected(request);
        }
        for (const Json id : {Json(""), Json(std::string(65, 'a')),
                              Json("has space"), Json("with/slash"),
                              Json("中文"), Json(std::string("nul\0byte", 8)),
                              Json(1), Json(true), Json(nullptr)}) {
            auto request = valid_request();
            request["type"] = type;
            request["request_id"] = id;
            expect_rejected(request);
        }
    }

    for (const Json version : {Json(0), Json(-1), Json(1.0), Json(true),
                              Json("1"), Json(nullptr),
                              Json(kMaxParameterVersion + 1),
                              Json(std::numeric_limits<std::uint64_t>::max())}) {
        auto request = valid_request();
        request["version"] = version;
        expect_rejected(request);
    }
    for (const auto* field : {"version", "parameters"}) {
        auto request = valid_request();
        request.erase(field);
        expect_rejected(request);
    }
}

void check_parameter_values() {
    for (const auto* axis : {"pan", "tilt"}) {
        auto request = valid_request();
        request["parameters"].erase(axis);
        expect_rejected(request);
        request = valid_request();
        request["parameters"][axis] = Json::array();
        expect_rejected(request);

        for (const auto* field : {"kp", "deadzone_pixels", "max_speed_deg_s"}) {
            request = valid_request();
            request["parameters"][axis].erase(field);
            expect_rejected(request);
            for (const Json value : {Json(nullptr), Json(true), Json("5"),
                                     Json::array(), Json::object(),
                                     Json(std::numeric_limits<double>::infinity()),
                                     Json(std::numeric_limits<double>::quiet_NaN())}) {
                request = valid_request();
                request["parameters"][axis][field] = value;
                expect_rejected(request);
            }
        }
        for (const auto value : {-100.01, 100.01}) {
            request = valid_request();
            request["parameters"][axis]["kp"] = value;
            expect_rejected(request);
        }
        for (const auto value : {-0.01, 4096.01}) {
            request = valid_request();
            request["parameters"][axis]["deadzone_pixels"] = value;
            expect_rejected(request);
        }
        for (const auto value : {-0.01, 87.89001}) {
            request = valid_request();
            request["parameters"][axis]["max_speed_deg_s"] = value;
            expect_rejected(request);
        }
    }
    for (const Json value : {Json(nullptr), Json(true), Json::array()}) {
        auto request = valid_request();
        request["parameters"] = value;
        expect_rejected(request);
    }
}

}  // namespace

int main() {
    try {
        check_valid_requests();
        check_request_metadata();
        check_parameter_values();
        std::cout << "Controller parameter protocol checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
