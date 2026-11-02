/** @file text_command.h
 * @brief 调试串口的有界逐字节文本解析，不依赖 ESP-IDF。
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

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
 * @param[out] speeds_mdeg_s 合法时输出水平、垂直有符号千分之一度/秒，其余结果不修改。
 * @return 当前字节是否结束一条合法或非法命令。
 * @note 输入单位为度/秒，一行恰好两个以空格或 TAB 分隔的十进制数，
 *       小数点前后须有数字，最多三位小数；允许符号和首尾空白。
 *       此处只检查格式与 int32 表示范围，机械速率上限由控制层检查。
 */
text_command_result_t text_command_feed(text_command_parser_t *parser,
                                        uint8_t byte, int32_t speeds_mdeg_s[2]);
