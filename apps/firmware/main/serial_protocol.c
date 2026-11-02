/** @file serial_protocol.c
 * @brief 有界逐字节解析；错误立即丢弃候选及错误字节，不进行重同步回看。
 */
#include "serial_protocol.h"

/** @brief CRC-16/IBM-3740，参数和覆盖范围由公共协议规定。 */
static uint16_t packet_crc(const uint8_t *bytes, size_t length)
{
    uint16_t crc = 0xffff;
    for (size_t index = 0; index < length; ++index) {
        crc ^= (uint16_t)bytes[index] << 8;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (uint16_t)((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
    return crc;
}

/** @brief 显式解码小端补码，避免无符号到有符号的越界转换。 */
static int32_t read_speed(const uint8_t *bytes)
{
    uint32_t value = 0;
    for (unsigned index = 0; index < 4; ++index)
        value |= (uint32_t)bytes[index] << (8 * index);
    return value <= INT32_MAX ? (int32_t)value : -1 - (int32_t)(UINT32_MAX - value);
}

void serial_command_reset(serial_command_parser_t *parser, int64_t now_us)
{
    *parser = (serial_command_parser_t){.state_since_us = now_us};
}

bool serial_command_expire(serial_command_parser_t *parser, int64_t now_us)
{
    if (now_us - parser->state_since_us <= SERIAL_STATE_TIMEOUT_US)
        return false;
    serial_command_reset(parser, now_us);
    return true;
}

bool serial_command_feed(serial_command_parser_t *parser, uint8_t byte,
                         int64_t now_us, const int32_t limits[2],
                         int32_t speeds_mdeg_s[2])
{
    if (serial_command_expire(parser, now_us))
        return false;
    serial_rx_state_t next = parser->state;
    bool valid = true;
    switch (parser->state) {
    case SERIAL_WAIT_A5:
        if (byte != 0xa5)
            return false;
        next = SERIAL_WAIT_5A;
        break;
    case SERIAL_WAIT_5A:
        valid = byte == 0x5a;
        next = SERIAL_READ_VERSION;
        break;
    case SERIAL_READ_VERSION:
        valid = byte == 2;
        next = SERIAL_READ_TYPE;
        break;
    case SERIAL_READ_TYPE:
        valid = byte == 0x10;
        next = SERIAL_READ_PAYLOAD;
        break;
    case SERIAL_READ_PAYLOAD:
    case SERIAL_READ_CRC:
        break;
    }
    if (!valid) {
        serial_command_reset(parser, now_us);
        return false;
    }
    parser->bytes[parser->used++] = byte;
    if (parser->state == SERIAL_READ_PAYLOAD) {
        /** 一个轴的四字节收齐就检查范围，不等到 CRC 状态才发现字段错误。 */
        if (parser->used == 8 || parser->used == 12) {
            const size_t axis = parser->used == 8 ? 0 : 1;
            const int32_t speed = read_speed(parser->bytes + 4 + axis * 4);
            if (speed < -limits[axis] || speed > limits[axis]) {
                serial_command_reset(parser, now_us);
                return false;
            }
        }
        if (parser->used == 12)
            next = SERIAL_READ_CRC;
    } else if (parser->state == SERIAL_READ_CRC && parser->used == SERIAL_COMMAND_SIZE) {
        const uint16_t received = (uint16_t)parser->bytes[12] | (uint16_t)parser->bytes[13] << 8;
        valid = packet_crc(parser->bytes + 2, 10) == received;
        if (valid) {
            speeds_mdeg_s[0] = read_speed(parser->bytes + 4);
            speeds_mdeg_s[1] = read_speed(parser->bytes + 8);
        }
        serial_command_reset(parser, now_us);
        return valid;
    }
    if (next != parser->state) {
        parser->state = next;
        parser->state_since_us = now_us;
    }
    return false;
}

void serial_heart_encode(serial_heart_state_t state, uint8_t bytes[SERIAL_HEART_SIZE])
{
    bytes[0] = 0xa5;
    bytes[1] = 0x5a;
    bytes[2] = 2;
    bytes[3] = 0x20;
    bytes[4] = (uint8_t)state;
    const uint16_t crc = packet_crc(bytes + 2, 3);
    bytes[5] = (uint8_t)crc;
    bytes[6] = (uint8_t)(crc >> 8);
}
