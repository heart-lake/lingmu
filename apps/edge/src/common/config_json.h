#pragma once

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace lingmu::config_json {

using Json = nlohmann::json;

// 这些函数只检查 JSON 的存在性、类型和可表示范围；业务语义仍由各模块
// Config::validate() 负责。
const Json& required_field(const Json& document, const char* name);
const Json& required_object(const Json& document, const char* name);

std::string read_string(const Json& document, const char* name);
std::uint32_t read_u32(const Json& document, const char* name);
std::uint64_t read_u64(const Json& document, const char* name);

// 用于 JSON 数字与 C++ 浮点配置之间的边界转换；调用方显式指定目标类型。
template<typename T>
T read_number(const Json& document, const char* name);

template<typename T>
T read_number(const Json& document, const char* name) {
    static_assert(std::is_floating_point_v<T>,
                  "read_number accepts floating-point configuration values");

    const auto& field = required_field(document, name);
    if (!field.is_number())
        throw std::invalid_argument(std::string(name) + ": must be a number");

    const T value = field.get<T>();
    if constexpr (std::is_floating_point_v<T>) {
        if (!std::isfinite(value))
            throw std::invalid_argument(std::string(name) +
                                        ": must be a finite number");
    }
    return value;
}

}  // namespace lingmu::config_json
