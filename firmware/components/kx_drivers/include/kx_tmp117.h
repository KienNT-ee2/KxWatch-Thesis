#pragma once

#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TMP117_DEVICE_ID_REG    0x0F
#define TMP117_DEVICE_ID_VAL    0x0117

esp_err_t kx_tmp117_init(i2c_master_bus_handle_t bus);
esp_err_t kx_tmp117_read_device_id(uint16_t *out_id);
/** Put TMP117 in Shutdown mode (~150 nA) */
esp_err_t kx_tmp117_shutdown(void);
/** Trigger One-Shot conversion (call at sec 28 of epoch) */
esp_err_t kx_tmp117_trigger_oneshot(void);
/** Read last converted temperature in Celsius (call at sec 29 of epoch) */
esp_err_t kx_tmp117_read_temp_c(float *out_temp_c);

#ifdef __cplusplus
}
#endif
