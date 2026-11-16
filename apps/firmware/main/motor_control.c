/** @file motor_control.c
 * @brief 一个硬件定时器监督两轴；运行后的 GPIO 操作仅发生于中断。
 */
#include "motor_control.h"

#include "driver/gptimer.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "uln2003.h"

/** @brief 500 us 调度一拍；速率累加保留余数，不补发中断延迟期间的步数。 */
#define MOTOR_TICK_US 500U
/** @brief 首次建立通电相位后的对齐时间。 */
#define MOTOR_ALIGNMENT_US 100000

_Static_assert(MOTOR_PAN_FULL_STEPS_PER_REV > 0 && MOTOR_TILT_FULL_STEPS_PER_REV > 0,
               "Full steps per revolution must be positive");

/** @brief 两轴共用的驱动策略；初始化注入后固定，速度换算使用同一策略的步数倍率。 */
static const uln2003_drive_strategy_t *const drive_strategy = &uln2003_half_step_strategy;

/** @brief 每轴状态由定时器中断独占。 */
typedef struct {
    uln2003_motor_t motor;
    uint32_t fraction;
    int direction;
    int64_t aligned_at;
} axis_context_t;

static DRAM_ATTR axis_context_t axes[2];
static DRAM_ATTR portMUX_TYPE command_lock = portMUX_INITIALIZER_UNLOCKED;
/** @brief 以下共享字段全部受 command_lock 保护。 */
static DRAM_ATTR int target_rates_milli[2]; ///< 千分之一策略步/秒，保留低速换算精度。
static DRAM_ATTR int64_t deadline_us;
static DRAM_ATTR esp_err_t motion_error;
static DRAM_ATTR serial_heart_state_t heart_state = SERIAL_HEART_WAITING;
static bool initialized;

/** @brief 关闭两轴输出；错误后不再接纳运动，需复位排查。 */
static void IRAM_ATTR latch_fault(esp_err_t error)
{
    motion_error = error;
    heart_state = SERIAL_HEART_FAULT;
    target_rates_milli[0] = target_rates_milli[1] = 0;
    for (size_t axis = 0; axis < 2; ++axis)
        (void)uln2003_release(&axes[axis].motor);
}

/** @brief 在受保护的中断上下文更新一轴；首次通电等待对齐，反转重置计时余数。 */
static esp_err_t IRAM_ATTR tick_axis(axis_context_t *axis, int rate_milli, int64_t now)
{
    const int direction = (rate_milli > 0) - (rate_milli < 0);
    if (direction != axis->direction) {
        axis->fraction = 0;
        axis->direction = direction;
    }
    if (direction == 0)
        return ESP_OK;
    if (!axis->motor.phase_active) {
        const esp_err_t error = uln2003_hold(&axis->motor);
        if (error != ESP_OK)
            return error;
        axis->aligned_at = now + MOTOR_ALIGNMENT_US;
    }
    if (now < axis->aligned_at)
        return ESP_OK;
    const unsigned rate = rate_milli > 0 ? (unsigned)rate_milli : (unsigned)-rate_milli;
    axis->fraction += rate * MOTOR_TICK_US;
    /** 千分之一策略步/秒 × 微秒，累积到 10^9 才输出一个策略步。 */
    if (axis->fraction < 1000000000U)
        return ESP_OK;
    axis->fraction -= 1000000000U;
    return uln2003_step(&axis->motor, direction);
}

/** @brief 超时直接停止换相；不依赖串口主任务是否阻塞，停止保留电气保持力。 */
static bool IRAM_ATTR on_motor_alarm(gptimer_handle_t timer,
                                    const gptimer_alarm_event_data_t *event,
                                    void *context)
{
    (void)timer;
    (void)event;
    (void)context;
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL_ISR(&command_lock);
    if (motion_error == ESP_OK) {
        if ((heart_state == SERIAL_HEART_ACTIVE || heart_state == SERIAL_HEART_ZERO) &&
            now >= deadline_us) {
            target_rates_milli[0] = target_rates_milli[1] = 0;
            heart_state = SERIAL_HEART_TIMEOUT;
        }
        for (size_t axis = 0; axis < 2; ++axis) {
            const esp_err_t error = tick_axis(&axes[axis], target_rates_milli[axis], now);
            if (error != ESP_OK) {
                latch_fault(error);
                break;
            }
        }
    }
    portEXIT_CRITICAL_ISR(&command_lock);
    return false;
}

/** @brief 按所选策略换算为千分之一步/秒，取最近整数，半值远离零。 */
static int angular_speed_to_rate(int32_t speed_mdeg_s, unsigned full_steps_per_rev)
{
    const int64_t numerator = (int64_t)speed_mdeg_s * full_steps_per_rev *
                              drive_strategy->steps_per_full_step;
    return numerator >= 0 ? (int)((numerator + 180) / 360)
                          : -(int)((-numerator + 180) / 360);
}

