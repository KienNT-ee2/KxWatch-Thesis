#include "kx_sys_fsm.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "board_pins.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "kx_board.h"
#include "kx_buzzer_hotkey.h"
#include "kx_cst816t.h"
#include "kx_mock_source.h"
#include "kx_time.h"

static const char *TAG = "kx_sys_fsm";

ESP_EVENT_DEFINE_BASE(KX_EVENTS);

/* Atomic Buzzer +2s cross-talk blanking deadline (us) */
static _Atomic int64_t g_buzzer_blank_until_us = 0;

/* Runtime sensor presence & dynamic physiological alert thresholds */
static _Atomic bool s_acc_present = true;
static _Atomic uint32_t s_cached_bat_mv = 3900U;
static _Atomic uint32_t s_cached_bat_raw_mv = 3900U;
static _Atomic uint32_t s_cached_bat_min_mv = 3900U;
static _Atomic uint8_t s_cached_bat_pct = 70U;
static _Atomic bool s_cached_bat_chg = false;
static EventGroupHandle_t s_deep_sleep_eg = NULL;
#define DEEP_SLEEP_ACK_PIPELINE BIT0
#define DEEP_SLEEP_ACK_UI       BIT1
#define KX_BAT_REFRESH_PERIOD_US (15LL * 1000000LL) /* 15s in ACTIVE_UI; stopped in Sleep */

static portMUX_TYPE s_th_mux = portMUX_INITIALIZER_UNLOCKED;
static kx_alert_thresholds_t s_thresholds = {
    .hr_high_x10    = 1300U, /* 130.0 bpm */
    .hr_low_x10     = 420U,  /*  42.0 bpm */
    .spo2_low_x10   = 880U,  /*  88.0 %   */
    .temp_high_x100 = 3800,  /*  38.00 C  */
};

void kx_buzzer_blank_arm(uint32_t buzzer_duration_ms) {
    int64_t deadline = esp_timer_get_time() + ((int64_t)buzzer_duration_ms * 1000LL) + 2000000LL;
    atomic_store(&g_buzzer_blank_until_us, deadline);
}

bool kx_buzzer_is_blanked(int64_t now_us) {
    return now_us < atomic_load(&g_buzzer_blank_until_us);
}

void kx_sys_fsm_get_thresholds(kx_alert_thresholds_t *out) {
    if (out == NULL) return;
    portENTER_CRITICAL(&s_th_mux);
    *out = s_thresholds;
    portEXIT_CRITICAL(&s_th_mux);
}

void kx_sys_fsm_set_thresholds(const kx_alert_thresholds_t *in) {
    if (in == NULL) return;
    portENTER_CRITICAL(&s_th_mux);
    s_thresholds = *in;
    portEXIT_CRITICAL(&s_th_mux);
    ESP_LOGI(TAG, "Alert thresholds updated: HR=[%.1f..%.1f] bpm | SpO2<%.1f%% | Temp>%.2fC",
             in->hr_low_x10 / 10.0f, in->hr_high_x10 / 10.0f,
             in->spo2_low_x10 / 10.0f, in->temp_high_x100 / 100.0f);
}

void kx_sys_fsm_set_acc_present(bool present) {
    atomic_store(&s_acc_present, present);
}

bool kx_sys_fsm_is_acc_present(void) {
    return atomic_load(&s_acc_present);
}

void kx_sys_fsm_get_cached_battery(uint32_t *out_mv, uint8_t *out_pct) {
    if (out_mv != NULL) {
        *out_mv = atomic_load(&s_cached_bat_mv);
    }
    if (out_pct != NULL) {
        *out_pct = atomic_load(&s_cached_bat_pct);
    }
}

void kx_sys_fsm_ack_deep_sleep_pipeline(void) {
    if (s_deep_sleep_eg != NULL) {
        xEventGroupSetBits(s_deep_sleep_eg, DEEP_SLEEP_ACK_PIPELINE);
    }
}

void kx_sys_fsm_ack_deep_sleep_ui(void) {
    if (s_deep_sleep_eg != NULL) {
        xEventGroupSetBits(s_deep_sleep_eg, DEEP_SLEEP_ACK_UI);
    }
}

typedef enum {
    FSM_CMD_HOTKEY = 0,
    FSM_CMD_TOGGLE_SLEEP,
    FSM_CMD_START_SLEEP,
    FSM_CMD_STOP_SLEEP,
    FSM_CMD_REQUEST_SYNC,
    FSM_CMD_PEEK_REQUEST,
    FSM_CMD_PEEK_TIMEOUT,
    FSM_CMD_RC_RECAL_TICK,
    FSM_CMD_BAT_REFRESH_TICK,
    FSM_CMD_SYNC_DONE,
    FSM_CMD_ALERT_SOS,
    FSM_CMD_RING_BUZZER,
    FSM_CMD_OFF_WRIST,
    FSM_CMD_PORTAL_START,
    FSM_CMD_PORTAL_STOP,
} fsm_cmd_type_t;

typedef struct {
    fsm_cmd_type_t type;
    union {
        kx_hotkey_action_t hotkey;
        kx_tib_trigger_t   trigger;
        kx_sync_done_evt_t sync_done;
        kx_alert_packet_t  alert;
    } u;
} fsm_cmd_t;

static esp_event_loop_handle_t s_event_loop = NULL;
static QueueHandle_t s_cmd_queue = NULL;
static kx_fsm_state_t s_state = KX_STATE_ACTIVE_UI;
static uint32_t s_active_session_id = 0;
static bool s_peek_active = false;
static bool s_portal_active = false;

static esp_pm_lock_handle_t s_pm_no_ls_lock = NULL;
static esp_pm_lock_handle_t s_pm_apb_lock = NULL;
static bool s_pm_lock_held = false;
static esp_timer_handle_t s_peek_timer = NULL;
static esp_timer_handle_t s_rc_recal_timer = NULL;
static esp_timer_handle_t s_bat_refresh_timer = NULL;

