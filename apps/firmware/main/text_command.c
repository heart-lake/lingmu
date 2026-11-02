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

/** @brief 完整解析两轴整数；先检查界限再乘十，避免整数溢出。 */
static bool parse_line(const char *line, int speeds[2])
{
    int parsed[2];
    const char *cursor = line;
    for (size_t axis = 0; axis < 2; ++axis) {
        while (is_space(*cursor))
            ++cursor;
        int sign = 1;
        if (*cursor == '+' || *cursor == '-') {
            if (*cursor == '-')
                sign = -1;
            ++cursor;
        }
        if (*cursor < '0' || *cursor > '9')
            return false;
        int value = 0;
        while (*cursor >= '0' && *cursor <= '9') {
            const int digit = *cursor++ - '0';
            if (value > (TEST_MAX_STEPS_PER_SECOND - digit) / 10)
                return false;
            value = value * 10 + digit;
        }
        parsed[axis] = sign * value;
        if (axis == 0 && !is_space(*cursor))
            return false;
    }
    while (is_space(*cursor))
        ++cursor;
    if (*cursor != '\0')
        return false;
    speeds[0] = parsed[0];
    speeds[1] = parsed[1];
    return true;
}

text_command_result_t text_command_feed(text_command_parser_t *parser,
                                        uint8_t byte, int speeds[2])
{
    if (byte == '\r' || byte == '\n') {
        text_command_result_t result = TEXT_COMMAND_NONE;
        if (parser->invalid)
            result = TEXT_COMMAND_INVALID;
        else if (parser->length != 0) {
            parser->line[parser->length] = '\0';
            result = parse_line(parser->line, speeds)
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
