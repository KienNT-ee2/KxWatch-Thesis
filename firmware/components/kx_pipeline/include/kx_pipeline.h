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

/** Thread-safe snapshot of latest sensor vitals (for MQTT status / remote SOS) */
typedef struct {
    bool     wearing;
    bool     hr_valid;
    bool     spo2_valid;
    bool     temp_valid;
    uint16_t hr_x10;
    uint16_t spo2_x10;
    int16_t  temp_c_x100;
    uint8_t  sqi;
} kx_latest_vitals_t;

/** Read latest sensor vitals snapshot safely across tasks */
void kx_pipeline_get_latest_vitals(kx_latest_vitals_t *out);

/* Internal shared accessors between acq and dsp tasks */
QueueHandle_t kx_pipeline_get_sensor_queue(void);
void kx_pipeline_request_temp_trigger(void);
void kx_pipeline_request_temp_read(void);

#ifdef __cplusplus
}
#endif
