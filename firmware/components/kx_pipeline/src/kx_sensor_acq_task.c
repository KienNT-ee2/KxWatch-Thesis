#include "kx_pipeline.h"

#include <inttypes.h>
#include <limits.h>

#include "board_pins.h"
#include "driver/gpio.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "kx_board.h"
#include "kx_events.h"
#include "kx_lis2dw12.h"
#include "kx_max30102.h"
#include "kx_mock_source.h"
#include "kx_tmp117.h"

static const char *TAG = "kx_acq";

#define NOTIFY_BIT_PPG          (1UL << 0)
#define NOTIFY_BIT_ACC          (1UL << 1)
#define NOTIFY_BIT_TEMP_TRIG    (1UL << 2)
#define NOTIFY_BIT_TEMP_READ    (1UL << 3)
#define NOTIFY_BIT_MODE_SLEEP   (1UL << 4)
#define NOTIFY_BIT_MODE_ACTIVE  (1UL << 5)
#define NOTIFY_BIT_MODE_DEEP    (1UL << 6)

static TaskHandle_t s_acq_task = NULL;
static QueueHandle_t s_sensor_queue = NULL;
static esp_pm_lock_handle_t s_apb_lock = NULL;

#if CONFIG_KX_MOCK_MODE
static esp_timer_handle_t s_mock_tick_timer = NULL;
static uint32_t s_mock_halfsec_ticks = 0;

static void mock_tick_cb(void *arg) {
    (void)arg;
    if (s_acq_task == NULL) return;
    s_mock_halfsec_ticks++;
    uint32_t bits = NOTIFY_BIT_PPG; /* 50 Hz FIFO watermark=25 -> every 0.5 s */
    if ((s_mock_halfsec_ticks % 2U) == 0U) {
        bits |= NOTIFY_BIT_ACC;     /* 25 Hz FIFO watermark=25 -> every 1.0 s */
    }
    xTaskNotify(s_acq_task, bits, eSetBits);
}
#else
static bool s_hw_sensors_ready = false;

static void IRAM_ATTR ppg_isr_handler(void *arg) {
    (void)arg;
    BaseType_t hp_woken = pdFALSE;
    if (s_acq_task) {
        xTaskNotifyFromISR(s_acq_task, NOTIFY_BIT_PPG, eSetBits, &hp_woken);
    }
    if (hp_woken == pdTRUE) portYIELD_FROM_ISR();
}

static void IRAM_ATTR acc_isr_handler(void *arg) {
    (void)arg;
    BaseType_t hp_woken = pdFALSE;
    if (s_acq_task) {
        xTaskNotifyFromISR(s_acq_task, NOTIFY_BIT_ACC, eSetBits, &hp_woken);
    }
    if (hp_woken == pdTRUE) portYIELD_FROM_ISR();
}

static void IRAM_ATTR temp_isr_handler(void *arg) {
    (void)arg;
    BaseType_t hp_woken = pdFALSE;
    if (s_acq_task) {
        xTaskNotifyFromISR(s_acq_task, NOTIFY_BIT_TEMP_READ, eSetBits, &hp_woken);
    }
    if (hp_woken == pdTRUE) portYIELD_FROM_ISR();
}

