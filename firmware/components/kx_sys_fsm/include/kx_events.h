#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_event.h"
#include "kx_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

ESP_EVENT_DECLARE_BASE(KX_EVENTS);

typedef enum {
    KX_STATE_ACTIVE_UI = 0,
    KX_STATE_SLEEP_MONITORING,
    KX_STATE_SYNC_BATCH,
    KX_STATE_ALERT_SOS,
    KX_STATE_OFF_WRIST_DEEP_SLEEP,
} kx_fsm_state_t;

typedef enum {
    KX_EVT_STATE_CHANGED = 0,   /* Payload: kx_state_change_evt_t */
    KX_EVT_SESSION_START,       /* Payload: kx_session_start_evt_t */
    KX_EVT_SESSION_END,         /* Payload: kx_session_end_evt_t */
    KX_EVT_EPOCH_READY,         /* Payload: kx_epoch_record_t */
    KX_EVT_PEEK_START,          /* Payload: none (UI wakes at 15% for 5s) */
    KX_EVT_PEEK_END,            /* Payload: none (UI sleeps & blocks portMAX_DELAY) */
    KX_EVT_SYNC_REQUEST,        /* Payload: none */
    KX_EVT_SYNC_DONE,           /* Payload: kx_sync_done_evt_t */
    KX_EVT_ALERT_TRIGGER,       /* Payload: kx_alert_packet_t */
    KX_EVT_OFF_WRIST_DETECTED,  /* Payload: none (off-wrist > 60s in ACTIVE_UI) */
    KX_EVT_LIST_SESSIONS,       /* Payload: none (diagnostic dump of LittleFS .kxb) */
    KX_EVT_WIFI_PORTAL_START,   /* Payload: none (start SoftAP 192.168.4.1 setup portal) */
    KX_EVT_WIFI_PORTAL_STOP,    /* Payload: kx_portal_done_evt_t */
    KX_EVT_UI_SCREEN_TOGGLE,    /* Payload: none (Hotkey short-press in ACTIVE_UI wakes/sleeps LCD) */
    KX_EVT_UI_TOUCH_DIAG,       /* Payload: none (Run 5s I2C1 + TP_INT touch diagnostic on ui_task) */
    KX_EVT_SENSOR_ISOLATE_CYCLE,/* Payload: none (Cycle I2C0 isolation: NORMAL -> PPG_SHDN -> ALL_PAUSED) */
    KX_EVT_HR_LOG_READY,        /* Payload: kx_hr_log_record_t (1-min HR log from Tab 2 Live HR mode) */
    KX_EVT_RAW_PPG_DUMP_CTRL,   /* Payload: uint8_t (0=stop, 1=start, 2=toggle 50 Hz PPG_RAW CSV dump) */
} kx_event_id_t;

typedef struct {
    kx_fsm_state_t old_state;
    kx_fsm_state_t new_state;
} kx_state_change_evt_t;

typedef struct {
    uint32_t session_id;
    uint32_t tib_start_ts;
    int64_t  start_mono_us;
    kx_tib_trigger_t trigger;
    uint8_t  battery_start_pct;
    uint8_t  header_flags;
} kx_session_start_evt_t;

typedef struct {
    uint32_t session_id;
    uint32_t tib_end_ts;
    kx_tib_trigger_t trigger;
    uint8_t  battery_end_pct;
} kx_session_end_evt_t;

typedef struct {
    bool     success;
    uint32_t session_id;
    uint16_t accepted_epochs;
    uint32_t server_utc;
} kx_sync_done_evt_t;

typedef struct {
    bool saved;
    char ssid[33];
} kx_portal_done_evt_t;

#define KX_HR_LOG_FLAG_TIME_SYNCED  (1U << 0)
#define KX_HR_LOG_FLAG_WEARING      (1U << 1)

/** 1-minute cardiovascular log emitted while in Tab 2 Dedicated Live HR mode (16 bytes) */
typedef struct {
    uint32_t recorded_at_utc;   /* Wall UTC timestamp (or uptime s if !time_synced) */
    uint16_t hr_bpm_x10;        /* Mean HR over 1-min window (bpm * 10) */
    uint16_t hr_min_x10;        /* Min HR in window (bpm * 10) */
    uint16_t hr_max_x10;        /* Max HR in window (bpm * 10) */
    uint16_t sample_count;      /* Number of valid live HR samples in window */
    uint8_t  sqi_avg;           /* Average PPG SQI (0-100) */
    uint8_t  flags;             /* KX_HR_LOG_FLAG_* */
    uint16_t reserved;
} kx_hr_log_record_t;

const char *kx_fsm_state_name(kx_fsm_state_t state);

/** Get KxWatch dedicated esp_event_loop handle */
esp_event_loop_handle_t kx_events_get_loop(void);

/**
 * @brief Buzzer cross-talk blanking window (atomic).
 *        sys_fsm_task calls arm() BEFORE firing buzzer; dsp_epoch_task checks is_blanked().
 */
void kx_buzzer_blank_arm(uint32_t buzzer_duration_ms);
bool kx_buzzer_is_blanked(int64_t now_us);

#ifdef __cplusplus
}
#endif
