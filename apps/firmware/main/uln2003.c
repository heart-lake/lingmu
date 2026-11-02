/**
 * @file uln2003.c
 * @brief ULN2003 双相全步换相、输出关闭和软件步数记录。
 */
#include "uln2003.h"

#include <limits.h>
#include <stddef.h>

#include "esp_attr.h"

/**
 * @brief 双相全步相位表，低四位依次控制 A、B、C、D 四相。
 * @details 正序为 AB → BC → CD → DA，每拍给相邻两组线圈通电，逆序用于反转。
 *          相位表放在内部数据内存，供 Flash 缓存关闭期间的中断访问。
 * @see https://www.ti.com/lit/an/slva767a/slva767a.pdf 第 4.2 节。
 */
static const DRAM_ATTR uint8_t full_step_phases[4] = {
    0x3, 0x6, 0xc, 0x9,
};

/**
 * @brief 尝试将所有输出置低，并清除通电相位标记。
 * @param[in,out] motor 已保存有效 GPIO 编号的电机状态。
 * @return 全部成功时返回 ESP_OK，否则返回第一个 GPIO 错误码。
 * @note 即使某路 GPIO 操作失败，也会继续尝试其余输出。
 */
static esp_err_t IRAM_ATTR outputs_off(uln2003_motor_t *motor)
{
    esp_err_t first_error = ESP_OK;
    for (size_t index = 0; index < 4; ++index) {
        const esp_err_t error = gpio_set_level(motor->inputs[index], 0);
        if (first_error == ESP_OK && error != ESP_OK)
            first_error = error;
    }
    motor->phase_active = false;
    return first_error;
}

/**
 * @brief 按位掩码输出一拍通电组合，成功后标记通电相位有效。
 * @param[in,out] motor 已保存有效 GPIO 编号的电机状态。
 * @param[in] mask 低四位依次表示 A、B、C、D 相的通断。
 * @return 成功返回 ESP_OK，失败返回 GPIO 错误码并尝试关闭所有输出。
 */
static esp_err_t IRAM_ATTR apply_phase(uln2003_motor_t *motor, uint8_t mask)
{
    /** 先关闭本拍不需要的线圈，再开启需要的线圈，避免过渡时出现三相同时开启。 */
    for (unsigned level = 0; level <= 1; ++level) {
        for (size_t index = 0; index < 4; ++index) {
            if (((mask >> index) & 1u) != level)
                continue;
            const esp_err_t error = gpio_set_level(motor->inputs[index], level);
            if (error != ESP_OK) {
                (void)outputs_off(motor);
                return error;
            }
        }
    }
    motor->phase_active = true;
    return ESP_OK;
}

esp_err_t uln2003_init(uln2003_motor_t *motor, const gpio_num_t inputs[4])
{
    if (motor == NULL || inputs == NULL)
        return ESP_ERR_INVALID_ARG;
    if (motor->initialized)
        return ESP_ERR_INVALID_STATE;

    uint64_t pin_mask = 0;
    for (size_t index = 0; index < 4; ++index) {
        if (!GPIO_IS_VALID_OUTPUT_GPIO(inputs[index]))
            return ESP_ERR_INVALID_ARG;
        const uint64_t bit = UINT64_C(1) << inputs[index];
        if ((pin_mask & bit) != 0)
            return ESP_ERR_INVALID_ARG;
        pin_mask |= bit;
    }

    const uln2003_motor_t configured = {
        .inputs = {inputs[0], inputs[1], inputs[2], inputs[3]},
    };
    *motor = configured;
    /** 先将输出寄存器预置为低电平，再启用 GPIO 输出。 */
    esp_err_t error = outputs_off(motor);
    if (error != ESP_OK)
        return error;
    const gpio_config_t config = {
        .pin_bit_mask = pin_mask,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    error = gpio_config(&config);
    if (error == ESP_OK)
        motor->initialized = true;
    return error;
}

esp_err_t IRAM_ATTR uln2003_hold(uln2003_motor_t *motor)
{
    if (motor == NULL || !motor->initialized)
        return ESP_ERR_INVALID_STATE;
    return apply_phase(motor, full_step_phases[motor->phase]);
}

esp_err_t IRAM_ATTR uln2003_step(uln2003_motor_t *motor, int direction)
{
    if (direction != 1 && direction != -1)
        return ESP_ERR_INVALID_ARG;
    if (motor == NULL || !motor->initialized || !motor->phase_active)
        return ESP_ERR_INVALID_STATE;
    if ((direction > 0 && motor->commanded_full_steps == INT64_MAX) ||
        (direction < 0 && motor->commanded_full_steps == INT64_MIN))
        return ESP_ERR_INVALID_STATE;

    const uint8_t next_phase = (uint8_t)((motor->phase + direction + 4) % 4);
    const esp_err_t error = apply_phase(motor, full_step_phases[next_phase]);
    if (error == ESP_OK) {
        motor->phase = next_phase;
        motor->commanded_full_steps += direction;
    }
    return error;
}

esp_err_t IRAM_ATTR uln2003_release(uln2003_motor_t *motor)
{
    if (motor == NULL || !motor->initialized)
        return ESP_ERR_INVALID_STATE;
    return outputs_off(motor);
}
