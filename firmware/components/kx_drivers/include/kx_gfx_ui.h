#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *badge_text;   /* e.g. "DEMO", "ACTIVE", "PEEK", "SYNC", "SOS!" */
    uint16_t badge_color;     /* RGB565 badge fill color */
    uint8_t hour;             /* 0..23 */
    uint8_t minute;           /* 0..59 */
    uint8_t second;           /* 0..59 */
    const char *sub_text;     /* Subtitle under clock, e.g. "KXWATCH S3  240X240" */
    float hr_bpm;             /* <= 0 displays "--" */
    float spo2_pct;           /* <= 0 displays "--" */
    float temp_c;             /* <= 0 displays "--" */
    uint8_t bat_pct;          /* 0..100 */
    const char *status_text;  /* Bottom status line */
    bool show_touch_dot;      /* Draw crosshair at (touch_x, touch_y) */
    uint16_t touch_x;
    uint16_t touch_y;
} kx_ui_watchface_t;

/**
 * Render the 240x240 KxWatch smartwatch dashboard into PSRAM/heap framebuffer
 * and push cleanly to the ST7789 display (zero flicker).
 */
esp_err_t kx_gfx_draw_watchface(const kx_ui_watchface_t *data);

/**
 * Convenience helper: draw a sample KxWatch Demo UI immediately with default
 * showcase values (for quick screen & color/alignment bring-up verification).
 */
esp_err_t kx_gfx_draw_demo_screen(void);

#ifdef __cplusplus
}
#endif
