#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** RGB565 color helper (standard R[15:11] G[10:5] B[4:0]) */
#define KX_RGB565(r, g, b) \
    ((uint16_t)((((uint16_t)(r) & 0xF8U) << 8) | (((uint16_t)(g) & 0xFCU) << 3) | ((uint16_t)(b) >> 3)))

esp_err_t kx_st7789_init(void);
/** Set backlight brightness 0..100% via LEDC PWM on GPIO48 */
esp_err_t kx_st7789_set_backlight(uint8_t pct);
/** Enter/exit ST7789 Sleep In (0x10) / Sleep Out (0x11) + DISPOFF/DISPON */
esp_err_t kx_st7789_set_sleep(bool sleep_en);
/** Set screen orientation 0..3 (0=0 deg, 1=90 deg, 2=180 deg, 3=270 deg) */
esp_err_t kx_st7789_set_rotation(uint8_t rot);
/** Enable/disable display color inversion (INVON 0x21 / INVOFF 0x20) */
esp_err_t kx_st7789_set_invert(bool invert);
/** Set panel GRAM offset (useful if 240x240 panel uses 320-row offset e.g. y_off=80 on rot=2) */
void kx_st7789_set_offset(uint16_t x_off, uint16_t y_off);
/** Fill a rectangular region with solid RGB565 color */
esp_err_t kx_st7789_fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t rgb565);
/** Fill entire screen with solid RGB565 color (for bring-up test) */
esp_err_t kx_st7789_fill_color(uint16_t rgb565);
/**
 * Blit an RGB565 pixel buffer (host little-endian RGB565) to [x, y, w, h].
 * Safe to call with buffers in PSRAM, internal SRAM, or Flash (internally chunks via DMA SRAM).
 */
esp_err_t kx_st7789_blit_rgb565(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *pixels);

#ifdef __cplusplus
}
#endif