const char *kx_fsm_state_name(kx_fsm_state_t state) {
    switch (state) {
    case KX_STATE_ACTIVE_UI:            return "ACTIVE_UI";
    case KX_STATE_SLEEP_MONITORING:     return "SLEEP_MONITORING";
    case KX_STATE_SYNC_BATCH:           return "SYNC_BATCH";
    case KX_STATE_ALERT_SOS:            return "ALERT_SOS";
    case KX_STATE_OFF_WRIST_DEEP_SLEEP: return "OFF_WRIST_DEEP_SLEEP";
    default:                            return "UNKNOWN";
    }
}

esp_event_loop_handle_t kx_events_get_loop(void) {
    return s_event_loop;
}

static void set_no_light_sleep_lock(bool acquire) {
    if (s_pm_no_ls_lock == NULL) return;
    if (acquire && !s_pm_lock_held) {
        esp_pm_lock_acquire(s_pm_no_ls_lock);
        if (s_pm_apb_lock != NULL) {
            esp_pm_lock_acquire(s_pm_apb_lock);
        }
        s_pm_lock_held = true;
    } else if (!acquire && s_pm_lock_held) {
        if (s_pm_apb_lock != NULL) {
            esp_pm_lock_release(s_pm_apb_lock);
        }
        esp_pm_lock_release(s_pm_no_ls_lock);
        s_pm_lock_held = false;
    }
}

static void transition_state(kx_fsm_state_t next_state) {
    if (next_state == s_state) return;
    kx_state_change_evt_t evt = {
        .old_state = s_state,
        .new_state = next_state,
    };
    ESP_LOGI(TAG, "FSM Transition: %s -> %s",
             kx_fsm_state_name(evt.old_state), kx_fsm_state_name(evt.new_state));
    s_state = next_state;
    if (s_bat_refresh_timer != NULL) {
        if (next_state == KX_STATE_ACTIVE_UI) {
            esp_timer_stop(s_bat_refresh_timer);
            esp_timer_start_periodic(s_bat_refresh_timer, KX_BAT_REFRESH_PERIOD_US);
        } else {
            /* Zero periodic wakeups in SLEEP_MONITORING / Deep Sleep (Tickless-Safe) */
            esp_timer_stop(s_bat_refresh_timer);
        }
    }
    esp_event_post_to(s_event_loop, KX_EVENTS, KX_EVT_STATE_CHANGED,
                      &evt, sizeof(evt), pdMS_TO_TICKS(100));
}

static void fire_buzzer_with_blanking(uint32_t freq_hz, uint32_t duration_ms) {
    kx_buzzer_blank_arm(duration_ms);
    kx_buzzer_beep(freq_hz, duration_ms);
}

/* Battery filter & anti-rebound state (owned exclusively by sys_fsm_task) */
static bool s_bat_filter_inited = false;
static uint32_t s_bat_raw_mv = 3900U;
static uint32_t s_bat_filt_mv = 3900U;
static uint32_t s_bat_min_mv = 3900U;
static uint32_t s_bat_chg_peak_mv = 3900U;
static uint8_t s_bat_displayed_pct = 70U;
static uint8_t s_bat_rise_streak = 0U;
static bool s_bat_charging_inferred = false;

static uint8_t read_battery_pct_safe(void) {
    uint32_t raw_mv = 3900U;
    if (board_battery_read_mv(&raw_mv) != ESP_OK) {
        return atomic_load(&s_cached_bat_pct);
    }
    s_bat_raw_mv = raw_mv;

    if (!s_bat_filter_inited) {
        s_bat_filt_mv = raw_mv;
        s_bat_min_mv = raw_mv;
        s_bat_chg_peak_mv = raw_mv;
        s_bat_displayed_pct = board_battery_mv_to_pct(raw_mv);
        s_bat_rise_streak = 0U;
        s_bat_charging_inferred = false;
        s_bat_filter_inited = true;
    } else {
        uint32_t prev_filt = s_bat_filt_mv;

        /* Exponential Moving Average: alpha=0.5 on large step (>=100 mV), else alpha=0.25 */
        if (raw_mv >= prev_filt + 100U || prev_filt >= raw_mv + 100U) {
            s_bat_filt_mv = (prev_filt + raw_mv + 1U) / 2U;
        } else {
            s_bat_filt_mv = (3U * prev_filt + raw_mv + 2U) / 4U;
        }

        /* Infer active charging (TP4056 CHRG/STDBY not wired to MCU):
         * In the Li-Po mid-plateau (~3.75..3.85V / ~50%), voltage climbs slowly (~2-3 mV/min
         * at ~193 mA), so track small consistent positive deltas and cumulative rise above min
         * instead of requiring large per-sample jumps. */
        if (raw_mv >= prev_filt + 2U) {
            if (s_bat_rise_streak < 255U) {
                s_bat_rise_streak++;
            }
        } else if (raw_mv + 5U < prev_filt) {
            s_bat_rise_streak = 0U;
        }

        if (!s_bat_charging_inferred) {
            bool strong_jump = (s_bat_filt_mv >= s_bat_min_mv + 40U) ||
                               (raw_mv >= s_bat_min_mv + 50U);
            bool sustained_rise = (s_bat_rise_streak >= 3U && s_bat_filt_mv >= s_bat_min_mv + 20U);
            bool top_off_cv = (s_bat_filt_mv >= 4170U && s_bat_filt_mv >= s_bat_min_mv + 12U &&
                               s_bat_displayed_pct < 100U);
            if (strong_jump || sustained_rise || top_off_cv) {
                s_bat_charging_inferred = true;
                s_bat_chg_peak_mv = s_bat_filt_mv;
            }
        }

        uint8_t cand_pct = board_battery_mv_to_pct(s_bat_filt_mv);
        if (s_bat_charging_inferred) {
            if (s_bat_filt_mv > s_bat_chg_peak_mv) {
                s_bat_chg_peak_mv = s_bat_filt_mv;
            }
            if (cand_pct > s_bat_displayed_pct) {
                s_bat_displayed_pct = cand_pct;
            }
            /* Require a clear >=30 mV drop below charging peak before leaving charging state
             * so minor load/ADC ripple (~5-15 mV) cannot relatch the % at the 50% plateau. */
            if (s_bat_filt_mv + 30U <= s_bat_chg_peak_mv) {
                s_bat_charging_inferred = false;
                s_bat_rise_streak = 0U;
                s_bat_min_mv = s_bat_filt_mv;
                if (cand_pct < s_bat_displayed_pct) {
                    s_bat_displayed_pct = cand_pct;
                }
            }
        } else {
            /* Monotonic discharge latch: ignore small load-off voltage rebound (~15..35 mV) */
            if (cand_pct < s_bat_displayed_pct) {
                s_bat_displayed_pct = cand_pct;
            }
            if (s_bat_filt_mv < s_bat_min_mv) {
                s_bat_min_mv = s_bat_filt_mv;
            }
        }
    }

    atomic_store(&s_cached_bat_raw_mv, s_bat_raw_mv);
    atomic_store(&s_cached_bat_mv, s_bat_filt_mv);
    atomic_store(&s_cached_bat_min_mv, s_bat_min_mv);
    atomic_store(&s_cached_bat_pct, s_bat_displayed_pct);
    atomic_store(&s_cached_bat_chg, s_bat_charging_inferred);
    return s_bat_displayed_pct;
}

