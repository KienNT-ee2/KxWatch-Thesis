#include "kx_st7789.h"

#include <string.h>

#include "board_pins.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "kx_st7789";

#define BL_LEDC_TIMER   LEDC_TIMER_0
#define BL_LEDC_MODE    LEDC_LOW_SPEED_MODE
#define BL_LEDC_CHANNEL LEDC_CHANNEL_0

#define ST7789_DMA_CHUNK_LINES 20U
#define ST7789_DMA_CHUNK_PX    (KX_LCD_H_RES * ST7789_DMA_CHUNK_LINES)

static spi_device_handle_t s_spi = NULL;
static bool s_bl_inited = false;
static uint16_t *s_dma_buf = NULL;
static uint16_t s_x_off = 0;
static uint16_t s_y_off = KX_LCD_Y_OFFSET;

static esp_err_t lcd_cmd(uint8_t cmd) {
    if (s_spi == NULL) return ESP_ERR_INVALID_STATE;
    gpio_set_level(KX_PIN_LCD_DC, 0);
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length = 8;
    t.flags = SPI_TRANS_USE_TXDATA;
    t.tx_data[0] = cmd;
    return spi_device_polling_transmit(s_spi, &t);
}

static esp_err_t ensure_dma_buf(void) {
    if (s_dma_buf != NULL) return ESP_OK;
    s_dma_buf = (uint16_t *)heap_caps_malloc(ST7789_DMA_CHUNK_PX * sizeof(uint16_t), MALLOC_CAP_DMA);
    if (s_dma_buf == NULL) {
        ESP_LOGE(TAG, "Failed to allocate %u-byte SPI DMA buffer", (unsigned)(ST7789_DMA_CHUNK_PX * 2U));
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static esp_err_t lcd_data_small(const uint8_t *data, size_t len) {
    if (s_spi == NULL || len == 0) return ESP_OK;
    gpio_set_level(KX_PIN_LCD_DC, 1);
    if (len <= 4U) {
        spi_transaction_t t;
        memset(&t, 0, sizeof(t));
        t.length = len * 8U;
        t.flags = SPI_TRANS_USE_TXDATA;
        memcpy(t.tx_data, data, len);
        return spi_device_polling_transmit(s_spi, &t);
    }
    /* Copy >4-byte parameter blocks (e.g. Porch/Gamma) into internal DMA SRAM buffer */
    esp_err_t err = ensure_dma_buf();
    if (err != ESP_OK) return err;
    if (len > ST7789_DMA_CHUNK_PX * sizeof(uint16_t)) return ESP_ERR_INVALID_SIZE;
    memcpy(s_dma_buf, data, len);
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length = len * 8U;
    t.tx_buffer = s_dma_buf;
    return spi_device_polling_transmit(s_spi, &t);
}

static esp_err_t lcd_cmd_data(uint8_t cmd, const uint8_t *data, size_t len) {
    esp_err_t err = lcd_cmd(cmd);
    if (err != ESP_OK) return err;
    if (data != NULL && len > 0U) {
        return lcd_data_small(data, len);
    }
    return ESP_OK;
}

static esp_err_t lcd_data_dma(const void *dma_buf, size_t len_bytes) {
    if (s_spi == NULL || len_bytes == 0) return ESP_OK;
    gpio_set_level(KX_PIN_LCD_DC, 1);
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length = len_bytes * 8;
    t.tx_buffer = dma_buf;
    return spi_device_polling_transmit(s_spi, &t);
}

static esp_err_t lcd_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) {
    uint16_t xs = (uint16_t)(x0 + s_x_off);
    uint16_t xe = (uint16_t)(x1 + s_x_off);
    uint16_t ys = (uint16_t)(y0 + s_y_off);
    uint16_t ye = (uint16_t)(y1 + s_y_off);

    uint8_t caset[4] = {(uint8_t)(xs >> 8), (uint8_t)(xs & 0xFFU),
                        (uint8_t)(xe >> 8), (uint8_t)(xe & 0xFFU)};
    uint8_t raset[4] = {(uint8_t)(ys >> 8), (uint8_t)(ys & 0xFFU),
                        (uint8_t)(ye >> 8), (uint8_t)(ye & 0xFFU)};

    esp_err_t err = lcd_cmd_data(0x2A, caset, 4); /* CASET */
    if (err != ESP_OK) return err;
    err = lcd_cmd_data(0x2B, raset, 4); /* RASET */
    if (err != ESP_OK) return err;
    return lcd_cmd(0x2C); /* RAMWR */
}

esp_err_t kx_st7789_init(void) {
    gpio_config_t io_cfg = {
        .pin_bit_mask = (1ULL << KX_PIN_LCD_DC) | (1ULL << KX_PIN_LCD_RST_N),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_cfg);

    /* Hardware reset ST7789V2 (Active LOW) */
    gpio_set_level(KX_PIN_LCD_RST_N, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(KX_PIN_LCD_RST_N, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(KX_PIN_LCD_RST_N, 1);
    vTaskDelay(pdMS_TO_TICKS(120));

    if (s_spi == NULL) {
        spi_device_interface_config_t dev_cfg = {
            .clock_speed_hz = KX_LCD_SPI_CLK_HZ,
            .mode = 0,
            .spics_io_num = KX_PIN_LCD_CS,
            .queue_size = 4,
        };
        esp_err_t err = spi_bus_add_device(KX_LCD_SPI_HOST, &dev_cfg, &s_spi);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "spi_bus_add_device failed: %s", esp_err_to_name(err));
            return err;
        }
    }

    if (!s_bl_inited) {
        ledc_timer_config_t t_cfg = {
            .speed_mode = BL_LEDC_MODE,
            .timer_num = BL_LEDC_TIMER,
            .duty_resolution = LEDC_TIMER_10_BIT,
            .freq_hz = 5000,
            .clk_cfg = LEDC_AUTO_CLK,
        };
        ledc_timer_config(&t_cfg);

        ledc_channel_config_t c_cfg = {
            .gpio_num = KX_PIN_LCD_BL_PWM,
            .speed_mode = BL_LEDC_MODE,
            .channel = BL_LEDC_CHANNEL,
            .timer_sel = BL_LEDC_TIMER,
            .duty = 0,
            .hpoint = 0,
        };
        ledc_channel_config(&c_cfg);
        s_bl_inited = true;
    }

    /* Full ST7789V2 init sequence for P169H002-CTP (1.69" 240x280 IPS) */
    esp_err_t err = lcd_cmd(0x01); /* SWRESET */
    if (err != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(150));

    err = lcd_cmd(0x11); /* SLPOUT */
    if (err != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(120));

    err = kx_st7789_set_rotation(0);
    if (err != ESP_OK) return err;

    const uint8_t colmod = 0x55; /* 16-bit/pixel RGB565 */
    err = lcd_cmd_data(0x3A, &colmod, 1);
    if (err != ESP_OK) return err;

    /* Porch, Gate, VCOM & Internal Charge-Pump Power Control (required on bare ST7789V2 panels) */
    static const uint8_t porctrl[5]  = {0x0C, 0x0C, 0x00, 0x33, 0x33};
    static const uint8_t gctrl[1]    = {0x35};
    static const uint8_t vcoms[1]    = {0x19};
    static const uint8_t lcmctrl[1]  = {0x2C};
    static const uint8_t vdvvrhen[1] = {0x01};
    static const uint8_t vrhs[1]     = {0x12};
    static const uint8_t vdvs[1]     = {0x20};
    static const uint8_t frctrl2[1]  = {0x0F}; /* 60 Hz */
    static const uint8_t pwctrl1[2]  = {0xA4, 0xA1};
    static const uint8_t pvgam[14]   = {0xD0, 0x04, 0x0D, 0x11, 0x13, 0x2B, 0x3F,
                                        0x54, 0x4C, 0x18, 0x0D, 0x0B, 0x1F, 0x23};
    static const uint8_t nvgam[14]   = {0xD0, 0x04, 0x0C, 0x11, 0x13, 0x2C, 0x3F,
                                        0x44, 0x51, 0x2F, 0x1F, 0x1F, 0x20, 0x23};

    if ((err = lcd_cmd_data(0xB2, porctrl, sizeof(porctrl))) != ESP_OK) return err;
    if ((err = lcd_cmd_data(0xB7, gctrl, sizeof(gctrl))) != ESP_OK) return err;
    if ((err = lcd_cmd_data(0xBB, vcoms, sizeof(vcoms))) != ESP_OK) return err;
    if ((err = lcd_cmd_data(0xC0, lcmctrl, sizeof(lcmctrl))) != ESP_OK) return err;
    if ((err = lcd_cmd_data(0xC2, vdvvrhen, sizeof(vdvvrhen))) != ESP_OK) return err;
    if ((err = lcd_cmd_data(0xC3, vrhs, sizeof(vrhs))) != ESP_OK) return err;
    if ((err = lcd_cmd_data(0xC4, vdvs, sizeof(vdvs))) != ESP_OK) return err;
    if ((err = lcd_cmd_data(0xC6, frctrl2, sizeof(frctrl2))) != ESP_OK) return err;
    if ((err = lcd_cmd_data(0xD0, pwctrl1, sizeof(pwctrl1))) != ESP_OK) return err;
    if ((err = lcd_cmd_data(0xE0, pvgam, sizeof(pvgam))) != ESP_OK) return err;
    if ((err = lcd_cmd_data(0xE1, nvgam, sizeof(nvgam))) != ESP_OK) return err;

    if ((err = lcd_cmd(0x21)) != ESP_OK) return err; /* INVON (IPS panel) */
    if ((err = lcd_cmd(0x13)) != ESP_OK) return err; /* NORON */
    vTaskDelay(pdMS_TO_TICKS(10));
    if ((err = lcd_cmd(0x29)) != ESP_OK) return err; /* DISPON */
    vTaskDelay(pdMS_TO_TICKS(20));

    ESP_LOGI(TAG, "ST7789V2 initialized (%dx%d, y_off=%u @ %d MHz)",
             KX_LCD_H_RES, KX_LCD_V_RES, (unsigned)s_y_off, KX_LCD_SPI_CLK_HZ / 1000000);
    return ESP_OK;
}

esp_err_t kx_st7789_set_rotation(uint8_t rot) {
    if (s_spi == NULL) return ESP_ERR_INVALID_STATE;
    uint8_t madctl = 0x00;
    s_x_off = 0;
    s_y_off = KX_LCD_Y_OFFSET;
    switch (rot & 3U) {
    case 0:
        madctl = 0x00; /* 0 deg portrait (240x280, y_off=20) */
        s_x_off = 0;
        s_y_off = KX_LCD_Y_OFFSET;
        break;
    case 1:
        madctl = 0x60; /* 90 deg (MX | MV) */
        s_x_off = KX_LCD_Y_OFFSET;
        s_y_off = 0;
        break;
    case 2:
        madctl = 0xC0; /* 180 deg portrait (MX | MY, y_off=20) */
        s_x_off = 0;
        s_y_off = KX_LCD_Y_OFFSET;
        break;
    case 3:
        madctl = 0xA0; /* 270 deg (MY | MV) */
        s_x_off = KX_LCD_Y_OFFSET;
        s_y_off = 0;
        break;
    default:
        break;
    }
    return lcd_cmd_data(0x36, &madctl, 1);
}

esp_err_t kx_st7789_set_invert(bool invert) {
    return lcd_cmd(invert ? 0x21 : 0x20);
}

void kx_st7789_set_offset(uint16_t x_off, uint16_t y_off) {
    s_x_off = x_off;
    s_y_off = y_off;
}

esp_err_t kx_st7789_set_backlight(uint8_t pct) {
    if (!s_bl_inited) return ESP_ERR_INVALID_STATE;
    if (pct == 0) {
        ledc_stop(BL_LEDC_MODE, BL_LEDC_CHANNEL, 0);
        return ledc_timer_pause(BL_LEDC_MODE, BL_LEDC_TIMER);
    }
    if (pct > 100) pct = 100;
    ledc_timer_resume(BL_LEDC_MODE, BL_LEDC_TIMER);
    uint32_t duty = ((uint32_t)pct * 1023U) / 100U;
    ledc_set_duty(BL_LEDC_MODE, BL_LEDC_CHANNEL, duty);
    return ledc_update_duty(BL_LEDC_MODE, BL_LEDC_CHANNEL);
}

esp_err_t kx_st7789_set_sleep(bool sleep_en) {
    if (s_spi == NULL) return ESP_ERR_INVALID_STATE;
    if (sleep_en) {
        kx_st7789_set_backlight(0);
        lcd_cmd(0x28); /* DISPOFF */
        lcd_cmd(0x10); /* SLPIN */
        vTaskDelay(pdMS_TO_TICKS(5));
    } else {
        lcd_cmd(0x11); /* SLPOUT */
        vTaskDelay(pdMS_TO_TICKS(120));
        lcd_cmd(0x29); /* DISPON */
    }
    return ESP_OK;
}

esp_err_t kx_st7789_fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t rgb565) {
    if (s_spi == NULL) return ESP_ERR_INVALID_STATE;
    if (w == 0 || h == 0 || x >= KX_LCD_H_RES || y >= KX_LCD_V_RES) return ESP_OK;
    if ((uint32_t)x + w > KX_LCD_H_RES) w = (uint16_t)(KX_LCD_H_RES - x);
    if ((uint32_t)y + h > KX_LCD_V_RES) h = (uint16_t)(KX_LCD_V_RES - y);

    esp_err_t err = ensure_dma_buf();
    if (err != ESP_OK) return err;

    err = lcd_set_window(x, y, (uint16_t)(x + w - 1U), (uint16_t)(y + h - 1U));
    if (err != ESP_OK) return err;

    size_t total_px = (size_t)w * (size_t)h;
    size_t fill_px = (total_px < ST7789_DMA_CHUNK_PX) ? total_px : ST7789_DMA_CHUNK_PX;
    uint16_t swapped = (uint16_t)((rgb565 >> 8) | (rgb565 << 8));
    for (size_t i = 0; i < fill_px; i++) {
        s_dma_buf[i] = swapped;
    }

    size_t remaining = total_px;
    while (remaining > 0) {
        size_t chunk = (remaining < ST7789_DMA_CHUNK_PX) ? remaining : ST7789_DMA_CHUNK_PX;
        err = lcd_data_dma(s_dma_buf, chunk * sizeof(uint16_t));
        if (err != ESP_OK) return err;
        remaining -= chunk;
    }
    return ESP_OK;
}

