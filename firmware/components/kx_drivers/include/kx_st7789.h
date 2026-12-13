#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t kx_st7789_init(void);
/** Set backlight brightness 0..100% via LEDC PWM on GPIO48 */
esp_err_t kx_st7789_set_backlight(uint8_t pct);
/** Enter/exit ST7789 Sleep In (0x10) / Sleep Out (0x11) + DISPOFF/DISPON */
esp_err_t kx_st7789_set_sleep(bool sleep_en);
/** Fill screen with solid RGB565 color (for bring-up test) */
esp_err_t kx_st7789_fill_color(uint16_t rgb565);

#ifdef __cplusplus
}
#endif
