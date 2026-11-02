/** @file text_command.h
 * @brief 调试串口的有界逐字节文本解析，不依赖 ESP-IDF。
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

/** @brief 测试允许的最大绝对全步频率；不是已标定的机械速度上限。 */
#define TEST_MAX_STEPS_PER_SECOND 500

/** @brief 未完成的一行；超长或包含非法字节时丢弃整行直到换行。 */
typedef struct {
    char line[48];
    size_t length;
    int invalid;
} text_command_parser_t;

/** @brief 解析结果；空行及 CRLF 中的第二个换行返回 NONE。 */
typedef enum {
    TEXT_COMMAND_NONE,
    TEXT_COMMAND_VALID,
    TEXT_COMMAND_INVALID,
} text_command_result_t;

/**
 * @brief 接收一个字节，仅在完整合法行结束时更新两轴速度。
 * @param[in,out] parser 调用前清零；串口接收错误后也须清零。
 * @param[in] byte 串口收到的原始字节，CR 或 LF 结束一行。
 * @param[out] speeds 合法时输出水平、垂直有符号全步/秒，其余结果不修改。
 * @return 当前字节是否结束一条合法或非法命令。
 * @note 一行恰好两个以空格或 TAB 分隔的十进制整数，允许符号和首尾空白。
 */
text_command_result_t text_command_feed(text_command_parser_t *parser,
                                        uint8_t byte, int speeds[2]);
