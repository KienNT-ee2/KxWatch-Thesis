#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Initialize LVGL core, register ST7789T3 display (240x280 RGB565 partial DMA buffers),
 * register CST816T pointer indev, and hook zero-interrupt esp_timer tick callback.
 */
esp_err_t kx_ui_port_init(void);

/**
 * Notify port layer that TP_INT (GPIO8) fired (safe to call from ui_task after ISR notify).
 */
void kx_ui_port_notify_touch_irq(void);

/**
 * Reset touch pressed state when waking from SLEEP_MONITORING.
 */
void kx_ui_port_reset_touch_state(void);

/**
 * Timestamp (esp_timer_get_time() in us) of the most recent touch activity.
 */
int64_t kx_ui_port_get_last_touch_us(void);

/**
 * Swallow touch input until finger lifts (or max_ms elapses) so tapping a black
 * idle screen wakes the display without accidentally clicking buttons underneath.
 */
void kx_ui_port_swallow_touch_until_release(uint32_t max_ms);

/** Get active LVGL display handle */
lv_display_t *kx_ui_port_get_display(void);

/** Run a 5-second interactive I2C1 + TP_INT diagnostic (must be called from ui_task, Single-Owner I2C1) */
void kx_ui_port_run_touch_diag(void);

#ifdef __cplusplus
}
#endif
