/** @file main.c
 * @brief UART0 收 command、发 heart；USB Serial/JTAG 输出开发日志。
 */
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "motor_control.h"
#include "serial_protocol.h"

static const char *TAG = "firmware";
static const uart_port_t CONTROL_UART = UART_NUM_0;

/** @brief 保持 115200、8N1、无流控；TX 不启用积压队列，由非阻塞 FIFO 写入发送 heart。 */
static esp_err_t init_uart(QueueHandle_t *events)
{
    const uart_config_t config = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t error = uart_param_config(CONTROL_UART, &config);
    if (error != ESP_OK)
        return error;
    error = uart_set_pin(CONTROL_UART, 21, 20,
                         UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE,
                         UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (error != ESP_OK)
        return error;
    return uart_driver_install(CONTROL_UART, 1024, 0, 16, events, 0);
}

/** @brief 读取当前有限批次，在所有完整合法 command 中只提交最后一条。 */
static void receive_commands(serial_command_parser_t *parser)
{
    static const int32_t limits[2] = {MOTOR_PAN_MAX_MDEG_S, MOTOR_TILT_MAX_MDEG_S};
    size_t available = 0;
    if (uart_get_buffered_data_len(CONTROL_UART, &available) != ESP_OK)
        return;
    if (available > 1024)
        available = 1024;
    bool received_command = false;
    int32_t latest[2] = {0};
    uint8_t bytes[64];
    while (available != 0) {
        const size_t wanted = available < sizeof(bytes) ? available : sizeof(bytes);
        const int received = uart_read_bytes(CONTROL_UART, bytes, wanted, 0);
        if (received <= 0)
            break;
        available -= (size_t)received;
        const int64_t now = esp_timer_get_time();
        (void)serial_command_expire(parser, now);
        for (int index = 0; index < received; ++index)
            if (serial_command_feed(parser, bytes[index], now, limits, latest))
                received_command = true;
    }
    if (received_command)
        (void)motor_control_set_velocity(latest[0], latest[1]);
}

/** @brief UART 接收异常不再信任剩余字节，立即通知执行端停止，再清空候选和缓存。 */
static void receive_error(serial_command_parser_t *parser)
{
    motor_control_receive_error();
    (void)uart_flush_input(CONTROL_UART);
    serial_command_reset(parser, esp_timer_get_time());
}

/** @brief 每次最多保留一个 heart，部分发送时先完成；不逐条回复 command。 */
static void send_heart(int64_t now)
{
    static uint8_t bytes[SERIAL_HEART_SIZE];
    static size_t offset = SERIAL_HEART_SIZE;
    static int64_t last_heart = -1;
    static bool error_logged;
    if (offset == SERIAL_HEART_SIZE &&
        (last_heart < 0 || now - last_heart >= SERIAL_HEART_PERIOD_US)) {
        serial_heart_encode(motor_control_state(), bytes);
        offset = 0;
        last_heart = now;
    }
    if (offset == SERIAL_HEART_SIZE)
        return;
    const int written = uart_tx_chars(CONTROL_UART, (const char *)bytes + offset,
                                      SERIAL_HEART_SIZE - offset);
    if (written >= 0)
        offset += (size_t)written;
    else if (!error_logged) {
        ESP_LOGE(TAG, "UART heart transmit failed");
        error_logged = true;
    }
}

/** @brief 接收等待最多一个 RTOS tick；换相与 100 ms 运动超时由独立 GPTimer 处理。 */
void app_main(void)
{
    QueueHandle_t events = NULL;
    const esp_err_t uart_error = init_uart(&events);
    if (uart_error != ESP_OK) {
        ESP_LOGE(TAG, "UART initialization failed: %s", esp_err_to_name(uart_error));
        return;
    }
    const esp_err_t motor_error = motor_control_init();
    if (motor_error != ESP_OK)
        ESP_LOGE(TAG, "Motor initialization failed: %s", esp_err_to_name(motor_error));
    ESP_LOGI(TAG, "firmware v2: UART0 RX=20 TX=21; command/heart binary packets");
    serial_command_parser_t parser;
    serial_command_reset(&parser, esp_timer_get_time());
    for (;;) {
        (void)serial_command_expire(&parser, esp_timer_get_time());
        uart_event_t event;
        bool rx_error = false;
        /** 合并当前事件，只读取一次接收批次，避免按事件重放积压目标。 */
        if (xQueueReceive(events, &event, 1) == pdTRUE) {
            for (unsigned index = 0; index < 16; ++index) {
                if (event.type == UART_FIFO_OVF || event.type == UART_BUFFER_FULL ||
                    event.type == UART_FRAME_ERR || event.type == UART_PARITY_ERR ||
                    event.type == UART_BREAK)
                    rx_error = true;
                if (xQueueReceive(events, &event, 0) != pdTRUE)
                    break;
            }
        }
        if (rx_error)
            receive_error(&parser);
        else
            receive_commands(&parser);
        send_heart(esp_timer_get_time());
    }
}
