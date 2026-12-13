#pragma once

#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "kx_sensor_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LIS2DW12_WHO_AM_I_REG   0x0F
#define LIS2DW12_WHO_AM_I_VAL   0x44

esp_err_t kx_lis2dw12_init(i2c_master_bus_handle_t bus);
esp_err_t kx_lis2dw12_read_who_am_i(uint8_t *out_id);
/** Configure 25 Hz Low-Power Mode 2, +/-4g, FIFO Stream watermark=25 -> INT1 */
esp_err_t kx_lis2dw12_config_sleep_fifo(uint8_t watermark);
/** Configure 12.5 Hz LP Mode 1 Wake-on-Motion -> INT1 (GPIO7 EXT1 Deep Sleep wakeup) */
esp_err_t kx_lis2dw12_config_wake_on_motion(uint8_t threshold_lsb);
/** Read all available samples from hardware FIFO (up to max_samples) */
esp_err_t kx_lis2dw12_read_fifo(kx_acc_sample_t *out, uint16_t max_samples, uint16_t *out_count);
/** Read single XYZ sample (for bring-up) */
esp_err_t kx_lis2dw12_read_single(kx_acc_sample_t *out);

#ifdef __cplusplus
}
#endif
