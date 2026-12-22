#include "kx_gfx_ui.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "board_pins.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "kx_st7789.h"

static const char *TAG = "kx_gfx_ui";

#define FB_W KX_LCD_H_RES
#define FB_H KX_LCD_V_RES

/* Dark smartwatch color palette (RGB565) */
#define COL_BG         KX_RGB565(10, 14, 24)
#define COL_CARD       KX_RGB565(20, 29, 48)
#define COL_CARD_LINE  KX_RGB565(42, 62, 96)
#define COL_BORDER     KX_RGB565(34, 54, 86)
#define COL_WHITE      KX_RGB565(245, 248, 255)
#define COL_MUTED      KX_RGB565(138, 158, 190)
#define COL_CYAN       KX_RGB565(56, 214, 255)
#define COL_GREEN      KX_RGB565(46, 213, 115)
#define COL_RED        KX_RGB565(255, 82, 106)
#define COL_AMBER      KX_RGB565(255, 184, 56)
#define COL_BLUE       KX_RGB565(58, 134, 255)
#define COL_PURE_R     KX_RGB565(255, 0, 0)
#define COL_PURE_G     KX_RGB565(0, 255, 0)
#define COL_PURE_B     KX_RGB565(0, 0, 255)
#define COL_PURE_W     KX_RGB565(255, 255, 255)

/* Persistent 240x240 RGB565 framebuffer (115.2 KB in Octal PSRAM) */
static uint16_t *s_fb = NULL;

static esp_err_t ensure_fb(void) {
    if (s_fb != NULL) return ESP_OK;
    const size_t bytes = (size_t)FB_W * (size_t)FB_H * sizeof(uint16_t);
    s_fb = (uint16_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_fb == NULL) {
        s_fb = (uint16_t *)heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
    }
    if (s_fb == NULL) {
        ESP_LOGE(TAG, "Failed to allocate %u-byte framebuffer", (unsigned)bytes);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static inline void fb_pixel(int x, int y, uint16_t col) {
    if (x < 0 || y < 0 || x >= FB_W || y >= FB_H) return;
    s_fb[(size_t)y * FB_W + (size_t)x] = col;
}

static void fb_clear(uint16_t col) {
    const size_t n = (size_t)FB_W * (size_t)FB_H;
    for (size_t i = 0; i < n; i++) s_fb[i] = col;
}

static void fb_fill_rect(int x, int y, int w, int h, uint16_t col) {
    if (w <= 0 || h <= 0) return;
    int x0 = (x < 0) ? 0 : x;
    int y0 = (y < 0) ? 0 : y;
    int x1 = (x + w > FB_W) ? FB_W : (x + w);
    int y1 = (y + h > FB_H) ? FB_H : (y + h);
    for (int row = y0; row < y1; row++) {
        uint16_t *dst = s_fb + (size_t)row * FB_W + x0;
        for (int col_i = x0; col_i < x1; col_i++) {
            *dst++ = col;
        }
    }
}

static void fb_draw_rect(int x, int y, int w, int h, uint16_t col) {
    fb_fill_rect(x, y, w, 1, col);
    fb_fill_rect(x, y + h - 1, w, 1, col);
    fb_fill_rect(x, y, 1, h, col);
    fb_fill_rect(x + w - 1, y, 1, h, col);
}

static void fb_fill_circle(int cx, int cy, int r, uint16_t col) {
    int r2 = r * r;
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            if (dx * dx + dy * dy <= r2) {
                fb_pixel(cx + dx, cy + dy, col);
            }
        }
    }
}

static void fb_fill_round_rect(int x, int y, int w, int h, int r, uint16_t col) {
    if (r <= 0) {
        fb_fill_rect(x, y, w, h, col);
        return;
    }
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    fb_fill_rect(x + r, y, w - 2 * r, h, col);
    fb_fill_rect(x, y + r, r, h - 2 * r, col);
    fb_fill_rect(x + w - r, y + r, r, h - 2 * r, col);
    fb_fill_circle(x + r, y + r, r, col);
    fb_fill_circle(x + w - r - 1, y + r, r, col);
    fb_fill_circle(x + r, y + h - r - 1, r, col);
    fb_fill_circle(x + w - r - 1, y + h - r - 1, r, col);
}

