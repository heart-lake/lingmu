/** @file text_command.c
 * @brief 手动测试命令解析与溢出检查。
 */
#include "text_command.h"

#include <stdbool.h>

/** @brief 只接受 ASCII 空格或 TAB，避免区域设置改变协议。 */
static bool is_space(char value)
{
    return value == ' ' || value == '\t';
}

/** @brief 解析度/秒的十进制文本，精确保存为千分之一度/秒，不使用浮点数。 */
static bool parse_speed(const char **position, int32_t *speed_mdeg_s)
{
    const char *cursor = *position;
    const bool negative = *cursor == '-';
    if (*cursor == '+' || *cursor == '-')
        ++cursor;
    if (*cursor < '0' || *cursor > '9')
        return false;
    const uint32_t limit = (uint32_t)INT32_MAX + (negative ? 1U : 0U);
    uint32_t whole = 0;
    while (*cursor >= '0' && *cursor <= '9') {
        const unsigned digit = (unsigned)(*cursor++ - '0');
        if (whole > (limit / 1000U - digit) / 10U)
            return false;
        whole = whole * 10U + digit;
    }
    uint32_t fraction = 0;
    unsigned decimals = 0;
    if (*cursor == '.') {
        ++cursor;
        if (*cursor < '0' || *cursor > '9')
            return false;
        while (*cursor >= '0' && *cursor <= '9') {
            if (++decimals > 3)
                return false;
            fraction = fraction * 10U + (unsigned)(*cursor++ - '0');
        }
    }
    while (decimals++ < 3)
        fraction *= 10U;
    const uint32_t scaled = whole * 1000U;
    if (scaled > limit - fraction)
        return false;
    const uint32_t magnitude = scaled + fraction;
    /** 负数极限用单独分支，避免对 INT32_MIN 求相反数或进行越界转换。 */
    if (negative && magnitude == (uint32_t)INT32_MAX + 1U)
        *speed_mdeg_s = INT32_MIN;
    else
        *speed_mdeg_s = negative ? -(int32_t)magnitude : (int32_t)magnitude;
    *position = cursor;
    return true;
}

/** @brief 两轴都通过格式及表示范围检查后才一起输出，避免只修改一轴。 */
static bool parse_line(const char *line, int32_t speeds_mdeg_s[2])
{
    int32_t parsed[2];
    const char *cursor = line;
    for (size_t axis = 0; axis < 2; ++axis) {
        while (is_space(*cursor))
            ++cursor;
        if (!parse_speed(&cursor, &parsed[axis]))
            return false;
        if (axis == 0 && !is_space(*cursor))
            return false;
    }
    while (is_space(*cursor))
        ++cursor;
    if (*cursor != '\0')
        return false;
    speeds_mdeg_s[0] = parsed[0];
    speeds_mdeg_s[1] = parsed[1];
    return true;
}

text_command_result_t text_command_feed(text_command_parser_t *parser,
                                        uint8_t byte, int32_t speeds_mdeg_s[2])
{
    if (byte == '\r' || byte == '\n') {
        text_command_result_t result = TEXT_COMMAND_NONE;
        if (parser->invalid)
            result = TEXT_COMMAND_INVALID;
        else if (parser->length != 0) {
            parser->line[parser->length] = '\0';
            result = parse_line(parser->line, speeds_mdeg_s)
                         ? TEXT_COMMAND_VALID : TEXT_COMMAND_INVALID;
        }
        parser->length = 0;
        parser->invalid = 0;
        return result;
    }
    if (parser->invalid)
        return TEXT_COMMAND_NONE;
    if ((byte < 0x20 && byte != '\t') || byte > 0x7e ||
        parser->length == sizeof(parser->line) - 1) {
        parser->invalid = 1;
        return TEXT_COMMAND_NONE;
    }
    parser->line[parser->length++] = (char)byte;
    return TEXT_COMMAND_NONE;
}
