#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "kx_sensor_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MAX30102_PART_ID_REG    0xFF
#define MAX30102_PART_ID_VAL    0x15

esp_err_t kx_max30102_init(i2c_master_bus_handle_t bus);
esp_err_t kx_max30102_read_part_id(uint8_t *out_id);
/** Configure 50 Hz Red+IR, 18-bit ADC, FIFO A_FULL watermark=25 -> PPG_INT */
esp_err_t kx_max30102_config_sleep_fifo(uint8_t led_red_pa, uint8_t led_ir_pa);
/** Update Red & IR LED pulse amplitudes in-place without resetting FIFO (for glitch-free AGC) */
esp_err_t kx_max30102_set_led_pa(uint8_t led_red_pa, uint8_t led_ir_pa);
/** Put MAX30102 into hardware shutdown (~0.7 uA) or wake it up */
esp_err_t kx_max30102_set_shutdown(bool enable);
/** Burst-read available Red+IR samples from FIFO */
esp_err_t kx_max30102_read_fifo(kx_ppg_sample_t *out, uint16_t max_samples, uint16_t *out_count);

#ifdef __cplusplus
}
#endif
