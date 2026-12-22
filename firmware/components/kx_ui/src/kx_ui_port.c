#include "kx_ui_port.h"

#if !CONFIG_KX_MOCK_MODE

#include <string.h>

#include "board_pins.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "kx_cst816t.h"
#include "kx_st7789.h"

static const char *TAG = "kx_ui_port";

/* Partial render buffer: 40 lines (240 * 40 * 2 = 19.2 KB each, double-buffered) */
#define LV_DRAW_BUF_LINES 40U
#define LV_DRAW_BUF_BYTES (KX_LCD_H_RES * LV_DRAW_BUF_LINES * sizeof(uint16_t))

static lv_display_t *s_disp = NULL;
static lv_indev_t *s_indev = NULL;
static uint8_t *s_buf1 = NULL;
static uint8_t *s_buf2 = NULL;

static volatile bool s_tp_irq_flag = false;
static bool s_tp_pressed = false;
static int32_t s_tp_last_x = 0;
static int32_t s_tp_last_y = 0;
static int64_t s_tp_last_read_us = 0;
static volatile int64_t s_tp_last_touch_us = 0;
static bool s_tp_swallow_active = false;
static int64_t s_tp_swallow_until_us = 0;

/* Tickless-safe on-demand millisecond clock for LVGL v9 (ZERO background timer wakeups) */
static uint32_t lvgl_tick_ms_cb(void) {
    return (uint32_t)(esp_timer_get_time() / 1000LL);
}

static void lvgl_disp_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map) {
    if (area->x2 < area->x1 || area->y2 < area->y1) {
        lv_display_flush_ready(disp);
        return;
    }
    uint16_t x = (uint16_t)area->x1;
    uint16_t y = (uint16_t)area->y1;
    uint16_t w = (uint16_t)(area->x2 - area->x1 + 1);
    uint16_t h = (uint16_t)(area->y2 - area->y1 + 1);

    /* kx_st7789_blit_rgb565 byte-swaps into internal DMA SRAM and sends with +20 Y-offset */
    (void)kx_st7789_blit_rgb565(x, y, w, h, (const uint16_t *)px_map);
    lv_display_flush_ready(disp);
}

static void lvgl_touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data) {
    (void)indev;
    int64_t now_us = esp_timer_get_time();

    /*
     * CST816T auto-sleeps when untouched and NACKs blind I2C reads (which can stall I2C1).
     * ONLY read I2C1 when TP_INT fired, TP_INT is actively LOW, or finger is already pressed.
     */
    bool int_low = (gpio_get_level(KX_PIN_TP_INT) == 0);
    int64_t since_us = now_us - s_tp_last_read_us;
    bool should_poll = s_tp_irq_flag ||
                       (int_low && since_us >= 15000LL) ||
                       (s_tp_pressed && since_us >= 25000LL);
    if (should_poll) {
        s_tp_irq_flag = false;
        s_tp_last_read_us = now_us;

        kx_touch_point_t pt = {0};
        if (kx_cst816t_read_point(&pt) == ESP_OK && pt.touched) {
            int32_t x = (int32_t)pt.x;
            int32_t y = (int32_t)pt.y;
            if (x < 0) x = 0;
            if (x >= KX_LCD_H_RES) x = KX_LCD_H_RES - 1;
            if (y < 0) y = 0;
            if (y >= KX_LCD_V_RES) y = KX_LCD_V_RES - 1;
            s_tp_last_x = x;
            s_tp_last_y = y;
            s_tp_pressed = true;
            s_tp_last_touch_us = now_us;
        } else {
            s_tp_pressed = false;
        }
    }

    if (s_tp_swallow_active) {
        if (!s_tp_pressed && now_us >= s_tp_swallow_until_us) {
            s_tp_swallow_active = false;
        }
        data->point.x = s_tp_last_x;
        data->point.y = s_tp_last_y;
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    data->point.x = s_tp_last_x;
    data->point.y = s_tp_last_y;
    data->state = s_tp_pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

esp_err_t kx_ui_port_init(void) {
    lv_init();
    lv_tick_set_cb(lvgl_tick_ms_cb);

    /* Allocate double partial draw buffers (prefer PSRAM to conserve internal SRAM) */
    s_buf1 = (uint8_t *)heap_caps_malloc(LV_DRAW_BUF_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_buf2 = (uint8_t *)heap_caps_malloc(LV_DRAW_BUF_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_buf1 == NULL) {
        s_buf1 = (uint8_t *)heap_caps_malloc(LV_DRAW_BUF_BYTES, MALLOC_CAP_8BIT);
    }
    if (s_buf2 == NULL) {
        s_buf2 = (uint8_t *)heap_caps_malloc(LV_DRAW_BUF_BYTES, MALLOC_CAP_8BIT);
    }
    if (s_buf1 == NULL) {
        ESP_LOGE(TAG, "Failed to allocate LVGL draw buffer (%u bytes)", (unsigned)LV_DRAW_BUF_BYTES);
        return ESP_ERR_NO_MEM;
    }

    s_disp = lv_display_create(KX_LCD_H_RES, KX_LCD_V_RES);
    if (s_disp == NULL) return ESP_FAIL;

    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(s_disp, s_buf1, s_buf2, LV_DRAW_BUF_BYTES, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(s_disp, lvgl_disp_flush_cb);

    s_indev = lv_indev_create();
    if (s_indev != NULL) {
        lv_indev_set_type(s_indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(s_indev, lvgl_touch_read_cb);
        lv_indev_set_display(s_indev, s_disp);
    }

    ESP_LOGI(TAG, "LVGL v%d.%d.%d port initialized (%dx%d, partial buf %u KB x %d)",
             lv_version_major(), lv_version_minor(), lv_version_patch(),
             KX_LCD_H_RES, KX_LCD_V_RES, (unsigned)(LV_DRAW_BUF_BYTES / 1024U),
             (s_buf2 != NULL) ? 2 : 1);
    return ESP_OK;
}

void kx_ui_port_notify_touch_irq(void) {
    s_tp_irq_flag = true;
    s_tp_last_touch_us = esp_timer_get_time();
}

void kx_ui_port_reset_touch_state(void) {
    s_tp_irq_flag = false;
    s_tp_pressed = false;
    s_tp_swallow_active = false;
}

int64_t kx_ui_port_get_last_touch_us(void) {
    return s_tp_last_touch_us;
}

void kx_ui_port_swallow_touch_until_release(uint32_t max_ms) {
    s_tp_irq_flag = false;
    s_tp_pressed = false;
    s_tp_swallow_active = true;
    s_tp_swallow_until_us = esp_timer_get_time() + ((int64_t)max_ms * 1000LL);
}

lv_display_t *kx_ui_port_get_display(void) {
    return s_disp;
}

#else

esp_err_t kx_ui_port_init(void) { return ESP_OK; }
void kx_ui_port_notify_touch_irq(void) {}
void kx_ui_port_reset_touch_state(void) {}
int64_t kx_ui_port_get_last_touch_us(void) { return 0; }
void kx_ui_port_swallow_touch_until_release(uint32_t max_ms) { (void)max_ms; }
lv_display_t *kx_ui_port_get_display(void) { return NULL; }

#endif /* !CONFIG_KX_MOCK_MODE */
