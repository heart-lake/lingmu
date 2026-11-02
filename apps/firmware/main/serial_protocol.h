/** @file serial_protocol.h
 * @brief v2 command 接收状态机与 heart 编码；字节契约见公共串口协议。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SERIAL_COMMAND_SIZE 14U
#define SERIAL_HEART_SIZE 7U
#define SERIAL_STATE_TIMEOUT_US 20000
#define SERIAL_HEART_PERIOD_US 100000

/** @brief heart 唯一的业务字段，不代表实测机械状态。 */
typedef enum {
    SERIAL_HEART_WAITING = 0,
    SERIAL_HEART_ACTIVE = 1,
    SERIAL_HEART_ZERO = 2,
    SERIAL_HEART_TIMEOUT = 3,
    SERIAL_HEART_FAULT = 4,
    SERIAL_HEART_RX_ERROR = 5,
} serial_heart_state_t;

/** @brief 六个接收状态；进入下一状态时重置驻留时间。 */
typedef enum {
    SERIAL_WAIT_A5,
    SERIAL_WAIT_5A,
    SERIAL_READ_VERSION,
    SERIAL_READ_TYPE,
    SERIAL_READ_PAYLOAD,
    SERIAL_READ_CRC,
} serial_rx_state_t;

typedef struct {
    serial_rx_state_t state;
    uint8_t bytes[SERIAL_COMMAND_SIZE];
    size_t used;
    int64_t state_since_us;
} serial_command_parser_t;

/** @brief 丢弃整个候选，重新等待 A5；初始化及 UART 接收错误后调用。 */
void serial_command_reset(serial_command_parser_t *parser, int64_t now_us);

/** @brief 无新字节时也调用；同一状态超过 20 ms 即重置，不回看候选。 */
bool serial_command_expire(serial_command_parser_t *parser, int64_t now_us);

/**
 * @brief 接收一字节，仅完整合法 command 更新输出。
 * @param[in] limits 两轴允许的最大绝对角速度，千分之一度/秒。
 * @param[out] speeds_mdeg_s 合法包的两轴速度；返回 false 时不修改。
 * @return 是否得到一个完整合法包；调用方每批只采用最后一个合法目标。
 */
bool serial_command_feed(serial_command_parser_t *parser, uint8_t byte,
                         int64_t now_us, const int32_t limits[2],
                         int32_t speeds_mdeg_s[2]);

/** @brief 按 v2 布局编码一个 heart；state 须为定义的六种状态之一。 */
void serial_heart_encode(serial_heart_state_t state, uint8_t bytes[SERIAL_HEART_SIZE]);
