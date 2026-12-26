#include "kx_ui.h"

#include <inttypes.h>
#include <stdbool.h>
#include <string.h>

#include "board_pins.h"
#include "driver/gpio.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kx_board.h"
#include "kx_cst816t.h"
#include "kx_events.h"
#include "kx_net_config.h"
#include "kx_pipeline.h"
#include "kx_protocol.h"
#include "kx_st7789.h"
#include "kx_sys_fsm.h"
#include "kx_time.h"
#include "kx_ui_port.h"
#include "kx_ui_screens.h"

#if !CONFIG_KX_MOCK_MODE
#include "lvgl.h"
#endif

static const char *TAG = "kx_ui";

#ifndef CONFIG_KX_UI_IDLE_TIMEOUT_SEC
#define CONFIG_KX_UI_IDLE_TIMEOUT_SEC 30
#endif

static TaskHandle_t s_ui_task = NULL;
static portMUX_TYPE s_ui_mux = portMUX_INITIALIZER_UNLOCKED;

static volatile kx_fsm_state_t s_ui_state = KX_STATE_ACTIVE_UI;
static volatile bool s_peek_active = false;
static volatile bool s_portal_active = false;
static volatile bool s_active_idle_off = false;
static volatile bool s_tp_wake_irq = false;
static volatile bool s_screen_toggle_req = false;
static volatile bool s_touch_diag_req = false;
static volatile bool s_ui_dirty = true;
static volatile bool s_has_new_hr = false;
static volatile float s_new_hr_bpm = 0.0f;
static volatile int64_t s_sos_banner_until_us = 0;

static kx_ui_model_t s_model = {
    .hr_x10 = KX_INVALID_U16,
    .spo2_x10 = KX_INVALID_U16,
    .temp_c_x100 = KX_INVALID_I16,
};

#if !CONFIG_KX_MOCK_MODE
static void IRAM_ATTR tp_isr_handler(void *arg) {
    (void)arg;
    if (s_active_idle_off) {
        s_tp_wake_irq = true;
    } else {
        kx_ui_port_notify_touch_irq();
    }
    BaseType_t hp_woken = pdFALSE;
    if (s_ui_task != NULL) {
        vTaskNotifyGiveFromISR(s_ui_task, &hp_woken);
    }
    if (hp_woken == pdTRUE) portYIELD_FROM_ISR();
}
#endif

static void notify_ui(void) {
    s_ui_dirty = true;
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

    case KX_EVT_SESSION_START:
        if (data != NULL) {
            const kx_session_start_evt_t *se = (const kx_session_start_evt_t *)data;
            portENTER_CRITICAL(&s_ui_mux);
            s_model.in_sleep_session = true;
            s_model.sleep_start_mono_us = se->start_mono_us;
            s_model.session_epochs = 0;
            portEXIT_CRITICAL(&s_ui_mux);
            notify_ui();
        }
        break;

    case KX_EVT_SESSION_END:
        portENTER_CRITICAL(&s_ui_mux);
        s_model.in_sleep_session = false;
        portEXIT_CRITICAL(&s_ui_mux);
        notify_ui();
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
            portENTER_CRITICAL(&s_ui_mux);
            s_model.hr_x10 = r->hr_mean_x10;
            if (s_model.in_sleep_session) {
                s_model.spo2_x10 = r->spo2_mean_x10;
            }
            s_model.temp_c_x100 = r->temp_c_x100;
            s_model.ppg_sqi = r->ppg_sqi;
            s_model.epoch_flags = r->flags;
            s_model.edge_sleep_prob = r->edge_sleep_prob;
            if (s_model.in_sleep_session) {
                s_model.session_epochs++;
            }
            portEXIT_CRITICAL(&s_ui_mux);

            if (r->hr_mean_x10 != KX_INVALID_U16 && r->hr_mean_x10 > 0) {
                s_new_hr_bpm = r->hr_mean_x10 / 10.0f;
                s_has_new_hr = true;
            }
            if ((s_ui_state == KX_STATE_ACTIVE_UI && !s_active_idle_off) || s_peek_active) {
                notify_ui();
            }
        }
        break;

    case KX_EVT_SYNC_DONE:
        if (data != NULL) {
            const kx_sync_done_evt_t *sd = (const kx_sync_done_evt_t *)data;
            portENTER_CRITICAL(&s_ui_mux);
            s_model.has_sync_result = true;
            s_model.last_sync_ok = sd->success;
            s_model.last_sync_epochs = sd->accepted_epochs;
            portEXIT_CRITICAL(&s_ui_mux);
            notify_ui();
        }
        break;

    case KX_EVT_ALERT_TRIGGER:
        if (data != NULL) {
            const kx_alert_packet_t *ap = (const kx_alert_packet_t *)data;
            portENTER_CRITICAL(&s_ui_mux);
            s_model.last_alert = *ap;
            portEXIT_CRITICAL(&s_ui_mux);
            /* Keep SOS screen visible for 6 seconds (or until user Hold-1s Dismiss) */
            s_sos_banner_until_us = esp_timer_get_time() + 6000000LL;
            notify_ui();
        }
        break;

    case KX_EVT_WIFI_PORTAL_START:
        s_portal_active = true;
        notify_ui();
        break;

    case KX_EVT_WIFI_PORTAL_STOP:
        s_portal_active = false;
        notify_ui();
        break;

    case KX_EVT_UI_SCREEN_TOGGLE:
        s_screen_toggle_req = true;
        notify_ui();
        break;

    case KX_EVT_UI_TOUCH_DIAG:
        s_touch_diag_req = true;
        notify_ui();
        break;

    default:
        break;
    }
}

