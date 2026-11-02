/**
 * @file main.c
 * @brief 使用硬件定时器驱动单轴电机持续双相全步转动。
 */
#include <inttypes.h>

#include "driver/gptimer.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "uln2003.h"

/** @brief 应用日志标签。 */
static const char *TAG = "firmware";

/** @brief 相邻全步的间隔，单位为微秒；定时器每微秒计数一次。 */
#define MOTOR_STEP_INTERVAL_US 1500U

/** @brief 按逻辑相位 A、B、C、D 排列的单轴 GPIO。 */
static const gpio_num_t motor_inputs[4] = {
    GPIO_NUM_4, GPIO_NUM_5, GPIO_NUM_6, GPIO_NUM_7,
};

/** @brief 定时器中断使用的电机状态及错误通知接收者。 */
typedef struct {
    uln2003_motor_t motor; ///< 单轴换相及累计步数状态。
    TaskHandle_t owner_task; ///< 接收换相错误通知的主任务句柄。
} motor_context_t;

/**
 * @brief 整个定时器生命周期内保持有效的中断上下文。
 * @note 放在内部数据内存，主任务等待错误时仍供定时器中断访问。
 */
static DRAM_ATTR motor_context_t motor_context;

/**
 * @brief 在每次定时器报警时输出一个正向全步。
 * @param[in] timer 触发报警的定时器，发生换相错误时尝试停止它。
 * @param[in] event_data 本次报警信息，当前未使用。
 * @param[in,out] user_context 指向内部 RAM 中的 motor_context_t 对象。
 * @return 错误通知唤醒更高优先级任务时返回 true，否则返回 false。
 * @note 运行于中断上下文。错误日志和定时器资源释放由主任务处理。
 */
static bool IRAM_ATTR on_motor_alarm(gptimer_handle_t timer,
                                    const gptimer_alarm_event_data_t *event_data,
                                    void *user_context)
{
    (void)event_data;
    motor_context_t *context = user_context;
    const esp_err_t error = uln2003_step(&context->motor, 1);
    if (error == ESP_OK)
        return false;

    /** 出错时先尝试停止换相并关闭输出，再通知主任务记录错误。 */
    (void)gptimer_stop(timer);
    (void)uln2003_release(&context->motor);
    BaseType_t task_woken = pdFALSE;
    (void)xTaskNotifyFromISR(context->owner_task, (uint32_t)error,
                            eSetValueWithOverwrite, &task_woken);
    return task_woken == pdTRUE;
}

/**
 * @brief 初始化单轴电机和定时器，启动持续转动并等待错误通知。
 * @details 初始通电后等待约 100 ms 完成对齐，再启动硬件定时换相。
 *          主任务等待期间由中断驱动电机；出错后关闭输出并清理定时器。
 */
void app_main(void)
{
    ESP_LOGI(TAG, "firmware started; target=%s", CONFIG_IDF_TARGET);

    gptimer_handle_t timer = NULL;
    bool timer_enable_attempted = false;
    esp_err_t stop_error = ESP_OK;
    esp_err_t disable_error = ESP_OK;
    esp_err_t delete_error = ESP_OK;
    motor_context.owner_task = xTaskGetCurrentTaskHandle();
    esp_err_t error = uln2003_init(&motor_context.motor, motor_inputs);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Motor GPIO initialization failed: %s", esp_err_to_name(error));
        return;
    }

    const gptimer_config_t timer_config = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = 1000000, ///< 计数频率为 1 MHz，每次计数对应 1 微秒。
    };
    error = gptimer_new_timer(&timer_config, &timer);
    if (error != ESP_OK)
        goto stop_motor;

    const gptimer_event_callbacks_t callbacks = {
        .on_alarm = on_motor_alarm,
    };
    error = gptimer_register_event_callbacks(timer, &callbacks, &motor_context);
    if (error != ESP_OK)
        goto stop_motor;

    const gptimer_alarm_config_t alarm_config = {
        .alarm_count = MOTOR_STEP_INTERVAL_US,
        .reload_count = 0,
        /** 报警时由硬件重载计数，下一计数周期不等待回调执行完毕。 */
        .flags.auto_reload_on_alarm = true,
    };
    error = gptimer_set_alarm_action(timer, &alarm_config);
    if (error != ESP_OK)
        goto stop_motor;
    /**
     * IDF 可能先切换到已启用状态，再在中断配置阶段返回错误。
     * 因此启用过程部分完成时，清理路径也要尝试关闭定时器。
     */
    timer_enable_attempted = true;
    error = gptimer_enable(timer);
    if (error != ESP_OK)
        goto stop_motor;

    error = uln2003_hold(&motor_context.motor);
    if (error != ESP_OK)
        goto stop_motor;
    /** 此处仅进行一次性初始对齐等待，运行中的换相周期由 GPTimer 决定。 */
    const TickType_t alignment_ticks = pdMS_TO_TICKS(100);
    vTaskDelay(alignment_ticks > 0 ? alignment_ticks : 1);

    ESP_LOGI(TAG, "Continuous rotation: mode=two-phase full-step, phase GPIOs=%d,%d,%d,%d, direction=+1, GPTimer interval=%" PRIu32 " us",
             motor_inputs[0], motor_inputs[1], motor_inputs[2], motor_inputs[3],
             (uint32_t)MOTOR_STEP_INTERVAL_US);
    error = gptimer_start(timer);
    if (error != ESP_OK)
        goto stop_motor;

    /** 运动由中断执行，主任务仅等待错误通知。 */
    uint32_t motion_error = 0;
    (void)xTaskNotifyWait(0, UINT32_MAX, &motion_error, portMAX_DELAY);
    error = (esp_err_t)motion_error;

stop_motor:
    if (timer_enable_attempted) {
        stop_error = gptimer_stop(timer);
        disable_error = gptimer_disable(timer);
    }
    const esp_err_t release_error = uln2003_release(&motor_context.motor);
    if (timer != NULL && disable_error == ESP_OK)
        delete_error = gptimer_del_timer(timer);
    ESP_LOGE(TAG, "Motor stopped after error: operation=%s, release=%s",
             esp_err_to_name(error), esp_err_to_name(release_error));
    if (stop_error != ESP_OK || disable_error != ESP_OK || delete_error != ESP_OK)
        ESP_LOGE(TAG, "Timer cleanup: stop=%s, disable=%s, delete=%s",
                 esp_err_to_name(stop_error), esp_err_to_name(disable_error),
                 esp_err_to_name(delete_error));
    /** 中断可能仍可执行时，保留其错误通知接收任务，避免引用已失效的任务。 */
    if (disable_error != ESP_OK)
        for (;;) {
            (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        }
}
