#include "config_json.h"

#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
namespace lingmu::config_json {

const Json& required_field(const Json& document, const char* name) {
    const auto field = document.find(name);
    if (field == document.end())
        throw std::invalid_argument(std::string(name) +
                                    ": missing required field");
    return *field;
}

const Json& required_object(const Json& document, const char* name) {
    const auto& field = required_field(document, name);
    if (!field.is_object())
        throw std::invalid_argument(std::string(name) +
                                    ": must be a JSON object");
    return field;
}

std::string read_string(const Json& document, const char* name) {
    const auto& field = required_field(document, name);
    if (!field.is_string())
        throw std::invalid_argument(std::string(name) +
                                    ": must be a string");
    return field.get<std::string>();
}

std::uint64_t read_u64(const Json& document, const char* name) {
    const auto& field = required_field(document, name);
    // 不允许把浮点数截断，或把负数转换为很大的无符号整数。
    if (!field.is_number_integer())
        throw std::invalid_argument(
            std::string(name) + ": must be a non-negative integer");

    if (field.is_number_unsigned())
        return field.get<std::uint64_t>();

    const auto value = field.get<std::int64_t>();
    if (value < 0)
        throw std::invalid_argument(
            std::string(name) + ": must be a non-negative integer");
    return static_cast<std::uint64_t>(value);
}

std::uint32_t read_u32(const Json& document, const char* name) {
    const auto value = read_u64(document, name);
    if (value > std::numeric_limits<std::uint32_t>::max())
        throw std::invalid_argument(
            std::string(name) + ": integer exceeds the 32-bit range");
    return static_cast<std::uint32_t>(value);
}

}  // namespace lingmu::config_json
