#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "kx_events.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Dynamic physiological alert thresholds (configurable via MQTT cmd `set_thresholds`) */
typedef struct {
    uint16_t hr_high_x10;     /* Default 1300 (130.0 bpm) */
    uint16_t hr_low_x10;      /* Default  420 ( 42.0 bpm) */
    uint16_t spo2_low_x10;    /* Default  880 ( 88.0 %)   */
    int16_t  temp_high_x100;  /* Default 3800 ( 38.00 C)  */
} kx_alert_thresholds_t;

/** Initialize Control Plane (esp_event_loop, PM locks, kx_time, Buzzer, Hotkey) */
esp_err_t kx_sys_fsm_init(void);

/** Start sys_fsm_task (Core 0, Prio 6, 4 KB stack) */
esp_err_t kx_sys_fsm_start(void);

/** Get current FSM state */
kx_fsm_state_t kx_sys_fsm_get_state(void);

/** Trigger Sleep Toggle (TIB_START / TIB_END) programmatically or from UI/CLI */
esp_err_t kx_sys_fsm_toggle_sleep(kx_tib_trigger_t trigger);

/** Idempotent Start / Stop Sleep commands (safe for MQTT QoS 1 redelivery) */
esp_err_t kx_sys_fsm_start_sleep(kx_tib_trigger_t trigger);
esp_err_t kx_sys_fsm_stop_sleep(kx_tib_trigger_t trigger);

/** Request immediate SYNC_BATCH to flush pending .kxb backlog & check MQTT cmd */
esp_err_t kx_sys_fsm_request_sync(void);

/** Trigger Peek 5s when in SLEEP_MONITORING */
esp_err_t kx_sys_fsm_request_peek(void);

/** Trigger manual or physiological SOS Alert */
esp_err_t kx_sys_fsm_trigger_sos(kx_alert_type_t type, uint8_t severity,
                                 uint16_t hr_x10, uint16_t spo2_x10, int16_t temp_c_x100);

/** Trigger locator double-beep on Buzzer (Single-Owner + 2s blanking) */
esp_err_t kx_sys_fsm_ring_buzzer(void);

/** Start/stop on-demand SoftAP Wi-Fi Setup Portal (only allowed in ACTIVE_UI) */
esp_err_t kx_sys_fsm_start_wifi_portal(void);
esp_err_t kx_sys_fsm_stop_wifi_portal(void);

/** Thread-safe physiological threshold accessors */
void kx_sys_fsm_get_thresholds(kx_alert_thresholds_t *out);
void kx_sys_fsm_set_thresholds(const kx_alert_thresholds_t *in);

/** Runtime ACC sensor presence flag (set by sensor_acq_task; guards EXT1 Deep Sleep) */
void kx_sys_fsm_set_acc_present(bool present);
bool kx_sys_fsm_is_acc_present(void);

/** Thread-safe cached battery reading (Single-Owner BAT_ADC owned by sys_fsm_task) */
void kx_sys_fsm_get_cached_battery(uint32_t *out_mv, uint8_t *out_pct);

/** Deep Sleep preparation handshake acks from Data Plane & UI Plane */
void kx_sys_fsm_ack_deep_sleep_pipeline(void);
void kx_sys_fsm_ack_deep_sleep_ui(void);

#ifdef __cplusplus
}
#endif
