#pragma once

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

/* Internal shared accessors between acq and dsp tasks */
QueueHandle_t kx_pipeline_get_sensor_queue(void);
void kx_pipeline_request_temp_trigger(void);
void kx_pipeline_request_temp_read(void);

#ifdef __cplusplus
}
#endif