static void enter_sleep_monitoring(kx_tib_trigger_t trigger) {
    if (s_state == KX_STATE_SLEEP_MONITORING) return;
    if (s_portal_active) {
        s_portal_active = false;
        kx_portal_done_evt_t done = {.saved = false};
        esp_event_post_to(s_event_loop, KX_EVENTS, KX_EVT_WIFI_PORTAL_STOP,
                          &done, sizeof(done), pdMS_TO_TICKS(50));
    }

    /* Measure battery BEFORE buzzer pulse to avoid temporary I*R voltage sag */
    uint8_t bat_pct = read_battery_pct_safe();

    fire_buzzer_with_blanking(KX_BUZZER_FREQ_HZ, 100);

    uint32_t now_wall = kx_time_now_utc();
    uint8_t hdr_flags = 0;
    if (!kx_time_is_synced()) {
        hdr_flags |= KX_HDR_FLAG_TIME_UNSYNCED;
        ESP_LOGW(TAG, "Wall-clock unsynced (%" PRIu32 " < %lu) -> flagging KX_HDR_FLAG_TIME_UNSYNCED",
                 now_wall, (unsigned long)KX_TIME_VALID_EPOCH_MIN);
    }

    s_active_session_id = now_wall;
    kx_time_set_sleep_lock(true);

    kx_session_start_evt_t start_evt = {
        .session_id = s_active_session_id,
        .tib_start_ts = now_wall,
        .start_mono_us = esp_timer_get_time(),
        .trigger = trigger,
        .battery_start_pct = bat_pct,
        .header_flags = hdr_flags,
    };
    esp_event_post_to(s_event_loop, KX_EVENTS, KX_EVT_SESSION_START,
                      &start_evt, sizeof(start_evt), pdMS_TO_TICKS(100));

    transition_state(KX_STATE_SLEEP_MONITORING);

    /* Enable Light Sleep GPIO wakeup on Hotkey (sensor GPIOs managed by sensor_acq_task) */
#if CONFIG_KX_PM_LIGHT_SLEEP && !CONFIG_KX_MOCK_MODE
    kx_hotkey_set_light_sleep_wakeup(true);
    esp_sleep_enable_gpio_wakeup();
#endif

    /* Periodic internal RC recalibration every 15 minutes during SLEEP_MONITORING */
    esp_timer_start_periodic(s_rc_recal_timer, 15LL * 60LL * 1000000LL);

    /* Release PM lock so ESP32-S3 can enter Automatic Light Sleep between FIFO bursts */
    set_no_light_sleep_lock(false);
    ESP_LOGI(TAG, "SLEEP_MONITORING active | session_id=%" PRIu32 " | bat=%u%% | light_sleep=%s",
             s_active_session_id, bat_pct,
#if CONFIG_KX_PM_LIGHT_SLEEP
             "ENABLED"
#else
             "DISABLED (debug mode)"
#endif
    );
}

static void exit_sleep_to_sync(kx_tib_trigger_t trigger) {
    if (s_state != KX_STATE_SLEEP_MONITORING) return;

    set_no_light_sleep_lock(true);
#if CONFIG_KX_PM_LIGHT_SLEEP && !CONFIG_KX_MOCK_MODE
    kx_hotkey_set_light_sleep_wakeup(false);
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);
#endif
    esp_timer_stop(s_rc_recal_timer);
    if (s_peek_active) {
        esp_timer_stop(s_peek_timer);
        s_peek_active = false;
    }

    /* Measure battery BEFORE buzzer pulse to avoid temporary I*R voltage sag */
    uint8_t bat_end = read_battery_pct_safe();

    fire_buzzer_with_blanking(KX_BUZZER_FREQ_HZ, 120);

    uint32_t end_wall = kx_time_now_utc();

    kx_session_end_evt_t end_evt = {
        .session_id = s_active_session_id,
        .tib_end_ts = end_wall,
        .trigger = trigger,
        .battery_end_pct = bat_end,
    };

    /* Unlock wall-clock now so SYNC_BATCH can apply server_utc after closing file */
    kx_time_set_sleep_lock(false);
    transition_state(KX_STATE_SYNC_BATCH);

    esp_event_post_to(s_event_loop, KX_EVENTS, KX_EVT_SESSION_END,
                      &end_evt, sizeof(end_evt), pdMS_TO_TICKS(100));
    esp_event_post_to(s_event_loop, KX_EVENTS, KX_EVT_SYNC_REQUEST,
                      NULL, 0, pdMS_TO_TICKS(100));
}