static void fb_draw_card(int x, int y, int w, int h, int r, uint16_t fill, uint16_t border) {
    fb_fill_round_rect(x, y, w, h, r, border);
    fb_fill_round_rect(x + 1, y + 1, w - 2, h - 2, (r > 1) ? (r - 1) : 0, fill);
}

/* Compact 5x7 column-major ASCII font (5 bytes/char, LSB = top row) */
static const uint8_t *get_glyph_5x7(char c) {
    static const uint8_t g_space[5] = {0x00, 0x00, 0x00, 0x00, 0x00};
    static const uint8_t g_excl[5]  = {0x00, 0x00, 0x5F, 0x00, 0x00};
    static const uint8_t g_pct[5]   = {0x23, 0x13, 0x08, 0x64, 0x62};
    static const uint8_t g_plus[5]  = {0x08, 0x08, 0x3E, 0x08, 0x08};
    static const uint8_t g_minus[5] = {0x08, 0x08, 0x08, 0x08, 0x08};
    static const uint8_t g_dot[5]   = {0x00, 0x60, 0x60, 0x00, 0x00};
    static const uint8_t g_slash[5] = {0x20, 0x10, 0x08, 0x04, 0x02};
    static const uint8_t g_colon[5] = {0x00, 0x36, 0x36, 0x00, 0x00};
    static const uint8_t g_eq[5]    = {0x14, 0x14, 0x14, 0x14, 0x14};
    static const uint8_t g_deg[5]   = {0x06, 0x09, 0x09, 0x06, 0x00};

    static const uint8_t g_digits[10][5] = {
        {0x3E, 0x51, 0x49, 0x45, 0x3E}, /* 0 */
        {0x00, 0x42, 0x7F, 0x40, 0x00}, /* 1 */
        {0x42, 0x61, 0x51, 0x49, 0x46}, /* 2 */
        {0x21, 0x41, 0x45, 0x4B, 0x31}, /* 3 */
        {0x18, 0x14, 0x12, 0x7F, 0x10}, /* 4 */
        {0x27, 0x45, 0x45, 0x45, 0x39}, /* 5 */
        {0x3C, 0x4A, 0x49, 0x49, 0x30}, /* 6 */
        {0x01, 0x71, 0x09, 0x05, 0x03}, /* 7 */
        {0x36, 0x49, 0x49, 0x49, 0x36}, /* 8 */
        {0x06, 0x49, 0x49, 0x29, 0x1E}, /* 9 */
    };

    static const uint8_t g_alpha[26][5] = {
        {0x7E, 0x11, 0x11, 0x11, 0x7E}, /* A */
        {0x7F, 0x49, 0x49, 0x49, 0x36}, /* B */
        {0x3E, 0x41, 0x41, 0x41, 0x22}, /* C */
        {0x7F, 0x41, 0x41, 0x22, 0x1C}, /* D */
        {0x7F, 0x49, 0x49, 0x49, 0x41}, /* E */
        {0x7F, 0x09, 0x09, 0x09, 0x01}, /* F */
        {0x3E, 0x41, 0x49, 0x49, 0x7A}, /* G */
        {0x7F, 0x08, 0x08, 0x08, 0x7F}, /* H */
        {0x00, 0x41, 0x7F, 0x41, 0x00}, /* I */
        {0x20, 0x40, 0x41, 0x3F, 0x01}, /* J */
        {0x7F, 0x08, 0x14, 0x22, 0x41}, /* K */
        {0x7F, 0x40, 0x40, 0x40, 0x40}, /* L */
        {0x7F, 0x02, 0x0C, 0x02, 0x7F}, /* M */
        {0x7F, 0x04, 0x08, 0x10, 0x7F}, /* N */
        {0x3E, 0x41, 0x41, 0x41, 0x3E}, /* O */
        {0x7F, 0x09, 0x09, 0x09, 0x06}, /* P */
        {0x3E, 0x41, 0x51, 0x21, 0x5E}, /* Q */
        {0x7F, 0x09, 0x19, 0x29, 0x46}, /* R */
        {0x46, 0x49, 0x49, 0x49, 0x31}, /* S */
        {0x01, 0x01, 0x7F, 0x01, 0x01}, /* T */
        {0x3F, 0x40, 0x40, 0x40, 0x3F}, /* U */
        {0x1F, 0x20, 0x40, 0x20, 0x1F}, /* V */
        {0x3F, 0x40, 0x38, 0x40, 0x3F}, /* W */
        {0x63, 0x14, 0x08, 0x14, 0x63}, /* X */
        {0x07, 0x08, 0x70, 0x08, 0x07}, /* Y */
        {0x61, 0x51, 0x49, 0x45, 0x43}, /* Z */
    };

    unsigned char uc = (unsigned char)toupper((unsigned char)c);
    if (uc >= '0' && uc <= '9') return g_digits[uc - '0'];
    if (uc >= 'A' && uc <= 'Z') return g_alpha[uc - 'A'];
    switch (uc) {
    case '!': return g_excl;
    case '%': return g_pct;
    case '+': return g_plus;
    case '-': return g_minus;
    case '.': return g_dot;
    case '/': return g_slash;
    case ':': return g_colon;
    case '=': return g_eq;
    case '^': return g_deg; /* '^' renders degree symbol */
    default:  return g_space;
    }
}

