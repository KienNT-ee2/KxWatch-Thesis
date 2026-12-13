#include "kx_ui.h"

#include <inttypes.h>
#include <stdbool.h>

#include "board_pins.h"
#include "driver/gpio.h"
#include "esp_event.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kx_board.h"
#include "kx_cst816t.h"
#include "kx_events.h"
#include "kx_protocol.h"
#include "kx_st7789.h"
#include "kx_time.h"

static const char *TAG = "kx_ui";

static TaskHandle_t s_ui_task = NULL;
static volatile kx_fsm_state_t s_ui_state = KX_STATE_ACTIVE_UI;
static volatile bool s_peek_active = false;
static volatile uint16_t s_last_hr_x10 = KX_INVALID_U16;
static volatile uint16_t s_last_spo2_x10 = KX_INVALID_U16;
static volatile int16_t  s_last_temp_x100 = KX_INVALID_I16;

static void notify_ui(void) {
    if (s_ui_task != NULL) {
        xTaskNotifyGive(s_ui_task);
    }
}

static void on_ui_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    (void)base;
    switch (id) {
    case KX_EVT_STATE_CHANGED:
        if (data != NULL) {
            const kx_state_change_evt_t *e = (const kx_state_change_evt_t *)data;
            s_ui_state = e->new_state;
            if (s_ui_state != KX_STATE_SLEEP_MONITORING) {
                s_peek_active = false;
            }
            notify_ui();
        }
        break;
    case KX_EVT_PEEK_START:
        s_peek_active = true;
        notify_ui();
        break;
    case KX_EVT_PEEK_END:
        s_peek_active = false;
        notify_ui();
        break;
    case KX_EVT_EPOCH_READY:
        if (data != NULL) {
            const kx_epoch_record_t *r = (const kx_epoch_record_t *)data;
            s_last_hr_x10 = r->hr_mean_x10;
            s_last_spo2_x10 = r->spo2_mean_x10;
            s_last_temp_x100 = r->temp_c_x100;
            if (s_ui_state == KX_STATE_ACTIVE_UI || s_peek_active) {
                notify_ui();
            }
        }
        break;
    default:
        break;
    }
}

static void enter_display_sleep(bool *display_asleep) {
    if (*display_asleep) return;
#if CONFIG_KX_MOCK_MODE
    ESP_LOGI(TAG, "[UI Core %d] Display SLEEP (BL=0%%, ST7789 SLPIN, CST816T Sleep) -> blocking portMAX_DELAY (Tickless-Safe)",
             xPortGetCoreID());
#else
    kx_st7789_set_sleep(true);
    kx_cst816t_enter_sleep();
    gpio_intr_disable(KX_PIN_TP_INT);
#endif
    *display_asleep = true;
}

static void wake_display(bool *display_asleep, uint8_t backlight_pct, const char *screen_name) {
#if CONFIG_KX_MOCK_MODE
    ESP_LOGI(TAG, "[UI Core %d] Screen=%s | BL=%u%% | UTC=%" PRIu32 " | HR=%.1f | SpO2=%.1f%% | T=%.2fC",
             xPortGetCoreID(), screen_name, (unsigned)backlight_pct, kx_time_now_utc(),
             (s_last_hr_x10 != KX_INVALID_U16) ? (s_last_hr_x10 / 10.0f) : 0.0f,
             (s_last_spo2_x10 != KX_INVALID_U16) ? (s_last_spo2_x10 / 10.0f) : 0.0f,
             (s_last_temp_x100 != KX_INVALID_I16) ? (s_last_temp_x100 / 100.0f) : 0.0f);
#else
    if (*display_asleep) {
        kx_st7789_set_sleep(false);
        board_tp_reset();
        gpio_intr_enable(KX_PIN_TP_INT);
    }
    kx_st7789_set_backlight(backlight_pct);
    (void)screen_name;
    /* Hook for LVGL screen switch + lv_timer_handler() in ACTIVE_UI */
#endif
    *display_asleep = false;
}

static void ui_task(void *arg) {
    (void)arg;
    ESP_LOGI(TAG, "ui_task running on Core %d (Prio %u) | Single-Owner SPI2 + I2C1",
             xPortGetCoreID(), (unsigned)uxTaskPriorityGet(NULL));

#if !CONFIG_KX_MOCK_MODE
    kx_st7789_init();
    kx_cst816t_init(kx_board_i2c1_get_bus());
    kx_st7789_set_backlight(50);
#endif

    bool display_asleep = false;
    kx_fsm_state_t prev_state = (kx_fsm_state_t)-1;
    bool prev_peek = false;

    while (1) {
        kx_fsm_state_t st = s_ui_state;
        bool peek = s_peek_active;

        if (st == KX_STATE_SLEEP_MONITORING && !peek) {
            enter_display_sleep(&display_asleep);
            prev_state = st;
            prev_peek = peek;
            /* CRITICAL INVARIANT: block portMAX_DELAY when sleeping — ZERO polling! */
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }

        if (st == KX_STATE_OFF_WRIST_DEEP_SLEEP) {
            enter_display_sleep(&display_asleep);
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }

        if (st != prev_state || peek != prev_peek) {
            if (st == KX_STATE_SLEEP_MONITORING && peek) {
                wake_display(&display_asleep, 15, "PEEK_5S_SLEEP");
            } else if (st == KX_STATE_SYNC_BATCH) {
                wake_display(&display_asleep, 40, "SYNCING_KXB");
            } else if (st == KX_STATE_ALERT_SOS) {
                wake_display(&display_asleep, 100, "ALERT_SOS");
            } else {
                wake_display(&display_asleep, 50, "WATCHFACE_ACTIVE");
            }
            prev_state = st;
            prev_peek = peek;
        }

        /* In ACTIVE_UI: wait for touch/event notifications (or LVGL tick in real HW mode) */
#if CONFIG_KX_MOCK_MODE
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
#else
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(33)); /* ~30 FPS LVGL refresh while screen ON */
#endif
    }
}

esp_err_t kx_ui_init(void) {
    esp_event_loop_handle_t loop = kx_events_get_loop();
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_STATE_CHANGED, on_ui_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_PEEK_START, on_ui_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_PEEK_END, on_ui_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_EPOCH_READY, on_ui_event, NULL);
    return ESP_OK;
}

esp_err_t kx_ui_start(void) {
    /* Core 1, Priority 3, Stack 8 KB (per docs/05_firmware_architecture.md) */
    BaseType_t ok = xTaskCreatePinnedToCore(ui_task, "ui_task", 8192, NULL, 3, &s_ui_task, 1);
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}
