/**
 * @file main.c
 * @brief UART0 文本命令控制双轴；USB Serial/JTAG 保留为开发日志接口。
 */
#include <stdio.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "motor_control.h"
#include "text_command.h"

static const char *TAG = "firmware";
static const uart_port_t CONTROL_UART = UART_NUM_0;

/** @brief 回应仅表示软件接纳情况，不能证明电机实际运动。 */
static void send_reply(const char *reply)
{
    (void)uart_write_bytes(CONTROL_UART, reply, strlen(reply));
}

/** @brief 初始化 115200、8N1、无流控的独立测试串口与接收事件队列。 */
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
    return uart_driver_install(CONTROL_UART, 1024, 256, 16, events, 0);
}

/** @brief 逐字节组帧，完整合法行才提交两轴目标。 */
static void receive_data(text_command_parser_t *parser, size_t count)
{
    uint8_t bytes[64];
    while (count != 0) {
        const size_t wanted = count < sizeof(bytes) ? count : sizeof(bytes);
        const int received = uart_read_bytes(CONTROL_UART, bytes, wanted, 0);
        if (received <= 0)
            break;
        count -= (size_t)received;
        for (int index = 0; index < received; ++index) {
            int speeds[2];
            const text_command_result_t result = text_command_feed(parser, bytes[index], speeds);
            if (result == TEXT_COMMAND_INVALID) {
                send_reply("ERR expected two integers in [-500,500]\r\n");
                continue;
            }
            if (result != TEXT_COMMAND_VALID)
                continue;
            const esp_err_t error = motor_control_set_velocity(speeds[0], speeds[1]);
            if (error != ESP_OK) {
                send_reply("ERR motor fault; reset required\r\n");
                ESP_LOGE(TAG, "Command rejected: %s", esp_err_to_name(error));
                continue;
            }
            char reply[48];
            (void)snprintf(reply, sizeof(reply), "OK %d %d\r\n", speeds[0], speeds[1]);
            send_reply(reply);
        }
    }
}

/** @brief 启动时不转动；串口任务不负责换相，阻塞时仍由硬件定时器检查超时。 */
void app_main(void)
{
    ESP_LOGI(TAG, "firmware started; text motor test, UART0 RX=20 TX=21");
    QueueHandle_t events = NULL;
    esp_err_t error = init_uart(&events);
    if (error == ESP_OK)
        error = motor_control_init();
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Initialization failed: %s", esp_err_to_name(error));
        return;
    }
    send_reply("READY text-test steps/s; timeout=3000ms\r\n");
    text_command_parser_t parser = {0};
    for (;;) {
        uart_event_t event;
        if (xQueueReceive(events, &event, portMAX_DELAY) != pdTRUE)
            continue;
        if (event.type == UART_DATA) {
            receive_data(&parser, event.size);
        } else if (event.type == UART_FIFO_OVF || event.type == UART_BUFFER_FULL ||
                   event.type == UART_FRAME_ERR || event.type == UART_PARITY_ERR ||
                   event.type == UART_BREAK) {
            /** 丢字节后不能把剩余半行当新命令，停止并等到下一换行再恢复。 */
            (void)motor_control_set_velocity(0, 0);
            (void)uart_flush_input(CONTROL_UART);
            (void)xQueueReset(events);
            parser = (text_command_parser_t){.invalid = 1};
            send_reply("ERR UART receive; stopped; send newline then retry\r\n");
        }
    }
}
