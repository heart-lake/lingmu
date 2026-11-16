/**
 * @file uln2003_half_step.c
 * @brief 单、双相交替的半步换相策略。
 */
#include "uln2003_drive_strategy.h"

#include "esp_attr.h"

/**
 * @brief AB → B → BC → C → CD → D → DA → A，保留全步策略的初始相位及方向。
 * @see https://www.ti.com/lit/an/slva767a/slva767a.pdf 第 4.3 节。
 */
static const DRAM_ATTR uint8_t half_step_phases[8] = {
    0x3, 0x2, 0x6, 0x4, 0xc, 0x8, 0x9, 0x1,
};

/** @brief 在八拍相序中沿指定方向循环前进一步。 */
static uint8_t IRAM_ATTR next_phase(uint8_t phase, int direction)
{
    return (uint8_t)((phase + direction + 8) % 8);
}

/** @brief 获取当前半步相位的单相或双相通电组合。 */
static uint8_t IRAM_ATTR phase_mask(uint8_t phase)
{
    return half_step_phases[phase];
}

const DRAM_ATTR uln2003_drive_strategy_t uln2003_half_step_strategy = {
    .next_phase = next_phase,
    .phase_mask = phase_mask,
    .steps_per_full_step = 2,
};
