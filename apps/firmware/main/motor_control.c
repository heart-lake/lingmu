/** @file motor_control.c
 * @brief 一个硬件定时器监督两轴；运行后的 GPIO 操作仅发生于中断。
 */
#include "motor_control.h"

#include "driver/gptimer.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "text_command.h"
#include "uln2003.h"

/** @brief 500 us 调度一拍；速率累加保留余数，不补发中断延迟期间的步数。 */
#define MOTOR_TICK_US 500U
/** @brief 首次建立通电相位后的对齐时间。 */
#define MOTOR_ALIGNMENT_US 100000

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
static DRAM_ATTR int target_speeds[2];
static DRAM_ATTR int64_t deadline_us;
static DRAM_ATTR esp_err_t motion_error;
static bool initialized;

/** @brief 关闭两轴输出；错误后不再接纳运动，需复位排查。 */
static void IRAM_ATTR latch_fault(esp_err_t error)
{
    motion_error = error;
    target_speeds[0] = target_speeds[1] = 0;
    for (size_t axis = 0; axis < 2; ++axis)
        (void)uln2003_release(&axes[axis].motor);
}

/** @brief 在受保护的中断上下文更新一轴；首次通电等待对齐，反转重置计时余数。 */
static esp_err_t IRAM_ATTR tick_axis(axis_context_t *axis, int speed, int64_t now)
{
    const int direction = (speed > 0) - (speed < 0);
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
    const unsigned rate = speed > 0 ? (unsigned)speed : (unsigned)-speed;
    axis->fraction += rate * MOTOR_TICK_US;
    if (axis->fraction < 1000000U)
        return ESP_OK;
    axis->fraction -= 1000000U;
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
        if (now >= deadline_us)
            target_speeds[0] = target_speeds[1] = 0;
        for (size_t axis = 0; axis < 2; ++axis) {
            const esp_err_t error = tick_axis(&axes[axis], target_speeds[axis], now);
            if (error != ESP_OK) {
                latch_fault(error);
                break;
            }
        }
    }
    portEXIT_CRITICAL_ISR(&command_lock);
    return false;
}

esp_err_t motor_control_set_velocity(int pan, int tilt)
{
    if (pan < -TEST_MAX_STEPS_PER_SECOND || pan > TEST_MAX_STEPS_PER_SECOND ||
        tilt < -TEST_MAX_STEPS_PER_SECOND || tilt > TEST_MAX_STEPS_PER_SECOND)
        return ESP_ERR_INVALID_ARG;
    portENTER_CRITICAL(&command_lock);
    esp_err_t error = motion_error;
    if (!initialized)
        error = ESP_ERR_INVALID_STATE;
    if (error == ESP_OK) {
        /** 水平轴按当前接线反转相序，使文本测试正值顺时针、负值逆时针。 */
        target_speeds[0] = -pan;
        target_speeds[1] = tilt;
        deadline_us = esp_timer_get_time() + MOTOR_COMMAND_TIMEOUT_US;
    }
    portEXIT_CRITICAL(&command_lock);
    return error;
}

esp_err_t motor_control_init(void)
{
    static const gpio_num_t pins[2][4] = {
        {GPIO_NUM_0, GPIO_NUM_1, GPIO_NUM_3, GPIO_NUM_4},
        {GPIO_NUM_5, GPIO_NUM_6, GPIO_NUM_7, GPIO_NUM_10},
    };
    for (size_t axis = 0; axis < 2; ++axis) {
        const esp_err_t error = uln2003_init(&axes[axis].motor, pins[axis]);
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
