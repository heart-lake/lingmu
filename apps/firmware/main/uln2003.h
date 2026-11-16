/**
 * @file uln2003.h
 * @brief ULN2003 单轴驱动的状态与接口，换相算法由注入的策略提供。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "esp_err.h"
#include "uln2003_drive_strategy.h"

/**
 * @brief 单轴电机的软件执行状态。
 * @note 由同一执行上下文独占，任务与中断不得并发访问。
 *       换相时序与运动监督由调用方负责。
 */
typedef struct {
    gpio_num_t inputs[4]; ///< 按逻辑相位 A、B、C、D 排列的四个 GPIO。
    const uln2003_drive_strategy_t *strategy; ///< 初始化时注入，使用期间不可更换。
    uint8_t phase; ///< 当前策略中的相位下标。
    int64_t commanded_steps; ///< 有符号的累计策略步数；半步策略下计半步，不是实测位移。
    bool initialized; ///< GPIO 初始化是否已经成功。
    bool phase_active; ///< 是否已建立可继续步进的通电相位，不表示正在转动。
} uln2003_motor_t;

/**
 * @brief 初始化电机 GPIO，并将四路输出置低。
 * @param[in,out] motor 电机状态，调用前必须清零。
 * @param[in] inputs 按 A、B、C、D 排列的四个可输出且互不重复的 GPIO。
 * @param[in] strategy 换相策略，在电机使用期间必须保持有效且不可修改。
 * @retval ESP_OK 初始化成功，尚未建立通电相位。
 * @retval ESP_ERR_INVALID_ARG 指针或策略回调为空、策略步数倍率为零、GPIO 非法或重复。
 * @retval ESP_ERR_INVALID_STATE 电机状态已经初始化。
 * @return 其他错误码表示底层 GPIO 操作失败。
 */
esp_err_t uln2003_init(uln2003_motor_t *motor, const gpio_num_t inputs[4],
                       const uln2003_drive_strategy_t *strategy);

/**
 * @brief 按保存的相位通电保持，不增加累计步数。
 * @param[in,out] motor 已初始化的电机状态。
 * @retval ESP_OK 通电相位已成功建立，允许继续步进。
 * @retval ESP_ERR_INVALID_STATE 指针为空或尚未初始化。
 * @return 其他错误码表示底层 GPIO 操作失败。
 * @note 首次通电可能产生对齐位移，该位移未经测量，不计入累计步数。
 *       可在中断中调用；缓存关闭时须启用 CONFIG_GPIO_CTRL_FUNC_IN_IRAM，
 *       并保证电机状态、策略及其数据位于内部 RAM，策略回调位于 IRAM。
 *       半步策略可能保持单相通电，保持力取决于当前相位和负载。
 */
esp_err_t uln2003_hold(uln2003_motor_t *motor);

/**
 * @brief 沿指定方向输出一个策略步，并在成功后更新相位及累计步数。
 * @param[in,out] motor 已初始化并建立通电相位的电机状态。
 * @param[in] direction 相序方向，只接受正向 +1 或反向 -1。
 * @pre 必须先成功调用 uln2003_hold()，释放输出后需要重新建立通电相位。
 * @retval ESP_OK 换相成功，累计步数已按方向加一或减一。
 * @retval ESP_ERR_INVALID_ARG 方向参数不是 +1 或 -1。
 * @retval ESP_ERR_INVALID_STATE 状态指针为空、尚未初始化、无有效通电相位或计数将溢出。
 * @return 其他错误码表示 GPIO 操作失败，此次不增加累计步数。
 * @note 可在中断中调用。Flash 缓存关闭时使用，需要启用
 *       CONFIG_GPIO_CTRL_FUNC_IN_IRAM，并保证电机状态、策略及其数据位于内部 RAM，
 *       策略回调位于 IRAM。
 */
esp_err_t uln2003_step(uln2003_motor_t *motor, int direction);

/**
 * @brief 尝试关闭四路输出并撤销有效通电相位。
 * @param[in,out] motor 已初始化的电机状态。
 * @retval ESP_OK 四路 GPIO 置低操作均成功，撤除电气保持力。
 * @retval ESP_ERR_INVALID_STATE 指针为空或尚未初始化。
 * @return 其他错误码为四路 GPIO 操作中遇到的第一个错误。
 * @note 某路失败时仍尝试关闭其余输出；phase_active 会设为 false，
 *       该软件标记不能证明真实线圈已经断电。成功关闭也不改变相位及累计步数。
 */
esp_err_t uln2003_release(uln2003_motor_t *motor);
