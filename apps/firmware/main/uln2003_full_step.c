/**
 * @file uln2003_full_step.c
 * @brief 双相全步换相策略。
 */
#include "uln2003_drive_strategy.h"

#include "esp_attr.h"

/**
 * @brief AB → BC → CD → DA，每拍给相邻两组线圈通电，逆序用于反转。
 * @see https://www.ti.com/lit/an/slva767a/slva767a.pdf 第 4.2 节。
 */
static const DRAM_ATTR uint8_t full_step_phases[4] = {
    0x3, 0x6, 0xc, 0x9,
};

/** @brief 在四拍相序中沿指定方向循环前进一步。 */
static uint8_t IRAM_ATTR next_phase(uint8_t phase, int direction)
{
    return (uint8_t)((phase + direction + 4) % 4);
}

/** @brief 获取当前全步相位的双相通电组合。 */
static uint8_t IRAM_ATTR phase_mask(uint8_t phase)
{
    return full_step_phases[phase];
}

const DRAM_ATTR uln2003_drive_strategy_t uln2003_full_step_strategy = {
    .next_phase = next_phase,
    .phase_mask = phase_mask,
    .steps_per_full_step = 1,
};