static void fb_draw_char(int x, int y, char c, int scale, uint16_t col) {
    const uint8_t *glyph = get_glyph_5x7(c);
    for (int col_i = 0; col_i < 5; col_i++) {
        uint8_t bits = glyph[col_i];
        for (int row_i = 0; row_i < 7; row_i++) {
            if (bits & (1U << row_i)) {
                fb_fill_rect(x + col_i * scale, y + row_i * scale, scale, scale, col);
            }
        }
    }
}

static int fb_text_width(const char *str, int scale) {
    if (!str || !str[0]) return 0;
    size_t len = strlen(str);
    return (int)(len * (size_t)(6 * scale) - (size_t)scale);
}

static void fb_draw_text(int x, int y, const char *str, int scale, uint16_t col) {
    if (!str) return;
    int cx = x;
    while (*str) {
        fb_draw_char(cx, y, *str++, scale, col);
        cx += 6 * scale;
    }
}

static void fb_draw_text_centered(int cx, int y, const char *str, int scale, uint16_t col) {
    int w = fb_text_width(str, scale);
    fb_draw_text(cx - w / 2, y, str, scale, col);
}

/* Draw tiny 9x8 heart icon */
static void fb_draw_heart(int x, int y, uint16_t col) {
    static const uint16_t rows[8] = {
        0x0C6, /* .##...##. */
        0x1FF, /* ######### */
        0x1FF, /* ######### */
        0x1FF, /* ######### */
        0x0FE, /* .#######. */
        0x07C, /* ..#####.. */
        0x038, /* ...###... */
        0x010, /* ....#.... */
    };
    for (int r = 0; r < 8; r++) {
        for (int c = 0; c < 9; c++) {
            if (rows[r] & (1U << (8 - c))) {
                fb_pixel(x + c, y + r, col);
            }
        }
    }
}

