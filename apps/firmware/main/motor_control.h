/** @file motor_control.h
 * @brief 双轴角速度控制；初始化和设置命令只由主任务调用。
 */
#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "serial_protocol.h"

/** @brief command 的最长保持时间，由独立于串口任务的定时器检查。 */
#define MOTOR_COMMAND_TIMEOUT_US 100000

/**
 * @brief 云台每圈全步数；按 28BYJ48 双相全步、标称 64:1 内置减速及输出轴直连取理论值。
 * @note 两轴分别保留校正入口；未经过实际齿比、外部传动和机械误差标定。
 *       此值作为机械换算基准，半步策略自动乘二，即默认每圈 4096 半步。
 */
#define MOTOR_PAN_FULL_STEPS_PER_REV 2048
#define MOTOR_TILT_FULL_STEPS_PER_REV 2048

/**
 * @brief 以全步为基准保留原角速度上限，半步策略对应最多 1000 半步/秒。
 * @note 不表示机械负载下已验证的最大速度。
 */
#define MOTOR_MAX_FULL_STEPS_PER_SECOND 500

/** @brief 按各轴每圈步数向下取整得到最大输入角速度，单位千分之一度/秒。 */
#define MOTOR_PAN_MAX_MDEG_S \
    (MOTOR_MAX_FULL_STEPS_PER_SECOND * 360000 / MOTOR_PAN_FULL_STEPS_PER_REV)
#define MOTOR_TILT_MAX_MDEG_S \
    (MOTOR_MAX_FULL_STEPS_PER_SECOND * 360000 / MOTOR_TILT_FULL_STEPS_PER_REV)

/**
 * @brief 配置固定接线和定时器，上电保持两轴输出关闭，等待命令。
 * @return ESP_OK 或步频配置、GPIO、GPTimer 初始化错误；失败后禁止重试初始化。
 */
esp_err_t motor_control_init(void);

/**
 * @brief 将两轴目标角速度换算为步频，一起接纳并刷新命令截止时间。
 * @param[in] pan_mdeg_s 水平轴千分之一度/秒；正数顺时针，零停止换相并保留相位。
 * @param[in] tilt_mdeg_s 垂直轴千分之一度/秒；范围由本轴最大角速度定义。
 * @return ESP_OK 表示目标已接纳，不表示实际电机已达到该速度。
 * @retval ESP_ERR_INVALID_ARG 任一速率越界，整条命令不生效。
 * @retval ESP_ERR_INVALID_STATE 尚未初始化。
 * @return 其他错误为已锁定的 GPIO 故障；需检查后复位，普通命令不能解除。
 */
esp_err_t motor_control_set_velocity(int32_t pan_mdeg_s, int32_t tilt_mdeg_s);

/** @brief 原子读取控制监督状态供 heart 使用；未初始化成功或已锁定故障时返回 FAULT。 */
serial_heart_state_t motor_control_state(void);

/** @brief UART 接收异常时立即清零目标并保留相位；下一合法 command 可恢复，GPIO 故障仍锁定。 */
void motor_control_receive_error(void);
