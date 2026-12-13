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
/** Put CST816T into Deep Sleep (Reg 0xE5 = 0x03) during SLEEP_MONITORING */
esp_err_t kx_cst816t_enter_sleep(void);

#ifdef __cplusplus
}
#endif
