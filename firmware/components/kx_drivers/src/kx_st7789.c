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

static spi_device_handle_t s_spi = NULL;
static bool s_bl_inited = false;

static esp_err_t lcd_cmd(uint8_t cmd) {
    if (s_spi == NULL) return ESP_ERR_INVALID_STATE;
    gpio_set_level(KX_PIN_LCD_DC, 0);
    spi_transaction_t t = {.length = 8, .tx_buffer = &cmd};
    return spi_device_polling_transmit(s_spi, &t);
}

static esp_err_t lcd_data(const uint8_t *data, size_t len) {
    if (s_spi == NULL || len == 0) return ESP_OK;
    gpio_set_level(KX_PIN_LCD_DC, 1);
    spi_transaction_t t = {.length = len * 8, .tx_buffer = data};
    return spi_device_polling_transmit(s_spi, &t);
}

esp_err_t kx_st7789_init(void) {
    gpio_config_t io_cfg = {
        .pin_bit_mask = (1ULL << KX_PIN_LCD_DC) | (1ULL << KX_PIN_LCD_RST_N),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io_cfg);

    /* Hardware reset ST7789 (Active LOW) */
    gpio_set_level(KX_PIN_LCD_RST_N, 0);
    vTaskDelay(pdMS_TO_TICKS(15));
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
        if (err != ESP_OK) return err;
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

    /* Basic ST7789 init sequence (16-bit RGB565, MADCTL=0x00, INVON) */
    lcd_cmd(0x11); /* SLPOUT */
    vTaskDelay(pdMS_TO_TICKS(120));
    uint8_t colmod = 0x55;
    lcd_cmd(0x3A);
    lcd_data(&colmod, 1);
    uint8_t madctl = 0x00;
    lcd_cmd(0x36);
    lcd_data(&madctl, 1);
    lcd_cmd(0x21); /* INVON */
    lcd_cmd(0x29); /* DISPON */

    ESP_LOGI(TAG, "ST7789 initialized (%dx%d)", KX_LCD_H_RES, KX_LCD_V_RES);
    return ESP_OK;
}

esp_err_t kx_st7789_set_backlight(uint8_t pct) {
    if (!s_bl_inited) return ESP_ERR_INVALID_STATE;
    if (pct > 100) pct = 100;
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

esp_err_t kx_st7789_fill_color(uint16_t rgb565) {
    if (s_spi == NULL) return ESP_ERR_INVALID_STATE;
    uint8_t caset[4] = {0, 0, (KX_LCD_H_RES - 1) >> 8, (KX_LCD_H_RES - 1) & 0xFF};
    uint8_t raset[4] = {0, 0, (KX_LCD_V_RES - 1) >> 8, (KX_LCD_V_RES - 1) & 0xFF};
    lcd_cmd(0x2A);
    lcd_data(caset, 4);
    lcd_cmd(0x2B);
    lcd_data(raset, 4);
    lcd_cmd(0x2C);

    const size_t chunk_lines = 20;
    const size_t chunk_px = KX_LCD_H_RES * chunk_lines;
    uint16_t *buf = (uint16_t *)heap_caps_malloc(chunk_px * sizeof(uint16_t), MALLOC_CAP_DMA);
    if (!buf) return ESP_ERR_NO_MEM;

    uint16_t swapped = (uint16_t)((rgb565 >> 8) | (rgb565 << 8));
    for (size_t i = 0; i < chunk_px; i++) buf[i] = swapped;

    for (size_t y = 0; y < KX_LCD_V_RES; y += chunk_lines) {
        lcd_data((const uint8_t *)buf, chunk_px * sizeof(uint16_t));
    }
    heap_caps_free(buf);
    return ESP_OK;
}