static void handle_manual_sync_request(void) {
    if (s_state != KX_STATE_ACTIVE_UI) {
        ESP_LOGW(TAG, "Cannot start manual SYNC_BATCH while in state %s", kx_fsm_state_name(s_state));
        return;
    }
    set_no_light_sleep_lock(true);
    transition_state(KX_STATE_SYNC_BATCH);
    esp_event_post_to(s_event_loop, KX_EVENTS, KX_EVT_SYNC_REQUEST,
                      NULL, 0, pdMS_TO_TICKS(100));
}

static void handle_peek_start(void) {
    if (s_state != KX_STATE_SLEEP_MONITORING) return;
    set_no_light_sleep_lock(true);
    s_peek_active = true;
    esp_timer_stop(s_peek_timer);
    esp_timer_start_once(s_peek_timer, 5000000LL); /* 5.0 seconds */
    esp_event_post_to(s_event_loop, KX_EVENTS, KX_EVT_PEEK_START, NULL, 0, pdMS_TO_TICKS(50));
}

static void handle_peek_end(void) {
    if (!s_peek_active) return;
    s_peek_active = false;
    esp_event_post_to(s_event_loop, KX_EVENTS, KX_EVT_PEEK_END, NULL, 0, pdMS_TO_TICKS(50));
    if (s_state == KX_STATE_SLEEP_MONITORING) {
        set_no_light_sleep_lock(false);
    }
}

static void handle_alert_sos(const kx_alert_packet_t *in_pkt) {
    kx_fsm_state_t prev = s_state;
    set_no_light_sleep_lock(true);
    transition_state(KX_STATE_ALERT_SOS);

    kx_alert_packet_t pkt = *in_pkt;
    pkt.magic = KX_MAGIC_SESSION;
    pkt.proto_ver = KX_PROTO_VERSION;
    pkt.msg_type = KX_MSG_ALERT;
    pkt.device_id = kx_board_get_device_id();
    pkt.alert_ts = kx_time_now_utc();
    pkt.battery_pct = read_battery_pct_safe();
    kx_alert_packet_finalize_crc(&pkt);

    /* Triple urgent beep with blanking */
    for (int i = 0; i < 3; i++) {
        fire_buzzer_with_blanking(3200, 120);
        vTaskDelay(pdMS_TO_TICKS(80));
    }

    esp_event_post_to(s_event_loop, KX_EVENTS, KX_EVT_ALERT_TRIGGER,
                      &pkt, sizeof(pkt), pdMS_TO_TICKS(100));

    /* Return to prior operational plane after dispatching SOS */
    vTaskDelay(pdMS_TO_TICKS(300));
    if (prev == KX_STATE_SLEEP_MONITORING) {
        transition_state(KX_STATE_SLEEP_MONITORING);
        set_no_light_sleep_lock(false);
    } else if (prev == KX_STATE_SYNC_BATCH) {
        transition_state(KX_STATE_SYNC_BATCH);
    } else {
        transition_state(KX_STATE_ACTIVE_UI);
    }
}

static void handle_off_wrist(void) {
    if (s_state != KX_STATE_ACTIVE_UI || s_portal_active) return;
#if CONFIG_KX_MOCK_MODE
    ESP_LOGW(TAG, "[MOCK] OFF_WRIST_DEEP_SLEEP triggered! (In real PCB: LIS2DW12 WoM -> EXT1 GPIO7 Deep Sleep; skipped in MOCK_MODE to keep console alive)");
#elif !CONFIG_KX_OFF_WRIST_DEEP_SLEEP
    ESP_LOGI(TAG, "OFF_WRIST detected (>60s) -> CONFIG_KX_OFF_WRIST_DEEP_SLEEP=n, staying in ACTIVE_UI (USB-JTAG/Hotkey remain active)");
#else
    if (!kx_sys_fsm_is_acc_present()) {
        ESP_LOGW(TAG, "OFF_WRIST detected, but LIS2DW12 is absent -> skipping EXT1 Deep Sleep (GPIO39 cannot wake Deep Sleep)");
        return;
    }
    if (s_deep_sleep_eg != NULL) {
        xEventGroupClearBits(s_deep_sleep_eg, DEEP_SLEEP_ACK_PIPELINE | DEEP_SLEEP_ACK_UI);
    }
    transition_state(KX_STATE_OFF_WRIST_DEEP_SLEEP);
    /* Wait for sensor_acq_task (WoM + SHDN) & ui_task (ST7789/CST816T sleep) handshake */
    if (s_deep_sleep_eg != NULL) {
        EventBits_t ready = xEventGroupWaitBits(s_deep_sleep_eg,
                                                DEEP_SLEEP_ACK_PIPELINE | DEEP_SLEEP_ACK_UI,
                                                pdTRUE, pdTRUE, pdMS_TO_TICKS(1500));
        if ((ready & (DEEP_SLEEP_ACK_PIPELINE | DEEP_SLEEP_ACK_UI)) !=
            (DEEP_SLEEP_ACK_PIPELINE | DEEP_SLEEP_ACK_UI)) {
            ESP_LOGW(TAG, "Deep sleep ack timeout (bits=0x%02X) — proceeding cautiously", (unsigned)ready);
        }
    } else {
        vTaskDelay(pdMS_TO_TICKS(250));
    }

    /* Safety guard: if ACC_INT1 (GPIO7) is still HIGH after WoM settle, abort Deep Sleep
     * instead of entering an instant EXT1 wakeup reset loop! */
    if (gpio_get_level(KX_PIN_ACC_INT1) != 0) {
        ESP_LOGW(TAG, "ACC_INT1 (GPIO%d) is HIGH after WoM setup -> aborting Deep Sleep to prevent reset loop",
                 (int)KX_PIN_ACC_INT1);
        transition_state(KX_STATE_ACTIVE_UI);
        return;
    }

    /* CRITICAL GOTCHA: GPIO39 is NOT an RTC GPIO! Use GPIO7 (ACC_INT1) for EXT1 Deep Sleep wakeup! */
    rtc_gpio_pullup_dis(KX_PIN_ACC_INT1);
    rtc_gpio_pulldown_en(KX_PIN_ACC_INT1);
    esp_sleep_enable_ext1_wakeup(1ULL << KX_PIN_ACC_INT1, ESP_EXT1_WAKEUP_ANY_HIGH);
    esp_deep_sleep_start();
#endif
}