esp_err_t motor_control_set_velocity(int32_t pan_mdeg_s, int32_t tilt_mdeg_s)
{
    if (pan_mdeg_s < -MOTOR_PAN_MAX_MDEG_S || pan_mdeg_s > MOTOR_PAN_MAX_MDEG_S ||
        tilt_mdeg_s < -MOTOR_TILT_MAX_MDEG_S || tilt_mdeg_s > MOTOR_TILT_MAX_MDEG_S)
        return ESP_ERR_INVALID_ARG;
    /** 换算在进入临界区前完成，中断只做整数速率累加，不进行浮点或 64 位除法。 */
    const int pan_rate = angular_speed_to_rate(pan_mdeg_s, MOTOR_PAN_FULL_STEPS_PER_REV);
    const int tilt_rate = angular_speed_to_rate(tilt_mdeg_s, MOTOR_TILT_FULL_STEPS_PER_REV);
    portENTER_CRITICAL(&command_lock);
    esp_err_t error = motion_error;
    if (!initialized)
        error = ESP_ERR_INVALID_STATE;
    if (error == ESP_OK) {
        /** 保留 T6 实测方向；与最终图像纠偏坐标的对应关系在板端联调核对。 */
        target_rates_milli[0] = -pan_rate;
        target_rates_milli[1] = tilt_rate;
        deadline_us = esp_timer_get_time() + MOTOR_COMMAND_TIMEOUT_US;
        heart_state = pan_mdeg_s != 0 || tilt_mdeg_s != 0
                          ? SERIAL_HEART_ACTIVE : SERIAL_HEART_ZERO;
    }
    portEXIT_CRITICAL(&command_lock);
    return error;
}

serial_heart_state_t motor_control_state(void)
{
    portENTER_CRITICAL(&command_lock);
    const serial_heart_state_t state = initialized && motion_error == ESP_OK
                                          ? heart_state : SERIAL_HEART_FAULT;
    portEXIT_CRITICAL(&command_lock);
    return state;
}

void motor_control_receive_error(void)
{
    portENTER_CRITICAL(&command_lock);
    if (initialized && motion_error == ESP_OK) {
        target_rates_milli[0] = target_rates_milli[1] = 0;
        heart_state = SERIAL_HEART_RX_ERROR;
    }
    portEXIT_CRITICAL(&command_lock);
}

esp_err_t motor_control_init(void)
{
    /** 每次中断最多输出一个策略步，拒绝超过调度能力的步频。 */
    if ((uint64_t)MOTOR_MAX_FULL_STEPS_PER_SECOND * drive_strategy->steps_per_full_step *
        MOTOR_TICK_US > 1000000U)
        return ESP_ERR_INVALID_ARG;

    static const gpio_num_t pins[2][4] = {
        {GPIO_NUM_0, GPIO_NUM_1, GPIO_NUM_3, GPIO_NUM_4},
        {GPIO_NUM_5, GPIO_NUM_6, GPIO_NUM_7, GPIO_NUM_10},
    };
    for (size_t axis = 0; axis < 2; ++axis) {
        const esp_err_t error = uln2003_init(&axes[axis].motor, pins[axis], drive_strategy);
        if (error != ESP_OK) {
            for (size_t previous = 0; previous < axis; ++previous)
                (void)uln2003_release(&axes[previous].motor);
            return error;
        }
    }
    gptimer_handle_t timer = NULL;
    const gptimer_config_t config = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = 1000000,
    };
    esp_err_t error = gptimer_new_timer(&config, &timer);
    if (error != ESP_OK)
        return error;
    const gptimer_event_callbacks_t callbacks = {.on_alarm = on_motor_alarm};
    error = gptimer_register_event_callbacks(timer, &callbacks, NULL);
    const gptimer_alarm_config_t alarm = {
        .alarm_count = MOTOR_TICK_US,
        .reload_count = 0,
        .flags.auto_reload_on_alarm = true,
    };
    if (error == ESP_OK)
        error = gptimer_set_alarm_action(timer, &alarm);
    bool enable_attempted = false;
    if (error == ESP_OK) {
        enable_attempted = true;
        error = gptimer_enable(timer);
    }
    if (error == ESP_OK)
        error = gptimer_start(timer);
    if (error == ESP_OK) {
        initialized = true;
        return ESP_OK;
    }
    /** 初始化时两轴保持输出关闭；上下文静态存储，不引用已退出的任务。 */
    if (!enable_attempted || gptimer_disable(timer) == ESP_OK)
        (void)gptimer_del_timer(timer);
    return error;
}