static void enter_display_sleep(bool *display_asleep, bool disable_tp_int, bool deep_sleep) {
    if (*display_asleep) return;
#if CONFIG_KX_MOCK_MODE
    (void)disable_tp_int;
    (void)deep_sleep;
    ESP_LOGI(TAG, "[UI Core %d] Display SLEEP (BL=0%%, ST7789 SLPIN, CST816T Sleep) -> blocking portMAX_DELAY (Tickless-Safe)",
             xPortGetCoreID());
#else
    kx_st7789_set_sleep(true);
    /*
     * Only send CST816T permanent Hibernate (0xE5=0x03) on OFF_WRIST_DEEP_SLEEP.
     * In SLEEP_MONITORING, disabling TP_INT blocks blanket touches while CST816T auto-sleeps (~30uA).
     * In ACTIVE_UI idle screen-off (disable_tp_int=false), TP_INT stays enabled for tap-to-wake!
     */
    if (deep_sleep) {
        kx_cst816t_enter_sleep();
    }
    if (disable_tp_int) {
        gpio_intr_disable(KX_PIN_TP_INT);
    }
    kx_ui_port_reset_touch_state();
#endif
    *display_asleep = true;
}

static void wake_display(bool *display_asleep, bool reset_tp, uint8_t backlight_pct, const char *screen_name) {
#if CONFIG_KX_MOCK_MODE
    (void)reset_tp;
    kx_ui_model_t snap;
    portENTER_CRITICAL(&s_ui_mux);
    snap = s_model;
    portEXIT_CRITICAL(&s_ui_mux);
    ESP_LOGI(TAG, "[UI Core %d] Screen=%s | BL=%u%% | UTC=%" PRIu32 " | HR=%.1f | SpO2=%.1f%% | T=%.2fC",
             xPortGetCoreID(), screen_name, (unsigned)backlight_pct, kx_time_now_utc(),
             (snap.hr_x10 != KX_INVALID_U16) ? (snap.hr_x10 / 10.0f) : 0.0f,
             (snap.spo2_x10 != KX_INVALID_U16) ? (snap.spo2_x10 / 10.0f) : 0.0f,
             (snap.temp_c_x100 != KX_INVALID_I16) ? (snap.temp_c_x100 / 100.0f) : 0.0f);
#else
    if (*display_asleep) {
        kx_st7789_set_sleep(false);
        if (reset_tp) {
            board_tp_reset();
            kx_ui_port_reset_touch_state();
        }
        gpio_intr_enable(KX_PIN_TP_INT);
    }
    kx_st7789_set_backlight(backlight_pct);
    (void)screen_name;
#endif
    *display_asleep = false;
}