/* --- Callbacks pushing commands into sys_fsm_task queue --- */
static void hotkey_cb(kx_hotkey_action_t action, void *ctx) {
    (void)ctx;
    fsm_cmd_t cmd = {.type = FSM_CMD_HOTKEY, .u.hotkey = action};
    xQueueSend(s_cmd_queue, &cmd, 0);
}

static void peek_timer_cb(void *arg) {
    (void)arg;
    fsm_cmd_t cmd = {.type = FSM_CMD_PEEK_TIMEOUT};
    xQueueSend(s_cmd_queue, &cmd, 0);
}

static void rc_recal_timer_cb(void *arg) {
    (void)arg;
    fsm_cmd_t cmd = {.type = FSM_CMD_RC_RECAL_TICK};
    xQueueSend(s_cmd_queue, &cmd, 0);
}

static void bat_refresh_timer_cb(void *arg) {
    (void)arg;
    fsm_cmd_t cmd = {.type = FSM_CMD_BAT_REFRESH_TICK};
    xQueueSend(s_cmd_queue, &cmd, 0);
}

static void on_internal_kx_event(void *handler_arg, esp_event_base_t base,
                                 int32_t id, void *event_data) {
    (void)handler_arg;
    (void)base;
    fsm_cmd_t cmd = {0};
    if (id == KX_EVT_SYNC_DONE && event_data != NULL) {
        cmd.type = FSM_CMD_SYNC_DONE;
        cmd.u.sync_done = *(const kx_sync_done_evt_t *)event_data;
        xQueueSend(s_cmd_queue, &cmd, 0);
    } else if (id == KX_EVT_OFF_WRIST_DETECTED) {
        cmd.type = FSM_CMD_OFF_WRIST;
        xQueueSend(s_cmd_queue, &cmd, 0);
    } else if (id == KX_EVT_WIFI_PORTAL_STOP) {
        s_portal_active = false;
    }
}

#if (CONFIG_KX_ENABLE_SERIAL_CLI || CONFIG_KX_MOCK_MODE) && !CONFIG_KX_PM_LIGHT_SLEEP
/* Interactive Serial CLI over USB-JTAG (active in Mock mode OR HW bench mode when Light Sleep is OFF) */
static void serial_console_help(void) {
    printf("\n--- KxWatch Interactive Console (%s) ---\n"
           "  s : Toggle SLEEP_MONITORING (TIB_START / TIB_END -> SYNC_BATCH)\n"
           "  y : Force SYNC_BATCH now (upload pending .kxb + MQTT status/cmd)\n"
           "  p : Peek 5s (when in SLEEP_MONITORING)\n"
           "  a : Trigger ALERT_SOS (24B binary packet over MQTT QoS 1)\n"
           "  l : List & verify saved .kxb files on LittleFS\n"
           "  w : Toggle Wi-Fi Setup Portal (SoftAP KxWatch-Setup @ 192.168.4.1)\n"
           "  t : Print FSM state, Battery, RTC Time, Sensors, Thresholds\n"
           "  d : Run 5s Touch & I2C1 Diagnostic (scan 0x08..0x77 + TP_INT monitor)\n"
           "  x : Cycle Sensor Isolation (NORMAL -> MAX30102 SHDN -> ALL I2C0 PAUSED)\n"
           "  r : Toggle RAW PPG 50 Hz CSV Dump (for datalog/record_ppg_raw.py, 'q' stop)\n"
           "  u : Sync wall-clock to sample UTC (1795820400) [offline test]\n"
#if CONFIG_KX_MOCK_MODE
           "  1 : Mock Scenario -> AUTO_CYCLE (Wake->Sleep->WASO->Sleep)\n"
           "  2 : Mock Scenario -> FORCE_WAKE\n"
           "  3 : Mock Scenario -> FORCE_SLEEP\n"
           "  4 : Mock Scenario -> OFF_WRIST\n"
           "  5 : Mock Scenario -> CRITICAL_SPO2\n"
#endif
           "  h : Show this help menu\n"
           "---------------------------------------------\n",
#if CONFIG_KX_MOCK_MODE
           "MOCK_MODE"
#else
           "HW_LIVE_MODE"
#endif
    );
}