static void init_hw_sensors_single_owner(void) {
    i2c_master_bus_handle_t bus = kx_board_i2c0_get_bus();
    if (bus == NULL) {
        ESP_LOGE(TAG, "I2C0 bus handle is NULL");
        return;
    }

    esp_err_t e1 = kx_lis2dw12_init(bus);
    esp_err_t e2 = kx_max30102_init(bus);
    esp_err_t e3 = kx_tmp117_init(bus);

    ESP_LOGI(TAG, "I2C0 sensors init: LIS2DW12=%s, MAX30102=%s, TMP117=%s",
             esp_err_to_name(e1), esp_err_to_name(e2), esp_err_to_name(e3));

    if (e1 == ESP_OK) kx_lis2dw12_config_sleep_fifo(25);
    if (e2 == ESP_OK) kx_max30102_config_sleep_fifo(0x1F, 0x1F);

    /* Configure GPIO6 (PPG_INT), GPIO7 (ACC_INT1), GPIO15 (TEMP_ALERT) interrupts */
    gpio_config_t int_low = {
        .pin_bit_mask = (1ULL << KX_PIN_PPG_INT) | (1ULL << KX_PIN_TEMP_ALERT),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    gpio_config(&int_low);

    gpio_config_t int_high = {
        .pin_bit_mask = (1ULL << KX_PIN_ACC_INT1),
        .mode = GPIO_MODE_INPUT,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_POSEDGE,
    };
    gpio_config(&int_high);

    gpio_install_isr_service(0);
    gpio_isr_handler_add(KX_PIN_PPG_INT, ppg_isr_handler, NULL);
    gpio_isr_handler_add(KX_PIN_ACC_INT1, acc_isr_handler, NULL);
    gpio_isr_handler_add(KX_PIN_TEMP_ALERT, temp_isr_handler, NULL);
    s_hw_sensors_ready = true;
}
#endif

QueueHandle_t kx_pipeline_get_sensor_queue(void) {
    return s_sensor_queue;
}

void kx_pipeline_request_temp_trigger(void) {
    if (s_acq_task != NULL) {
        xTaskNotify(s_acq_task, NOTIFY_BIT_TEMP_TRIG, eSetBits);
    }
}

void kx_pipeline_request_temp_read(void) {
    if (s_acq_task != NULL) {
        xTaskNotify(s_acq_task, NOTIFY_BIT_TEMP_READ, eSetBits);
    }
}

static void on_state_changed(void *handler_arg, esp_event_base_t base,
                             int32_t id, void *event_data) {
    (void)handler_arg;
    (void)base;
    (void)id;
    if (s_acq_task == NULL || event_data == NULL) return;
    const kx_state_change_evt_t *evt = (const kx_state_change_evt_t *)event_data;
    if (evt->new_state == KX_STATE_SLEEP_MONITORING) {
        xTaskNotify(s_acq_task, NOTIFY_BIT_MODE_SLEEP, eSetBits);
    } else if (evt->new_state == KX_STATE_OFF_WRIST_DEEP_SLEEP) {
        xTaskNotify(s_acq_task, NOTIFY_BIT_MODE_DEEP, eSetBits);
    } else if (evt->new_state == KX_STATE_ACTIVE_UI) {
        xTaskNotify(s_acq_task, NOTIFY_BIT_MODE_ACTIVE, eSetBits);
    }
}

static void sensor_acq_task(void *arg) {
    (void)arg;
    ESP_LOGI(TAG, "sensor_acq_task running on Core %d (Prio %u) | Mode=%s",
             xPortGetCoreID(), (unsigned)uxTaskPriorityGet(NULL),
#if CONFIG_KX_MOCK_MODE
             "MOCK_SOURCE"
#else
             "I2C_NUM_0_HW"
#endif
    );

#if CONFIG_KX_MOCK_MODE
    kx_mock_source_init();
    esp_timer_create_args_t t_args = {.callback = mock_tick_cb, .name = "kx_mock_500ms"};
    esp_timer_create(&t_args, &s_mock_tick_timer);
    esp_timer_start_periodic(s_mock_tick_timer, 500000LL); /* 0.5 s FIFO cadence */
#else
    init_hw_sensors_single_owner();
#endif

    kx_sensor_batch_t batch;
    uint32_t bits = 0;

    while (1) {
        /* Strictly Tickless-Safe: blocks indefinitely until hardware ISR or mock timer fires */
        if (xTaskNotifyWait(0, ULONG_MAX, &bits, portMAX_DELAY) != pdTRUE) {
            continue;
        }

#if CONFIG_PM_ENABLE
        if (s_apb_lock != NULL) esp_pm_lock_acquire(s_apb_lock);
#endif

        if (bits & NOTIFY_BIT_MODE_SLEEP) {
#if CONFIG_KX_MOCK_MODE
            kx_mock_source_reset_session();
#else
            if (s_hw_sensors_ready) {
                kx_lis2dw12_config_sleep_fifo(25);
                kx_max30102_config_sleep_fifo(0x1F, 0x1F);
                kx_tmp117_shutdown();
            }
#endif
        }

        if (bits & NOTIFY_BIT_MODE_DEEP) {
#if !CONFIG_KX_MOCK_MODE
            if (s_hw_sensors_ready) {
                kx_max30102_set_shutdown(true);
                kx_tmp117_shutdown();
                kx_lis2dw12_config_wake_on_motion(3);
            }
#endif
        }

        if (bits & NOTIFY_BIT_PPG) {
#if CONFIG_KX_MOCK_MODE
            if (kx_mock_source_read_ppg_batch(&batch, 25) == ESP_OK) {
                xQueueSend(s_sensor_queue, &batch, 0);
            }
#else
            if (s_hw_sensors_ready) {
                batch.type = KX_BATCH_PPG;
                batch.timestamp_us = esp_timer_get_time();
                esp_err_t err = kx_max30102_read_fifo(batch.data.ppg, KX_MAX_BATCH_SAMPLES, &batch.count);
                if (err != ESP_OK) {
                    ESP_LOGW(TAG, "MAX30102 read error (%s) -> recovering I2C0", esp_err_to_name(err));
                    kx_board_i2c0_recover();
                } else if (batch.count > 0) {
                    xQueueSend(s_sensor_queue, &batch, 0);
                }
            }
#endif
        }

        if (bits & NOTIFY_BIT_ACC) {
#if CONFIG_KX_MOCK_MODE
            if (kx_mock_source_read_acc_batch(&batch, 25) == ESP_OK) {
                xQueueSend(s_sensor_queue, &batch, 0);
            }
#else
            if (s_hw_sensors_ready) {
                batch.type = KX_BATCH_ACC;
                batch.timestamp_us = esp_timer_get_time();
                esp_err_t err = kx_lis2dw12_read_fifo(batch.data.acc, KX_MAX_BATCH_SAMPLES, &batch.count);
                if (err != ESP_OK) {
                    ESP_LOGW(TAG, "LIS2DW12 read error (%s) -> recovering I2C0", esp_err_to_name(err));
                    kx_board_i2c0_recover();
                } else if (batch.count > 0) {
                    xQueueSend(s_sensor_queue, &batch, 0);
                }
            }
#endif
        }

        if (bits & NOTIFY_BIT_TEMP_TRIG) {
#if !CONFIG_KX_MOCK_MODE
            if (s_hw_sensors_ready) {
                if (kx_tmp117_trigger_oneshot() != ESP_OK) {
                    kx_board_i2c0_recover();
                }
            }
#endif
        }

        if (bits & NOTIFY_BIT_TEMP_READ) {
#if CONFIG_KX_MOCK_MODE
            if (kx_mock_source_read_temp_batch(&batch) == ESP_OK) {
                xQueueSend(s_sensor_queue, &batch, 0);
            }
#else
            if (s_hw_sensors_ready) {
                float tc = 0.0f;
                if (kx_tmp117_read_temp_c(&tc) == ESP_OK) {
                    batch.type = KX_BATCH_TEMP;
                    batch.timestamp_us = esp_timer_get_time();
                    batch.count = 1;
                    batch.data.temp_c = tc;
                    xQueueSend(s_sensor_queue, &batch, 0);
                } else {
                    kx_board_i2c0_recover();
                }
            }
#endif
        }

#if CONFIG_PM_ENABLE
        if (s_apb_lock != NULL) esp_pm_lock_release(s_apb_lock);
#endif
    }
}

/* Declared in kx_dsp_epoch_task.c */
extern esp_err_t kx_dsp_epoch_task_init(void);
extern esp_err_t kx_dsp_epoch_task_start(void);

esp_err_t kx_pipeline_init(void) {
    /* Sensor queue in internal RAM (8 slots * ~272 B ~= 2.2 KB) */
    s_sensor_queue = xQueueCreate(12, sizeof(kx_sensor_batch_t));
    if (s_sensor_queue == NULL) return ESP_ERR_NO_MEM;

#if CONFIG_PM_ENABLE
    esp_pm_lock_create(ESP_PM_APB_FREQ_MAX, 0, "kx_acq_i2c0", &s_apb_lock);
#endif

    esp_event_handler_register_with(kx_events_get_loop(), KX_EVENTS, KX_EVT_STATE_CHANGED,
                                    on_state_changed, NULL);
    return kx_dsp_epoch_task_init();
}

esp_err_t kx_pipeline_start(void) {
    /* Core 0, Priority 7 (highest), Stack 4 KB (per docs/05_firmware_architecture.md) */
    BaseType_t ok = xTaskCreatePinnedToCore(sensor_acq_task, "sensor_acq_task", 4096, NULL, 7, &s_acq_task, 0);
    if (ok != pdPASS) return ESP_ERR_NO_MEM;
    return kx_dsp_epoch_task_start();
}
