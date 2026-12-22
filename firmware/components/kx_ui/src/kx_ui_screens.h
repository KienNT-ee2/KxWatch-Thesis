#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "kx_events.h"
#include "kx_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KX_UI_VIEW_ACTIVE = 0,
    KX_UI_VIEW_COUNTDOWN,
    KX_UI_VIEW_PEEK,
    KX_UI_VIEW_SYNC,
    KX_UI_VIEW_SOS,
    KX_UI_VIEW_PORTAL,
} kx_ui_view_t;

typedef struct {
    /* Clock */
    uint32_t wall_utc;
    bool     time_synced;

    /* Battery & Device */
    uint32_t bat_mv;
    uint8_t  bat_pct;
    uint32_t device_id;

    /* Latest physiological vitals (KX_INVALID_* if unavailable) */
    uint16_t hr_x10;
    uint16_t spo2_x10;
    int16_t  temp_c_x100;
    uint8_t  ppg_sqi;
    uint8_t  epoch_flags;
    uint8_t  edge_sleep_prob;

    /* Sleep session state */
    bool     in_sleep_session;
    int64_t  sleep_start_mono_us;
    uint16_t session_epochs;

    /* Last sync status */
    bool     has_sync_result;
    bool     last_sync_ok;
    uint16_t last_sync_epochs;
    char     wifi_ssid[33];

    /* Latest SOS alert payload */
    kx_alert_packet_t last_alert;
} kx_ui_model_t;

/** Create all LVGL screens & widgets once during ui_task startup */
void kx_ui_screens_init(void);

/** Switch active screen view */
void kx_ui_screens_show(kx_ui_view_t view);

/** Get currently displayed screen view */
kx_ui_view_t kx_ui_screens_current_view(void);

/** Refresh screen widgets with latest live model data */
void kx_ui_screens_update(const kx_ui_model_t *m);

/** Push a new Heart Rate point (bpm) onto the Vitals sparkline chart */
void kx_ui_screens_push_hr_point(float hr_bpm);

/** Update countdown / hold timers; call periodically from ui_task while screen is ON */
void kx_ui_screens_tick(void);

/** True if user dismissed SOS overlay via Hold-1s Cancel */
bool kx_ui_screens_consume_sos_dismissed(void);

#ifdef __cplusplus
}
#endif