static void serial_console_task(void *arg) {
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(800));
    serial_console_help();

    while (1) {
        int ch = getchar();
        if (ch == EOF) {
            clearerr(stdin);
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        switch (ch) {
        case 's': case 'S':
            kx_sys_fsm_toggle_sleep(KX_TRIG_TOUCHSCREEN);
            break;
        case 'y': case 'Y':
            kx_sys_fsm_request_sync();
            break;
        case 'p': case 'P':
            kx_sys_fsm_request_peek();
            break;
        case 'a': case 'A':
            kx_sys_fsm_trigger_sos(KX_ALERT_SOS_BUTTON, 2, 720, 980, 3410);
            break;
#if CONFIG_KX_MOCK_MODE
        case '1': kx_mock_source_set_scenario(KX_MOCK_SCENARIO_AUTO_CYCLE);    break;
        case '2': kx_mock_source_set_scenario(KX_MOCK_SCENARIO_FORCE_WAKE);    break;
        case '3': kx_mock_source_set_scenario(KX_MOCK_SCENARIO_FORCE_SLEEP);   break;
        case '4': kx_mock_source_set_scenario(KX_MOCK_SCENARIO_OFF_WRIST);     break;
        case '5': kx_mock_source_set_scenario(KX_MOCK_SCENARIO_CRITICAL_SPO2); break;
#endif
        case 'l': case 'L':
            esp_event_post_to(s_event_loop, KX_EVENTS, KX_EVT_LIST_SESSIONS, NULL, 0, pdMS_TO_TICKS(50));
            break;
        case 'u': case 'U':
            kx_time_set_utc(1795820400UL);
            break;
        case 'w': case 'W':
            if (s_portal_active) {
                kx_sys_fsm_stop_wifi_portal();
            } else {
                kx_sys_fsm_start_wifi_portal();
            }
            break;
        case 't': case 'T': {
            if (s_state == KX_STATE_ACTIVE_UI && s_cmd_queue != NULL) {
                fsm_cmd_t bat_cmd = {.type = FSM_CMD_BAT_REFRESH_TICK};
                (void)xQueueSend(s_cmd_queue, &bat_cmd, pdMS_TO_TICKS(20));
                vTaskDelay(pdMS_TO_TICKS(35)); /* Wait for Single-Owner sys_fsm_task ADC sample */
            }
            uint32_t mv = 0;
            uint8_t pct = 0;
            kx_sys_fsm_get_cached_battery(&mv, &pct);
            uint32_t raw_mv = atomic_load(&s_cached_bat_raw_mv);
            uint32_t min_mv = atomic_load(&s_cached_bat_min_mv);
            bool chg = atomic_load(&s_cached_bat_chg);
            kx_alert_thresholds_t th;
            kx_sys_fsm_get_thresholds(&th);
            ESP_LOGI(TAG,
                     "STATUS | State=%s | Bat=%" PRIu32 "mV(%u%%, raw=%" PRIu32 "mV, min=%" PRIu32 "mV, chg=%d) | UTC=%" PRIu32 "(%s) | ACC=%s(INT1=%d) | "
                     "HOTKEY(GPIO39)=%d(irqs=%" PRIu32 ") | TP(GPIO8=%d, probed=%s@%lukHz) | "
                     "TH[HR %.0f..%.0f, SpO2<%.0f%%, T>%.1fC]",
                     kx_fsm_state_name(s_state), mv, (unsigned)pct, raw_mv, min_mv, chg ? 1 : 0,
                     kx_time_now_utc(), kx_time_is_synced() ? "SYNCED" : "UNSYNCED",
                     kx_sys_fsm_is_acc_present() ? "OK" : "BYPASSED",
                     gpio_get_level(KX_PIN_ACC_INT1),
                     gpio_get_level(KX_PIN_BTN_HOTKEY),
                     kx_hotkey_get_isr_count(),
                     gpio_get_level(KX_PIN_TP_INT),
                     kx_cst816t_is_probed() ? "OK" : "IDLE",
                     (unsigned long)(kx_cst816t_get_i2c_freq_hz() / 1000U),
                     th.hr_low_x10 / 10.0f, th.hr_high_x10 / 10.0f,
                     th.spo2_low_x10 / 10.0f, th.temp_high_x100 / 100.0f);
            kx_board_log_hardware_info();
            break;
        }
        case 'd': case 'D':
            esp_event_post_to(s_event_loop, KX_EVENTS, KX_EVT_UI_TOUCH_DIAG, NULL, 0, pdMS_TO_TICKS(50));
            break;
        case 'x': case 'X':
            esp_event_post_to(s_event_loop, KX_EVENTS, KX_EVT_SENSOR_ISOLATE_CYCLE, NULL, 0, pdMS_TO_TICKS(50));
            break;
        case 'r': case 'R': {
            uint8_t mode = 2U; /* toggle */
            esp_event_post_to(s_event_loop, KX_EVENTS, KX_EVT_RAW_PPG_DUMP_CTRL, &mode, sizeof(mode), pdMS_TO_TICKS(50));
            break;
        }
        case 'q': case 'Q': {
            uint8_t mode = 0U; /* stop raw dump */
            esp_event_post_to(s_event_loop, KX_EVENTS, KX_EVT_RAW_PPG_DUMP_CTRL, &mode, sizeof(mode), pdMS_TO_TICKS(50));
            break;
        }
        case 'h': case 'H': case '?':
            serial_console_help();
            break;
        default:
            break;
        }
    }
}
#endif

