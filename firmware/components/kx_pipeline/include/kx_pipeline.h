#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "kx_protocol.h"
#include "kx_sensor_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*kx_epoch_sink_cb_t)(const kx_epoch_record_t *rec);

/** Initialize pipeline queues and register event handlers */
esp_err_t kx_pipeline_init(void);

/** Register downstream epoch consumer callback (owned by kx_storage_sync) */
void kx_pipeline_set_epoch_sink(kx_epoch_sink_cb_t sink_cb);

/** Start sensor_acq_task (Core 0, Prio 7) and dsp_epoch_task (Core 0, Prio 5) */
esp_err_t kx_pipeline_start(void);

/** Runtime sensor presence queries (safe across tasks; always true in MOCK_MODE) */
bool kx_pipeline_has_acc_sensor(void);
bool kx_pipeline_has_ppg_sensor(void);
bool kx_pipeline_has_temp_sensor(void);

/** Dedicated measurement focus modes (selected from UI Tab 2 menu for clean isolated measurements) */
typedef enum {
    KX_MEAS_MODE_NORMAL = 0, /**< Watchface / Sleep: normal multi-sensor pipeline */
    KX_MEAS_MODE_HR,         /**< Dedicated Live HR: MAX30102 + LIS2DW12 active, TMP117 shutdown */
    KX_MEAS_MODE_SPO2,       /**< Dedicated On-Demand SpO2: High-SNR balanced Red/IR AGC + LIS2DW12, TMP117 shutdown */
    KX_MEAS_MODE_TEMP,       /**< Dedicated Body Temp: MAX30102 hardware shutdown (0 LED heat), TMP117 1Hz continuous */
} kx_meas_mode_t;

/** On-demand 15-second SpO2 spot-check state (SpO2 is measured ONLY when user taps Tab 2 -> Blood Oxygen) */
typedef enum {
    KX_SPO2_SPOT_IDLE = 0,   /**< Idle; showing last completed spot-check SpO2 (or -- if never measured) */
    KX_SPO2_SPOT_MEASURING,  /**< Active 15s spot-check collecting clean in-phase R samples */
    KX_SPO2_SPOT_HOLD_STILL, /**< Spot-check paused because wrist moved (acc >= 40 mg), saturated, or off-wrist */
    KX_SPO2_SPOT_DONE,       /**< Spot-check finished cleanly; final median SpO2 latched */
    KX_SPO2_SPOT_FAILED,     /**< Timed out without enough clean samples */
} kx_spo2_spot_state_t;

/** Switch dedicated sensor measurement mode (thread-safe; I2C0 remains single-owner in sensor_acq_task) */
void kx_pipeline_set_meas_mode(kx_meas_mode_t mode);

/** Get currently active measurement mode (thread-safe) */
kx_meas_mode_t kx_pipeline_get_meas_mode(void);

/** Start a fresh 15-second on-demand SpO2 spot-check measurement (called when user opens Tab 2 -> SpO2) */
void kx_pipeline_start_spo2_spot(void);

/** Cancel any active on-demand SpO2 spot-check and restore normal sensor mode (keeps last DONE value) */
void kx_pipeline_cancel_spo2_spot(void);

/** Thread-safe snapshot of latest sensor vitals (for UI, MQTT status & remote SOS) */
typedef struct {
    bool                 wearing;
    bool                 hr_valid;
    bool                 spo2_valid;
    bool                 temp_valid;
    bool                 saturated;
    bool                 motion_masked;
    uint16_t             hr_x10;
    uint16_t             spo2_x10;
    int16_t              temp_c_x100;
    uint16_t             acc_dyn_mg;
    uint16_t             pi_x100;
    uint16_t             r_x1000;
    uint8_t              coh_pct;
    uint8_t              sqi;
    kx_spo2_spot_state_t spo2_spot_state;
    uint8_t              spo2_spot_progress_pct;
    uint8_t              spo2_spot_rem_sec;
    uint8_t              spo2_spot_samples;
} kx_latest_vitals_t;

/** Read latest sensor vitals snapshot safely across tasks */
void kx_pipeline_get_latest_vitals(kx_latest_vitals_t *out);

/** Read current MAX30102 Red & IR LED pulse amplitudes (thread-safe snapshot for diagnostics) */
void kx_pipeline_get_led_pa(uint8_t *out_red, uint8_t *out_ir);

/* Internal shared accessors between acq and dsp tasks */
QueueHandle_t kx_pipeline_get_sensor_queue(void);
void kx_pipeline_request_temp_trigger(void);
void kx_pipeline_request_temp_read(void);

#ifdef __cplusplus
}
#endif
