/**
 * @file uln2003_drive_strategy.h
 * @brief ULN2003 换相策略接口；驱动通过函数指针委派相序与通电组合计算。
 */
#pragma once

#include <stdint.h>

/**
 * @brief 无状态的换相策略，初始化时注入，每个电机独立保存相位。
 * @note 策略在电机使用期间必须保持有效且不可修改；初始相位下标为零。
 *       中断在 Flash 缓存关闭时调用，策略对象和所引用的数据须位于内部 RAM，
 *       回调函数须位于 IRAM。
 */
typedef struct {
    /** @brief 返回相邻相位下标；phase 为本策略的有效下标，direction 只接受 +1 或 -1。 */
    uint8_t (*next_phase)(uint8_t phase, int direction);
    /** @brief 返回有效相位下标的通电组合，低四位依次表示 A、B、C、D。 */
    uint8_t (*phase_mask)(uint8_t phase);
    uint8_t steps_per_full_step; ///< 一个双相全步对应的策略步数，必须大于零。
} uln2003_drive_strategy_t;

/** @brief 双相全步策略：AB → BC → CD → DA，每步对应一个全步。 */
extern const uln2003_drive_strategy_t uln2003_full_step_strategy;

/** @brief 半步策略：AB → B → BC → C → CD → D → DA → A，两步对应一个全步。 */
extern const uln2003_drive_strategy_t uln2003_half_step_strategy;