static void sys_fsm_task(void *arg) {
    (void)arg;
    ESP_LOGI(TAG, "sys_fsm_task running on Core %d (Prio %u)",
             xPortGetCoreID(), (unsigned)uxTaskPriorityGet(NULL));

    fsm_cmd_t cmd;
    while (1) {
        /* Strictly Tickless-Safe: blocks indefinitely until an event arrives */
        if (xQueueReceive(s_cmd_queue, &cmd, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        switch (cmd.type) {
        case FSM_CMD_HOTKEY:
            switch (cmd.u.hotkey) {
            case KX_HOTKEY_SHORT_PRESS:
                ESP_LOGI(TAG, "Hotkey SHORT_PRESS in %s", kx_fsm_state_name(s_state));
                if (s_state == KX_STATE_SLEEP_MONITORING) {
                    handle_peek_start();
                } else if (s_state == KX_STATE_ACTIVE_UI) {
                    esp_event_post_to(s_event_loop, KX_EVENTS, KX_EVT_UI_SCREEN_TOGGLE,
                                      NULL, 0, pdMS_TO_TICKS(50));
                }
                break;
            case KX_HOTKEY_HOLD_2S:
                ESP_LOGI(TAG, "Hotkey HOLD_2S in %s -> Toggle Sleep", kx_fsm_state_name(s_state));
                if (s_state == KX_STATE_SLEEP_MONITORING) {
                    exit_sleep_to_sync(KX_TRIG_HOTKEY);
                } else if (s_state == KX_STATE_ACTIVE_UI) {
                    enter_sleep_monitoring(KX_TRIG_HOTKEY);
                }
                break;
            case KX_HOTKEY_HOLD_5S:
            case KX_HOTKEY_TRIPLE_CLICK: {
                ESP_LOGW(TAG, "Hotkey %s -> ALERT_SOS",
                         (cmd.u.hotkey == KX_HOTKEY_HOLD_5S) ? "HOLD_5S" : "TRIPLE_CLICK");
                kx_alert_packet_t pkt = {
                    .alert_type = KX_ALERT_SOS_BUTTON,
                    .severity = 2,
                    .hr_x10 = KX_INVALID_U16,
                    .spo2_x10 = KX_INVALID_U16,
                    .temp_c_x100 = KX_INVALID_I16,
                };
                handle_alert_sos(&pkt);
                break;
            }
            default:
                break;
            }
            break;

        case FSM_CMD_TOGGLE_SLEEP:
            if (s_state == KX_STATE_SLEEP_MONITORING) {
                exit_sleep_to_sync(cmd.u.trigger);
            } else if (s_state == KX_STATE_ACTIVE_UI) {
                enter_sleep_monitoring(cmd.u.trigger);
            }
            break;

        case FSM_CMD_START_SLEEP:
            if (s_state == KX_STATE_ACTIVE_UI) {
                enter_sleep_monitoring(cmd.u.trigger);
            }
            break;

        case FSM_CMD_STOP_SLEEP:
            if (s_state == KX_STATE_SLEEP_MONITORING) {
                exit_sleep_to_sync(cmd.u.trigger);
            }
            break;

        case FSM_CMD_REQUEST_SYNC:
            handle_manual_sync_request();
            break;

        case FSM_CMD_PEEK_REQUEST:
            handle_peek_start();
            break;

        case FSM_CMD_PEEK_TIMEOUT:
            handle_peek_end();
            break;

        case FSM_CMD_RC_RECAL_TICK:
            if (s_state == KX_STATE_SLEEP_MONITORING) {
                kx_time_recalibrate_rc();
            }
            break;

        case FSM_CMD_BAT_REFRESH_TICK:
            if (s_state == KX_STATE_ACTIVE_UI) {
                (void)read_battery_pct_safe();
            }
            break;

        case FSM_CMD_SYNC_DONE:
            ESP_LOGI(TAG, "SYNC_DONE (ok=%d, session=%" PRIu32 ", epochs=%u, server_utc=%" PRIu32 ")",
                     cmd.u.sync_done.success, cmd.u.sync_done.session_id,
                     (unsigned)cmd.u.sync_done.accepted_epochs, cmd.u.sync_done.server_utc);
            if (cmd.u.sync_done.server_utc >= KX_TIME_VALID_EPOCH_MIN) {
                kx_time_set_utc(cmd.u.sync_done.server_utc);
            }
            if (s_state == KX_STATE_SYNC_BATCH) {
                transition_state(KX_STATE_ACTIVE_UI);
            }
            break;

        case FSM_CMD_ALERT_SOS:
            handle_alert_sos(&cmd.u.alert);
            break;

        case FSM_CMD_RING_BUZZER:
            ESP_LOGI(TAG, "Remote locator beep (ring_buzzer)");
            fire_buzzer_with_blanking(KX_BUZZER_FREQ_HZ, 180);
            vTaskDelay(pdMS_TO_TICKS(100));
            fire_buzzer_with_blanking(KX_BUZZER_FREQ_HZ, 180);
            break;

        case FSM_CMD_OFF_WRIST:
            handle_off_wrist();
            break;

        case FSM_CMD_PORTAL_START:
            if (s_state == KX_STATE_ACTIVE_UI && !s_portal_active) {
                s_portal_active = true;
                set_no_light_sleep_lock(true);
                esp_event_post_to(s_event_loop, KX_EVENTS, KX_EVT_WIFI_PORTAL_START,
                                  NULL, 0, pdMS_TO_TICKS(100));
            }
            break;

        case FSM_CMD_PORTAL_STOP:
            if (s_portal_active) {
                s_portal_active = false;
                kx_portal_done_evt_t done = {.saved = false};
                esp_event_post_to(s_event_loop, KX_EVENTS, KX_EVT_WIFI_PORTAL_STOP,
                                  &done, sizeof(done), pdMS_TO_TICKS(100));
            }
            break;
        }
    }
}

esp_err_t kx_sys_fsm_init(void) {
    /* Configure ESP32-S3 Power Management */
#if CONFIG_PM_ENABLE
    esp_pm_config_t pm_cfg = {
        .max_freq_mhz = 240,
        .min_freq_mhz = 40,
#if CONFIG_KX_PM_LIGHT_SLEEP
        .light_sleep_enable = true,
#else
        .light_sleep_enable = false,
#endif
    };
    esp_err_t pm_err = esp_pm_configure(&pm_cfg);
    if (pm_err != ESP_OK) {
        ESP_LOGW(TAG, "esp_pm_configure returned %s", esp_err_to_name(pm_err));
    }
    esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "kx_fsm_no_ls", &s_pm_no_ls_lock);
    esp_pm_lock_create(ESP_PM_APB_FREQ_MAX, 0, "kx_fsm_apb_max", &s_pm_apb_lock);
    set_no_light_sleep_lock(true); /* Held in ACTIVE_UI (keeps APB=80MHz stable for I2C1/SPI2/LVGL) */
#endif

    esp_event_loop_args_t loop_args = {
        .queue_size = 16,
        .task_name = "kx_evt_loop",
        .task_priority = 6,
        .task_stack_size = 3072,
        .task_core_id = 0,
    };
    esp_err_t err = esp_event_loop_create(&loop_args, &s_event_loop);
    if (err != ESP_OK) return err;

    s_cmd_queue = xQueueCreate(16, sizeof(fsm_cmd_t));
    if (s_cmd_queue == NULL) return ESP_ERR_NO_MEM;

    s_deep_sleep_eg = xEventGroupCreate();
    if (s_deep_sleep_eg == NULL) return ESP_ERR_NO_MEM;

    /* Seed initial cached battery voltage under Single-Owner sys_fsm */
    (void)read_battery_pct_safe();

    esp_event_handler_register_with(s_event_loop, KX_EVENTS, KX_EVT_SYNC_DONE,
                                    on_internal_kx_event, NULL);
    esp_event_handler_register_with(s_event_loop, KX_EVENTS, KX_EVT_OFF_WRIST_DETECTED,
                                    on_internal_kx_event, NULL);
    esp_event_handler_register_with(s_event_loop, KX_EVENTS, KX_EVT_WIFI_PORTAL_STOP,
                                    on_internal_kx_event, NULL);

    esp_timer_create_args_t peek_args = {.callback = peek_timer_cb, .name = "kx_peek_tmr"};
    esp_timer_create(&peek_args, &s_peek_timer);

    esp_timer_create_args_t recal_args = {.callback = rc_recal_timer_cb, .name = "kx_rc_recal"};
    esp_timer_create(&recal_args, &s_rc_recal_timer);

    esp_timer_create_args_t bat_args = {.callback = bat_refresh_timer_cb, .name = "kx_bat_tmr"};
    esp_timer_create(&bat_args, &s_bat_refresh_timer);
    if (s_bat_refresh_timer != NULL) {
        esp_timer_start_periodic(s_bat_refresh_timer, KX_BAT_REFRESH_PERIOD_US);
    }

    kx_time_init();
    kx_buzzer_init();
    kx_hotkey_init(hotkey_cb, NULL);
    return ESP_OK;
}

esp_err_t kx_sys_fsm_start(void) {
    /* Core 0, Priority 6, Stack 4 KB (per docs/05_firmware_architecture.md) */
    BaseType_t ok = xTaskCreatePinnedToCore(sys_fsm_task, "sys_fsm_task", 4096, NULL, 6, NULL, 0);
    if (ok != pdPASS) return ESP_ERR_NO_MEM;

#if (CONFIG_KX_ENABLE_SERIAL_CLI || CONFIG_KX_MOCK_MODE) && !CONFIG_KX_PM_LIGHT_SLEEP
    /* Low-priority console helper on Core 1 for interactive bench testing over USB-JTAG */
    xTaskCreatePinnedToCore(serial_console_task, "kx_serial_cli", 4096, NULL, 1, NULL, 1);
#endif
    return ESP_OK;
}

kx_fsm_state_t kx_sys_fsm_get_state(void) {
    return s_state;
}

esp_err_t kx_sys_fsm_toggle_sleep(kx_tib_trigger_t trigger) {
    if (s_cmd_queue == NULL) return ESP_ERR_INVALID_STATE;
    fsm_cmd_t cmd = {.type = FSM_CMD_TOGGLE_SLEEP, .u.trigger = trigger};
    return (xQueueSend(s_cmd_queue, &cmd, pdMS_TO_TICKS(50)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t kx_sys_fsm_start_sleep(kx_tib_trigger_t trigger) {
    if (s_cmd_queue == NULL) return ESP_ERR_INVALID_STATE;
    fsm_cmd_t cmd = {.type = FSM_CMD_START_SLEEP, .u.trigger = trigger};
    return (xQueueSend(s_cmd_queue, &cmd, pdMS_TO_TICKS(50)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t kx_sys_fsm_stop_sleep(kx_tib_trigger_t trigger) {
    if (s_cmd_queue == NULL) return ESP_ERR_INVALID_STATE;
    fsm_cmd_t cmd = {.type = FSM_CMD_STOP_SLEEP, .u.trigger = trigger};
    return (xQueueSend(s_cmd_queue, &cmd, pdMS_TO_TICKS(50)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t kx_sys_fsm_request_sync(void) {
    if (s_cmd_queue == NULL) return ESP_ERR_INVALID_STATE;
    fsm_cmd_t cmd = {.type = FSM_CMD_REQUEST_SYNC};
    return (xQueueSend(s_cmd_queue, &cmd, pdMS_TO_TICKS(50)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t kx_sys_fsm_request_peek(void) {
    if (s_cmd_queue == NULL) return ESP_ERR_INVALID_STATE;
    fsm_cmd_t cmd = {.type = FSM_CMD_PEEK_REQUEST};
    return (xQueueSend(s_cmd_queue, &cmd, pdMS_TO_TICKS(50)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t kx_sys_fsm_trigger_sos(kx_alert_type_t type, uint8_t severity,
                                 uint16_t hr_x10, uint16_t spo2_x10, int16_t temp_c_x100) {
    if (s_cmd_queue == NULL) return ESP_ERR_INVALID_STATE;
    fsm_cmd_t cmd = {
        .type = FSM_CMD_ALERT_SOS,
        .u.alert = {
            .alert_type = (uint8_t)type,
            .severity = severity,
            .hr_x10 = hr_x10,
            .spo2_x10 = spo2_x10,
            .temp_c_x100 = temp_c_x100,
        },
    };
    return (xQueueSend(s_cmd_queue, &cmd, pdMS_TO_TICKS(50)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t kx_sys_fsm_ring_buzzer(void) {
    if (s_cmd_queue == NULL) return ESP_ERR_INVALID_STATE;
    fsm_cmd_t cmd = {.type = FSM_CMD_RING_BUZZER};
    return (xQueueSend(s_cmd_queue, &cmd, pdMS_TO_TICKS(50)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t kx_sys_fsm_start_wifi_portal(void) {
    if (s_cmd_queue == NULL) return ESP_ERR_INVALID_STATE;
    fsm_cmd_t cmd = {.type = FSM_CMD_PORTAL_START};
    return (xQueueSend(s_cmd_queue, &cmd, pdMS_TO_TICKS(50)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t kx_sys_fsm_stop_wifi_portal(void) {
    if (s_cmd_queue == NULL) return ESP_ERR_INVALID_STATE;
    fsm_cmd_t cmd = {.type = FSM_CMD_PORTAL_STOP};
    return (xQueueSend(s_cmd_queue, &cmd, pdMS_TO_TICKS(50)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}
