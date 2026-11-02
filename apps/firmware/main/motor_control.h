/** @file motor_control.h
 * @brief 双轴测试控制；初始化和设置命令只由主任务调用。
 */
#pragma once

#include "esp_err.h"

/** @brief 有效测试命令的最长保持时间，使用独立于串口任务的定时器检查。 */
#define MOTOR_COMMAND_TIMEOUT_US 3000000

/**
 * @brief 配置固定接线和定时器，上电保持两轴输出关闭，等待命令。
 * @return ESP_OK 或 GPIO、GPTimer 初始化错误；失败后禁止重试初始化。
 */
esp_err_t motor_control_init(void);

/**
 * @brief 原子替换两轴有符号全步/秒速率，并刷新命令截止时间。
 * @param[in] pan 水平轴速率；零表示停止换相并保留已有通电相位。
 * @param[in] tilt 垂直轴速率；范围同 text_command.h 中的测试上限。
 * @return ESP_OK 表示目标已接纳，不表示实际电机已达到该速度。
 * @retval ESP_ERR_INVALID_ARG 任一速率越界，整条命令不生效。
 * @retval ESP_ERR_INVALID_STATE 尚未初始化。
 * @return 其他错误为已锁定的 GPIO 故障；需检查后复位，普通命令不能解除。
 */
esp_err_t motor_control_set_velocity(int pan, int tilt);