static void fb_draw_battery(int x, int y, uint8_t pct) {
    if (pct > 100) pct = 100;
    uint16_t fill_col = (pct <= 20) ? COL_RED : (pct <= 45 ? COL_AMBER : COL_GREEN);
    fb_draw_rect(x, y, 26, 13, COL_MUTED);
    fb_fill_rect(x + 26, y + 3, 2, 7, COL_MUTED);
    int inner_w = (int)((pct * 22U + 50U) / 100U);
    if (inner_w > 0) {
        fb_fill_rect(x + 2, y + 2, inner_w, 9, fill_col);
    }
}

esp_err_t kx_gfx_draw_watchface(const kx_ui_watchface_t *data) {
    if (data == NULL) return ESP_ERR_INVALID_ARG;
    esp_err_t err = ensure_fb();
    if (err != ESP_OK) return err;

    fb_clear(COL_BG);

    /* 1. 240x240 frame calibration border + bright corner ticks */
    fb_draw_rect(0, 0, FB_W, FB_H, COL_BORDER);
    fb_fill_rect(0, 0, 8, 2, COL_CYAN);
    fb_fill_rect(0, 0, 2, 8, COL_CYAN);
    fb_fill_rect(FB_W - 8, 0, 8, 2, COL_CYAN);
    fb_fill_rect(FB_W - 2, 0, 2, 8, COL_CYAN);
    fb_fill_rect(0, FB_H - 2, 8, 2, COL_CYAN);
    fb_fill_rect(0, FB_H - 8, 2, 8, COL_CYAN);
    fb_fill_rect(FB_W - 8, FB_H - 2, 8, 2, COL_CYAN);
    fb_fill_rect(FB_W - 2, FB_H - 8, 2, 8, COL_CYAN);

    /* 2. Top Status Bar (y = 14..36, safe inside R5 rounded corners of P169H002-CTP) */
    fb_draw_text(14, 18, "KXWATCH", 2, COL_CYAN);

    const char *badge = (data->badge_text && data->badge_text[0]) ? data->badge_text : "ACTIVE";
    uint16_t badge_col = (data->badge_color != 0) ? data->badge_color : COL_GREEN;
    int bw = fb_text_width(badge, 1) + 10;
    if (bw > 60) bw = 60;
    fb_fill_round_rect(104, 16, bw, 16, 4, badge_col);
    fb_draw_text_centered(104 + bw / 2, 21, badge, 1, COL_BG);

    char bat_str[8];
    snprintf(bat_str, sizeof(bat_str), "%u%%", (unsigned)data->bat_pct);
    fb_draw_text(170, 21, bat_str, 1, COL_WHITE);
    fb_draw_battery(198, 18, data->bat_pct);

    /* 3. Center Digital Clock Card (y = 44..124) */
    fb_draw_card(10, 44, 220, 80, 12, COL_CARD, COL_CARD_LINE);

    char hm_str[8];
    char sec_str[6];
    snprintf(hm_str, sizeof(hm_str), "%02u:%02u", (unsigned)(data->hour % 24U), (unsigned)(data->minute % 60U));
    snprintf(sec_str, sizeof(sec_str), ":%02u", (unsigned)(data->second % 60U));
    fb_draw_text(41, 58, hm_str, 4, COL_WHITE);
    fb_draw_text(165, 72, sec_str, 2, COL_CYAN);

    const char *sub = (data->sub_text && data->sub_text[0]) ? data->sub_text : "SLEEP HEALTH MONITOR";
    fb_draw_text_centered(120, 103, sub, 1, COL_MUTED);

    /* 4. Three Health Metric Cards (y = 134..206) */
    const int card_y = 134;
    const int card_h = 72;
    const int card_w = 68;

    /* Card 1: Heart Rate */
    fb_draw_card(10, card_y, card_w, card_h, 10, COL_CARD, COL_RED);
    fb_draw_heart(18, card_y + 10, COL_RED);
    fb_draw_text(32, card_y + 11, "HR", 1, COL_RED);
    char hr_buf[10];
    if (data->hr_bpm > 0.5f) snprintf(hr_buf, sizeof(hr_buf), "%.0f", data->hr_bpm);
    else snprintf(hr_buf, sizeof(hr_buf), "--");
    fb_draw_text_centered(10 + card_w / 2, card_y + 30, hr_buf, 2, COL_WHITE);
    fb_draw_text_centered(10 + card_w / 2, card_y + 54, "BPM", 1, COL_MUTED);

    /* Card 2: SpO2 */
    fb_draw_card(86, card_y, card_w, card_h, 10, COL_CARD, COL_CYAN);
    fb_draw_text_centered(86 + card_w / 2, card_y + 11, "SPO2", 1, COL_CYAN);
    char spo2_buf[10];
    if (data->spo2_pct > 0.5f) snprintf(spo2_buf, sizeof(spo2_buf), "%.0f%%", data->spo2_pct);
    else snprintf(spo2_buf, sizeof(spo2_buf), "--");
    fb_draw_text_centered(86 + card_w / 2, card_y + 30, spo2_buf, 2, COL_WHITE);
    fb_draw_text_centered(86 + card_w / 2, card_y + 54, "OXYGEN", 1, COL_MUTED);

    /* Card 3: Skin Temp */
    fb_draw_card(162, card_y, card_w, card_h, 10, COL_CARD, COL_AMBER);
    fb_draw_text_centered(162 + card_w / 2, card_y + 11, "TEMP", 1, COL_AMBER);
    char tmp_buf[10];
    if (data->temp_c > 0.5f) snprintf(tmp_buf, sizeof(tmp_buf), "%.1f", data->temp_c);
    else snprintf(tmp_buf, sizeof(tmp_buf), "--");
    fb_draw_text_centered(162 + card_w / 2, card_y + 30, tmp_buf, 2, COL_WHITE);
    fb_draw_text_centered(162 + card_w / 2, card_y + 54, "^C SKIN", 1, COL_MUTED);

    /* 5. Bottom Status Bar + RGBW Color Verification Pills (y = 216..266) */
    fb_draw_card(10, 216, 220, 50, 10, COL_CARD, COL_CARD_LINE);
    const char *st = (data->status_text && data->status_text[0]) ? data->status_text : "ST7789V2 240X280 OK";
    fb_draw_text_centered(120, 226, st, 1, COL_WHITE);

    /* RGBW mini swatches so user can verify RGB vs BGR order at a glance */
    fb_fill_round_rect(22, 244, 43, 12, 3, COL_PURE_R);
    fb_fill_round_rect(73, 244, 43, 12, 3, COL_PURE_G);
    fb_fill_round_rect(124, 244, 43, 12, 3, COL_PURE_B);
    fb_fill_round_rect(175, 244, 43, 12, 3, COL_PURE_W);

    /* 6. Optional Live Touch Crosshair Overlay */
    if (data->show_touch_dot) {
        int tx = (int)data->touch_x;
        int ty = (int)data->touch_y;
        fb_fill_circle(tx, ty, 7, COL_AMBER);
        fb_fill_circle(tx, ty, 3, COL_WHITE);
        fb_fill_rect(tx - 12, ty, 25, 1, COL_CYAN);
        fb_fill_rect(tx, ty - 12, 1, 25, COL_CYAN);
    }

    return kx_st7789_blit_rgb565(0, 0, FB_W, FB_H, s_fb);
}

esp_err_t kx_gfx_draw_demo_screen(void) {
    kx_ui_watchface_t demo = {
        .badge_text = "DEMO",
        .badge_color = COL_CYAN,
        .hour = 21,
        .minute = 30,
        .second = 0,
        .sub_text = "ESP32-S3  ST7789 TEST",
        .hr_bpm = 72.0f,
        .spo2_pct = 98.0f,
        .temp_c = 35.4f,
        .bat_pct = 88,
        .status_text = "RGBW CHECK  TAP SCREEN",
        .show_touch_dot = false,
        .touch_x = 0,
        .touch_y = 0,
    };
    return kx_gfx_draw_watchface(&demo);
}