esp_err_t kx_st7789_fill_color(uint16_t rgb565) {
    return kx_st7789_fill_rect(0, 0, KX_LCD_H_RES, KX_LCD_V_RES, rgb565);
}

esp_err_t kx_st7789_blit_rgb565(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *pixels) {
    if (s_spi == NULL) return ESP_ERR_INVALID_STATE;
    if (pixels == NULL) return ESP_ERR_INVALID_ARG;
    if (w == 0 || h == 0 || x >= KX_LCD_H_RES || y >= KX_LCD_V_RES) return ESP_OK;
    if ((uint32_t)x + w > KX_LCD_H_RES || (uint32_t)y + h > KX_LCD_V_RES) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = ensure_dma_buf();
    if (err != ESP_OK) return err;

    err = lcd_set_window(x, y, (uint16_t)(x + w - 1U), (uint16_t)(y + h - 1U));
    if (err != ESP_OK) return err;

    size_t total_px = (size_t)w * (size_t)h;
    size_t offset = 0;
    while (offset < total_px) {
        size_t chunk = total_px - offset;
        if (chunk > ST7789_DMA_CHUNK_PX) chunk = ST7789_DMA_CHUNK_PX;

        const uint16_t *src = pixels + offset;
        for (size_t i = 0; i < chunk; i++) {
            uint16_t c = src[i];
            s_dma_buf[i] = (uint16_t)((c >> 8) | (c << 8));
        }

        err = lcd_data_dma(s_dma_buf, chunk * sizeof(uint16_t));
        if (err != ESP_OK) return err;
        offset += chunk;
    }
    return ESP_OK;
}
