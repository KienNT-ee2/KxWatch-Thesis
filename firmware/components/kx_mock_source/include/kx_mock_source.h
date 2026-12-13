#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "kx_sensor_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KX_MOCK_SCENARIO_AUTO_CYCLE = 0, /* Cycles Wake -> Sleep Onset -> Deep Sleep -> Brief Wake */
    KX_MOCK_SCENARIO_FORCE_WAKE,     /* Active wrist movement, HR ~78 bpm, Temp ~33.0 C */
    KX_MOCK_SCENARIO_FORCE_SLEEP,    /* Still wrist, HR ~58 bpm + high HRV, Temp ~34.3 C */
    KX_MOCK_SCENARIO_OFF_WRIST,      /* IR proximity < threshold, flat ACC = 1.0g */
    KX_MOCK_SCENARIO_CRITICAL_SPO2,  /* Wearing OK, SpO2 drops ~86% -> triggers alert check */
} kx_mock_scenario_t;

esp_err_t kx_mock_source_init(void);
void kx_mock_source_reset_session(void);
void kx_mock_source_set_scenario(kx_mock_scenario_t scenario);
kx_mock_scenario_t kx_mock_source_get_scenario(void);
const char *kx_mock_source_get_phase_name(void);

/** Same burst-read semantics as kx_lis2dw12_read_fifo (25 samples @ 25 Hz = 1.0s) */
esp_err_t kx_mock_source_read_acc_batch(kx_sensor_batch_t *out_batch, uint16_t count);

/** Same burst-read semantics as kx_max30102_read_fifo (25 samples @ 50 Hz = 0.5s) */
esp_err_t kx_mock_source_read_ppg_batch(kx_sensor_batch_t *out_batch, uint16_t count);

/** Same One-Shot read semantics as kx_tmp117_read_temp_c (1 sample / epoch) */
esp_err_t kx_mock_source_read_temp_batch(kx_sensor_batch_t *out_batch);

#ifdef __cplusplus
}
#endif
