#include "kx_ui_port.h"

#if !CONFIG_KX_MOCK_MODE

#include <inttypes.h>
#include <string.h>

#include "board_pins.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kx_board.h"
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
static volatile uint32_t s_tp_irq_cnt = 0;
static bool s_tp_pressed = false;
static int32_t s_tp_last_x = 0;
static int32_t s_tp_last_y = 0;
static int64_t s_tp_last_read_us = 0;
static volatile int64_t s_tp_last_touch_us = 0;
static bool s_tp_swallow_active = false;
static int64_t s_tp_swallow_until_us = 0;
static uint8_t s_tp_consec_err = 0;
static uint32_t s_tp_ok_cnt = 0;
static uint32_t s_tp_err_cnt = 0;
static int64_t s_tp_last_err_log_us = 0;
static int64_t s_tp_last_ok_log_us = 0;
static int64_t s_tp_last_fallback_us = 0;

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
     * CST816T auto-sleeps when untouched and wakes I2C on finger touch.
     * Primary path: interrupt-driven via TP_INT (GPIO8).
     * Fallback path: if TP_INT has never fired yet (e.g. FPC pin 16 open or IRQ disabled on panel),
     * gently probe/read every 60ms while display is ON in ACTIVE_UI so touch still works!
     */
    bool int_low = (gpio_get_level(KX_PIN_TP_INT) == 0);
    int64_t since_us = now_us - s_tp_last_read_us;
    bool fallback_poll = (s_tp_irq_cnt == 0U) && !s_tp_pressed &&
                         ((now_us - s_tp_last_fallback_us) >= 60000LL);
    bool should_poll = s_tp_irq_flag ||
                       (int_low && since_us >= 15000LL) ||
                       (s_tp_pressed && since_us >= 25000LL) ||
                       fallback_poll;
    if (should_poll) {
        bool was_irq_or_held = s_tp_irq_flag || int_low || s_tp_pressed;
        if (fallback_poll && !was_irq_or_held) {
            s_tp_last_fallback_us = now_us;
        }
        s_tp_irq_flag = false;
        s_tp_last_read_us = now_us;

        kx_touch_point_t pt = {0};
        esp_err_t err = kx_cst816t_read_point(&pt);
        if (err == ESP_OK) {
            s_tp_consec_err = 0;
            s_tp_ok_cnt++;
            if (pt.touched) {
                int32_t x = (int32_t)pt.x;
                int32_t y = (int32_t)pt.y;
                if (x < 0) x = 0;
                if (x >= KX_LCD_H_RES) x = KX_LCD_H_RES - 1;
                if (y < 0) y = 0;
                if (y >= KX_LCD_V_RES) y = KX_LCD_V_RES - 1;
                if (!s_tp_pressed && (now_us - s_tp_last_ok_log_us) >= 500000LL) {
                    s_tp_last_ok_log_us = now_us;
                    ESP_LOGI(TAG, "Touch DOWN x=%" PRId32 " y=%" PRId32 " gest=0x%02X (mode=%s, irqs=%" PRIu32 ")",
                             x, y, (unsigned)pt.gesture,
                             was_irq_or_held ? "IRQ" : "POLL_FALLBACK",
                             (uint32_t)s_tp_irq_cnt);
                }
                s_tp_last_x = x;
                s_tp_last_y = y;
                s_tp_pressed = true;
                s_tp_last_touch_us = now_us;
            } else {
                s_tp_pressed = false;
            }
        } else if (was_irq_or_held) {
            /* Only count/log/recover errors when touch was actually expected (not idle fallback NACKs) */
            s_tp_err_cnt++;
            s_tp_consec_err++;
            if ((now_us - s_tp_last_err_log_us) >= 2000000LL) {
                s_tp_last_err_log_us = now_us;
                ESP_LOGW(TAG, "CST816T read error (%s) | irqs=%" PRIu32 " errs=%" PRIu32 " GPIO8=%d",
                         esp_err_to_name(err), (uint32_t)s_tp_irq_cnt, s_tp_err_cnt,
                         gpio_get_level(KX_PIN_TP_INT));
            }
            if (s_tp_consec_err >= 3U) {
                (void)kx_board_i2c1_recover();
                s_tp_consec_err = 0;
                s_tp_pressed = false;
            } else if ((now_us - s_tp_last_touch_us) >= 100000LL) {
                /* Release only if no valid touch seen for >= 100ms (tolerates 1 transient NACK mid-hold) */
                s_tp_pressed = false;
            }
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
    s_tp_irq_cnt++;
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

void kx_ui_port_run_touch_diag(void) {
    i2c_master_bus_handle_t bus = kx_board_i2c1_get_bus();
    ESP_LOGI(TAG, "================ TOUCH & I2C1 DIAGNOSTIC (5s) ================");
    ESP_LOGI(TAG, "Pins BEFORE reset: TP_INT(GPIO8)=%d | TP_RST_ASSERT(GPIO47)=%d | irqs=%" PRIu32 " ok=%" PRIu32 " err=%" PRIu32,
             gpio_get_level(KX_PIN_TP_INT), gpio_get_level(KX_PIN_TP_RESET_ASSERT),
             (uint32_t)s_tp_irq_cnt, s_tp_ok_cnt, s_tp_err_cnt);

    if (bus == NULL) {
        ESP_LOGE(TAG, "I2C1 bus handle is NULL!");
        return;
    }

    /* Re-run full reset + init probe */
    esp_err_t init_err = kx_cst816t_init(bus);
    ESP_LOGI(TAG, "Re-init CST816T -> %s (freq=%lu kHz)",
             esp_err_to_name(init_err), (unsigned long)(kx_cst816t_get_i2c_freq_hz() / 1000U));

    ESP_LOGI(TAG, ">>> TOUCH AND HOLD THE SCREEN NOW FOR 5 SECONDS... <<<");
    uint32_t irq_start = s_tp_irq_cnt;
    bool found_any_addr = false;
    int64_t t_end = esp_timer_get_time() + 5000000LL;

    while (esp_timer_get_time() < t_end) {
        int found_this_pass = 0;
        for (uint16_t addr = 0x08; addr < 0x78; addr++) {
            esp_err_t perr = i2c_master_probe(bus, addr, 40);
            if (perr == ESP_OK) {
                found_any_addr = true;
                found_this_pass++;
                if (found_this_pass <= 6) {
                    ESP_LOGI(TAG, "  [I2C1 FOUND] 7-bit addr = 0x%02X%s",
                             (unsigned)addr,
                             (addr == 0x15) ? " (CST816T/S/D)" :
                             (addr == 0x38) ? " (FT6336/FT6236!)" : "");
                }
            }
            esp_rom_delay_us(500); /* Let ESP-IDF v5.4 I2C FSM settle between probes */
        }
        if (found_this_pass > 6) {
            ESP_LOGW(TAG, "  [I2C1 NOISE] %d addresses ACKed in one pass (floating/shorted SDA or missing pull-up!)",
                     found_this_pass);
        }
        kx_touch_point_t pt = {0};
        if (kx_cst816t_read_point(&pt) == ESP_OK) {
            ESP_LOGI(TAG, "  [CST816T READ OK] touched=%d gest=0x%02X x=%u y=%u | TP_INT(GPIO8)=%d",
                     pt.touched ? 1 : 0, (unsigned)pt.gesture, (unsigned)pt.x, (unsigned)pt.y,
                     gpio_get_level(KX_PIN_TP_INT));
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }

    uint32_t irq_delta = s_tp_irq_cnt - irq_start;
    ESP_LOGI(TAG, "DIAG SUMMARY: I2C1_device_found=%s | TP_INT(GPIO8) pulses=+%" PRIu32 " | GPIO8_now=%d",
             found_any_addr ? "YES" : "NO", irq_delta, gpio_get_level(KX_PIN_TP_INT));
    if (!found_any_addr && irq_delta == 0U) {
        ESP_LOGW(TAG, "NO I2C1 ACK & NO TP_INT pulses -> Check hardware: J3 FPC pins 13-17 (TP_SCL/SDA/RST/INT/VDD), R21/R22/R23/R24, NMOS J8 (measure TP_RST=3.3V & TP_VDD=3.3V)!");
    } else if (!found_any_addr && irq_delta > 0U) {
        ESP_LOGW(TAG, "TP_INT IS pulsing but I2C1 got NO ACK -> Check TP_SDA(GPIO17)/TP_SCL(GPIO18) & pull-ups R21/R22!");
    }
    ESP_LOGI(TAG, "==============================================================");
}

#else

esp_err_t kx_ui_port_init(void) { return ESP_OK; }
void kx_ui_port_notify_touch_irq(void) {}
void kx_ui_port_reset_touch_state(void) {}
int64_t kx_ui_port_get_last_touch_us(void) { return 0; }
void kx_ui_port_swallow_touch_until_release(uint32_t max_ms) { (void)max_ms; }
lv_display_t *kx_ui_port_get_display(void) { return NULL; }
void kx_ui_port_run_touch_diag(void) {}

#endif /* !CONFIG_KX_MOCK_MODE */
