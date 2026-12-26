#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool touched;
    uint8_t gesture;
    uint16_t x;
    uint16_t y;
} kx_touch_point_t;

esp_err_t kx_cst816t_init(i2c_master_bus_handle_t bus);
esp_err_t kx_cst816t_read_chip_id(uint8_t *out_id);
esp_err_t kx_cst816t_read_point(kx_touch_point_t *out_pt);
/** Put CST816T into Deep Sleep (Reg 0xE5 = 0x03) during OFF_WRIST_DEEP_SLEEP */
esp_err_t kx_cst816t_enter_sleep(void);
/** Diagnostics: whether ChipID probe succeeded and active I2C1 frequency in Hz */
bool kx_cst816t_is_probed(void);
uint32_t kx_cst816t_get_i2c_freq_hz(void);

#ifdef __cplusplus
}
#endif