static void ui_task(void *arg) {
    (void)arg;
    ESP_LOGI(TAG, "ui_task running on Core %d (Prio %u) | Single-Owner SPI2 + I2C1 (LVGL v9)",
             xPortGetCoreID(), (unsigned)uxTaskPriorityGet(NULL));

#if !CONFIG_KX_MOCK_MODE
    kx_st7789_init();
    kx_st7789_fill_color(0x0000); /* Clear GRAM before illuminating backlight */
    kx_cst816t_init(kx_board_i2c1_get_bus());

    gpio_config_t tp_int_cfg = {
        .pin_bit_mask = (1ULL << KX_PIN_TP_INT),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    gpio_config(&tp_int_cfg);
    if (kx_board_ensure_gpio_isr_service() == ESP_OK) {
        gpio_isr_handler_add(KX_PIN_TP_INT, tp_isr_handler, NULL);
    }

    if (kx_ui_port_init() == ESP_OK) {
        kx_ui_screens_init();
        lv_timer_handler(); /* Render initial frame before turning on backlight */
    }
    kx_st7789_set_backlight(70);
#endif

    bool display_asleep = false;
    kx_fsm_state_t prev_state = (kx_fsm_state_t)-1;
    bool prev_peek = false;
#if !CONFIG_KX_MOCK_MODE
    bool prev_sos_active = false;
    bool prev_portal_active = false;
    bool active_dimmed = false;
    int64_t next_sec_update_us = 0;
    int64_t next_chart_push_us = 0;
    int64_t last_activity_us = esp_timer_get_time();
#endif

    while (1) {
        kx_fsm_state_t st = s_ui_state;
        bool peek = s_peek_active;
        int64_t now_us = esp_timer_get_time();
        bool sos_active = (st == KX_STATE_ALERT_SOS) || (now_us < s_sos_banner_until_us);

        if (st == KX_STATE_SLEEP_MONITORING && !peek && !sos_active) {
            kx_pipeline_cancel_spo2_spot();
            kx_pipeline_set_meas_mode(KX_MEAS_MODE_NORMAL);
            s_active_idle_off = false;
            s_tp_wake_irq = false;
            s_screen_toggle_req = false;
            enter_display_sleep(&display_asleep, true, false);
            prev_state = st;
            prev_peek = peek;
#if !CONFIG_KX_MOCK_MODE
            prev_sos_active = false;
            active_dimmed = false;
#endif
            /* CRITICAL INVARIANT: ZERO LVGL timers & ZERO polling while sleeping! */
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }

        if (st == KX_STATE_OFF_WRIST_DEEP_SLEEP) {
            kx_pipeline_cancel_spo2_spot();
            kx_pipeline_set_meas_mode(KX_MEAS_MODE_NORMAL);
            s_active_idle_off = false;
            enter_display_sleep(&display_asleep, true, true);
            kx_sys_fsm_ack_deep_sleep_ui();
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }

#if CONFIG_KX_MOCK_MODE
        if (st != prev_state || peek != prev_peek) {
            if (sos_active) {
                wake_display(&display_asleep, true, 100, "ALERT_SOS");
            } else if (st == KX_STATE_SLEEP_MONITORING && peek) {
                wake_display(&display_asleep, true, 15, "PEEK_5S_SLEEP");
            } else if (st == KX_STATE_SYNC_BATCH) {
                wake_display(&display_asleep, true, 40, "SYNCING_KXB");
            } else {
                wake_display(&display_asleep, true, 70, "WATCHFACE_ACTIVE");
            }
            prev_state = st;
            prev_peek = peek;
        }
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
#else
        if (s_touch_diag_req) {
            s_touch_diag_req = false;
            kx_ui_port_run_touch_diag();
            last_activity_us = esp_timer_get_time();
        }

        if (kx_ui_screens_consume_sos_dismissed()) {
            s_sos_banner_until_us = 0;
            sos_active = (st == KX_STATE_ALERT_SOS);
        }

        bool can_idle_off = (st == KX_STATE_ACTIVE_UI) &&
                            !sos_active &&
                            !s_portal_active &&
                            (kx_ui_screens_current_view() == KX_UI_VIEW_ACTIVE);

        /* Handle Hotkey short-press: exit dedicated measure view if open, else toggle LCD in ACTIVE_UI */
        if (s_screen_toggle_req) {
            s_screen_toggle_req = false;
            if (kx_ui_view_is_meas(kx_ui_screens_current_view())) {
                kx_ui_screens_exit_meas_mode();
                last_activity_us = now_us;
                s_ui_dirty = true;
                ESP_LOGI(TAG, "Exited dedicated measurement screen by Hotkey");
            } else if (s_active_idle_off) {
                /* Wake screen immediately on Hotkey short-press */
                s_active_idle_off = false;
                s_tp_wake_irq = false;
                active_dimmed = false;
                last_activity_us = now_us;
                wake_display(&display_asleep, false, 70, "WATCHFACE_ACTIVE");
                s_ui_dirty = true;
                ESP_LOGI(TAG, "ACTIVE_UI display woken by Hotkey");
            } else if (can_idle_off) {
                /* Manual screen-off on Hotkey short-press to save power */
                active_dimmed = false;
                s_active_idle_off = true;
                s_tp_wake_irq = false;
                enter_display_sleep(&display_asleep, false, false);
                ESP_LOGI(TAG, "ACTIVE_UI display OFF by Hotkey (tap screen or press Hotkey to wake)");
                ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
                continue;
            } else {
                last_activity_us = now_us;
            }
        }

        /* Handle wake from ACTIVE_UI idle screen-off */
        if (s_active_idle_off) {
            bool state_force_wake = !can_idle_off || (st != prev_state);
            bool woke_by_touch = s_tp_wake_irq;
            if (woke_by_touch || state_force_wake) {
                s_active_idle_off = false;
                s_tp_wake_irq = false;
                active_dimmed = false;
                last_activity_us = now_us;
                if (woke_by_touch) {
                    /* Swallow wake tap so buttons underneath are never clicked accidentally */
                    kx_ui_port_swallow_touch_until_release(300U);
                    ESP_LOGI(TAG, "ACTIVE_UI display woken by Touch");
                }
                wake_display(&display_asleep, false, 70, "WATCHFACE_ACTIVE");
                s_ui_dirty = true;
            } else {
                /* Stay asleep with 0% Core 1 CPU until TP_INT, Hotkey, or FSM event */
                ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
                continue;
            }
        }

        if (st != prev_state || peek != prev_peek ||
            sos_active != prev_sos_active || s_portal_active != prev_portal_active) {
            bool need_tp_rst = display_asleep && (prev_state == KX_STATE_SLEEP_MONITORING ||
                                                  prev_state == KX_STATE_OFF_WRIST_DEEP_SLEEP);
            if (sos_active) {
                kx_pipeline_set_meas_mode(KX_MEAS_MODE_NORMAL);
                wake_display(&display_asleep, need_tp_rst, 100, "ALERT_SOS");
                if (kx_ui_screens_current_view() != KX_UI_VIEW_SOS) {
                    kx_ui_screens_show(KX_UI_VIEW_SOS);
                }
            } else if (st == KX_STATE_SLEEP_MONITORING && peek) {
                kx_pipeline_set_meas_mode(KX_MEAS_MODE_NORMAL);
                wake_display(&display_asleep, need_tp_rst, 15, "PEEK_5S_SLEEP");
                if (kx_ui_screens_current_view() != KX_UI_VIEW_PEEK) {
                    kx_ui_screens_show(KX_UI_VIEW_PEEK);
                }
            } else if (st == KX_STATE_SYNC_BATCH) {
                kx_pipeline_set_meas_mode(KX_MEAS_MODE_NORMAL);
                wake_display(&display_asleep, need_tp_rst, 40, "SYNCING_KXB");
                kx_ui_screens_show(KX_UI_VIEW_SYNC);
            } else if (s_portal_active) {
                kx_pipeline_set_meas_mode(KX_MEAS_MODE_NORMAL);
                wake_display(&display_asleep, need_tp_rst, 80, "WIFI_PORTAL");
                kx_ui_screens_show(KX_UI_VIEW_PORTAL);
            } else {
                wake_display(&display_asleep, need_tp_rst, 70, "WATCHFACE_ACTIVE");
                kx_ui_view_t cur_v = kx_ui_screens_current_view();
                if (cur_v != KX_UI_VIEW_COUNTDOWN && !kx_ui_view_is_meas(cur_v)) {
                    kx_ui_screens_show(KX_UI_VIEW_ACTIVE);
                }
            }
            prev_state = st;
            prev_peek = peek;
            prev_sos_active = sos_active;
            prev_portal_active = s_portal_active;
            active_dimmed = false;
            last_activity_us = now_us;
            s_ui_dirty = true;
        }

        /* Track touch interaction to reset ACTIVE_UI auto screen-off timer */
        int64_t last_tp_us = kx_ui_port_get_last_touch_us();
        if (last_tp_us > last_activity_us) {
            last_activity_us = last_tp_us;
            if (active_dimmed && can_idle_off) {
                active_dimmed = false;
                kx_st7789_set_backlight(70);
            }
        }

#if CONFIG_KX_UI_IDLE_TIMEOUT_SEC > 0
        if (can_idle_off) {
            const int64_t timeout_us = (int64_t)CONFIG_KX_UI_IDLE_TIMEOUT_SEC * 1000000LL;
            const int64_t idle_us = now_us - last_activity_us;
            if (idle_us >= timeout_us) {
                active_dimmed = false;
                s_active_idle_off = true;
                s_tp_wake_irq = false;
                enter_display_sleep(&display_asleep, false, false);
                ESP_LOGI(TAG, "ACTIVE_UI idle %ds -> display OFF (tap screen or press Hotkey to wake)",
                         (int)CONFIG_KX_UI_IDLE_TIMEOUT_SEC);
                ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
                continue;
            } else if (CONFIG_KX_UI_IDLE_TIMEOUT_SEC >= 10 &&
                       idle_us >= (timeout_us - 5000000LL) && !active_dimmed) {
                /* Gentle 5s pre-dim warning (70% -> 15%) before screen-off */
                active_dimmed = true;
                kx_st7789_set_backlight(15);
            }
        } else {
            last_activity_us = now_us;
            if (active_dimmed) {
                active_dimmed = false;
                kx_st7789_set_backlight(70);
            }
        }
#endif

        if (s_has_new_hr) {
            s_has_new_hr = false;
            kx_ui_screens_push_hr_point(s_new_hr_bpm);
        }

        if (s_ui_dirty || now_us >= next_sec_update_us) {
            s_ui_dirty = false;
            kx_ui_view_t cur_v = kx_ui_screens_current_view();
            int64_t ui_period_us = (cur_v == KX_UI_VIEW_MEAS_TEMP)
                                       ? 250000LL /* 4 Hz fast readout on Body Temp screen */
                                       : (kx_ui_view_is_meas(cur_v) ? 500000LL : 1000000LL);
            next_sec_update_us = now_us + ui_period_us;

            kx_ui_model_t snap;
            portENTER_CRITICAL(&s_ui_mux);
            snap = s_model;
            portEXIT_CRITICAL(&s_ui_mux);

            snap.wall_utc = kx_time_now_utc();
            snap.time_synced = kx_time_is_synced();
            snap.device_id = kx_board_get_device_id();
            kx_sys_fsm_get_cached_battery(&snap.bat_mv, &snap.bat_pct);

            kx_net_config_t net_cfg;
            kx_net_config_get(&net_cfg);
            strncpy(snap.wifi_ssid, net_cfg.ssid, sizeof(snap.wifi_ssid) - 1);
            snap.wifi_ssid[sizeof(snap.wifi_ssid) - 1] = '\0';

            /* Merge 0.5s live vitals from dsp_epoch_task so ACTIVE_UI & dedicated Measure screens update live */
            if (st == KX_STATE_ACTIVE_UI) {
                kx_latest_vitals_t lv;
                kx_pipeline_get_latest_vitals(&lv);
                if (lv.wearing) snap.epoch_flags |= KX_FLAG_WEARING;
                else            snap.epoch_flags &= (uint8_t)~KX_FLAG_WEARING;

                if (lv.hr_valid && lv.hr_x10 != KX_INVALID_U16) {
                    snap.hr_x10 = lv.hr_x10;
                    snap.epoch_flags |= KX_FLAG_HR_VALID;
                } else {
                    snap.hr_x10 = KX_INVALID_U16;
                    snap.epoch_flags &= (uint8_t)~KX_FLAG_HR_VALID;
                }
                if (lv.spo2_valid && lv.spo2_x10 != KX_INVALID_U16) {
                    snap.spo2_x10 = lv.spo2_x10;
                    snap.epoch_flags |= KX_FLAG_SPO2_VALID;
                } else {
                    snap.spo2_x10 = KX_INVALID_U16;
                    snap.epoch_flags &= (uint8_t)~KX_FLAG_SPO2_VALID;
                }
                if (lv.wearing && lv.temp_valid && lv.temp_c_x100 != KX_INVALID_I16) {
                    snap.temp_c_x100 = lv.temp_c_x100;
                    snap.epoch_flags |= KX_FLAG_TEMP_VALID;
                } else {
                    snap.temp_c_x100 = KX_INVALID_I16;
                    snap.epoch_flags &= (uint8_t)~KX_FLAG_TEMP_VALID;
                }
                snap.acc_dyn_mg = lv.acc_dyn_mg;
                snap.pi_x100 = lv.pi_x100;
                snap.r_x1000 = lv.r_x1000;
                snap.coh_pct = lv.coh_pct;
                snap.saturated = lv.saturated;
                snap.motion_masked = lv.motion_masked;
                snap.ppg_sqi = lv.sqi;
                snap.spo2_spot_state = lv.spo2_spot_state;
                snap.spo2_spot_progress_pct = lv.spo2_spot_progress_pct;
                snap.spo2_spot_rem_sec = lv.spo2_spot_rem_sec;
                snap.spo2_spot_samples = lv.spo2_spot_samples;

                /* Feed live trend charts when viewing Dedicated HR (1 Hz) or Dedicated Body Temp (2 Hz, on-wrist only)
                 * (pause HR chart push during strong motion hold-over so chart reflects clean readings) */
                if (now_us >= next_chart_push_us) {
                    next_chart_push_us = now_us + ((cur_v == KX_UI_VIEW_MEAS_TEMP) ? 500000LL : 1000000LL);
                    if (cur_v == KX_UI_VIEW_MEAS_HR && lv.hr_valid && lv.hr_x10 != KX_INVALID_U16 &&
                        lv.acc_dyn_mg < 140U && lv.sqi >= 60U) {
                        kx_ui_screens_push_hr_point(lv.hr_x10 / 10.0f);
                    } else if (cur_v == KX_UI_VIEW_MEAS_TEMP && lv.wearing && lv.temp_valid &&
                               lv.temp_c_x100 != KX_INVALID_I16) {
                        kx_ui_screens_push_temp_point(lv.temp_c_x100 / 100.0f);
                    }
                }
            }

            kx_ui_screens_update(&snap);
        }

        kx_ui_screens_tick();
        uint32_t next_ms = lv_timer_handler();
        if (next_ms < 15U) next_ms = 15U;
        if (next_ms > 50U) next_ms = 50U;
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(next_ms));
#endif
    }
}

esp_err_t kx_ui_init(void) {
    esp_event_loop_handle_t loop = kx_events_get_loop();
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_STATE_CHANGED, on_ui_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_SESSION_START, on_ui_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_SESSION_END, on_ui_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_PEEK_START, on_ui_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_PEEK_END, on_ui_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_EPOCH_READY, on_ui_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_SYNC_DONE, on_ui_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_ALERT_TRIGGER, on_ui_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_WIFI_PORTAL_START, on_ui_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_WIFI_PORTAL_STOP, on_ui_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_UI_SCREEN_TOGGLE, on_ui_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_UI_TOUCH_DIAG, on_ui_event, NULL);
    return ESP_OK;
}

esp_err_t kx_ui_start(void) {
    /* Core 1, Priority 3, Stack 10 KB (LVGL v9 render headroom + Single-Owner SPI2/I2C1) */
    BaseType_t ok = xTaskCreatePinnedToCore(ui_task, "ui_task", 10240, NULL, 3, &s_ui_task, 1);
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}
