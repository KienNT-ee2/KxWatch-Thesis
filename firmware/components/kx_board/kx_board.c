#include "kx_board.h"

#include <inttypes.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "kx_board";

static bool s_board_inited = false;
static bool s_hw_buses_inited = false;
static bool s_gpio_isr_installed = false;
static i2c_master_bus_handle_t s_i2c0_bus = NULL;
static i2c_master_bus_handle_t s_i2c1_bus = NULL;
static adc_oneshot_unit_handle_t s_adc1_handle = NULL;
static adc_cali_handle_t s_adc_cali_handle = NULL;
static bool s_adc_cali_enabled = false;
static SemaphoreHandle_t s_adc_mutex = NULL;

static void init_safe_gpio_defaults(void) {
    /* Zero leakage on battery divider, silent buzzer, dark backlight */
    gpio_config_t out_cfg = {
        .pin_bit_mask = (1ULL << KX_PIN_BATADC_EN) |
                        (1ULL << KX_PIN_BUZZER) |
                        (1ULL << KX_PIN_LCD_BL_PWM) |
                        (1ULL << KX_PIN_TP_RESET_ASSERT),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&out_cfg);

    gpio_set_level(KX_PIN_BATADC_EN, 0);
    gpio_set_level(KX_PIN_BUZZER, 0);
    gpio_set_level(KX_PIN_LCD_BL_PWM, 0);
    /* Release touch reset (0 = Run) by default */
    gpio_set_level(KX_PIN_TP_RESET_ASSERT, KX_TP_RESET_LEVEL_RUN);

    /* GPIO16 is NC on Sensorboard v3 -> keep high-Z input */
    gpio_config_t nc_cfg = {
        .pin_bit_mask = (1ULL << KX_PIN_PPG_LED_EN_NC),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&nc_cfg);
}

static esp_err_t init_battery_adc(void) {
    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id = KX_BAT_ADC_UNIT,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    esp_err_t err = adc_oneshot_new_unit(&unit_cfg, &s_adc1_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "adc_oneshot_new_unit failed: %s", esp_err_to_name(err));
        return err;
    }

    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten = KX_BAT_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    err = adc_oneshot_config_channel(s_adc1_handle, KX_BAT_ADC_CHANNEL, &chan_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "adc_oneshot_config_channel failed: %s", esp_err_to_name(err));
        return err;
    }

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id = KX_BAT_ADC_UNIT,
        .chan = KX_BAT_ADC_CHANNEL,
        .atten = KX_BAT_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    if (adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_adc_cali_handle) == ESP_OK) {
        s_adc_cali_enabled = true;
        ESP_LOGI(TAG, "Battery ADC1_CH0 curve-fitting calibration enabled");
    } else {
        ESP_LOGW(TAG, "Battery ADC1_CH0 eFuse calibration unavailable (using linear fallback)");
    }
#endif
    if (s_adc_mutex == NULL) {
        s_adc_mutex = xSemaphoreCreateMutex();
    }
    return ESP_OK;
}

static esp_err_t init_hw_buses(void) {
    if (s_hw_buses_inited) {
        return ESP_OK;
    }

    /* 1. I2C_NUM_0 (Sensor cluster: LIS2DW12, MAX30102, TMP117) */
    if (s_i2c0_bus == NULL) {
        i2c_master_bus_config_t i2c0_cfg = {
            .i2c_port = KX_I2C_SENS_PORT,
            .sda_io_num = KX_PIN_SENS_SDA,
            .scl_io_num = KX_PIN_SENS_SCL,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            /* Enable weak internal pull-up as fallback if Sensorboard R1/R2 are DNP */
            .flags.enable_internal_pullup = true,
        };
        esp_err_t err = i2c_new_master_bus(&i2c0_cfg, &s_i2c0_bus);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "I2C0 init failed: %s", esp_err_to_name(err));
            return err;
        }
    }

    /* 2. Inverted-logic reset for CST816T BEFORE initializing I2C1 */
    board_tp_reset();

    /* 3. I2C_NUM_1 (Touch: CST816T) */
    if (s_i2c1_bus == NULL) {
        i2c_master_bus_config_t i2c1_cfg = {
            .i2c_port = KX_I2C_TOUCH_PORT,
            .sda_io_num = KX_PIN_TP_SDA,
            .scl_io_num = KX_PIN_TP_SCL,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            /* Enable internal pull-up as safe backup alongside external 4.7k R21/R22 */
            .flags.enable_internal_pullup = true,
        };
        esp_err_t err = i2c_new_master_bus(&i2c1_cfg, &s_i2c1_bus);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "I2C1 init failed: %s", esp_err_to_name(err));
            return err;
        }
    }

    /* 4. SPI2_HOST (Display: ST7789) */
    spi_bus_config_t spi_cfg = {
        .mosi_io_num = KX_PIN_LCD_MOSI,
        .miso_io_num = KX_PIN_LCD_MISO,
        .sclk_io_num = KX_PIN_LCD_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = KX_LCD_H_RES * 40 * sizeof(uint16_t),
    };
    esp_err_t err = spi_bus_initialize(KX_LCD_SPI_HOST, &spi_cfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "SPI2 init failed: %s", esp_err_to_name(err));
        return err;
    }

    s_hw_buses_inited = true;
    ESP_LOGI(TAG, "Hardware buses initialized (I2C0=GPIO4/5, I2C1=GPIO17/18, SPI2=GPIO11/12)");
    return ESP_OK;
}

esp_err_t kx_board_init(bool force_hw_buses) {
    if (!s_board_inited) {
        init_safe_gpio_defaults();
        esp_err_t err = init_battery_adc();
        if (err != ESP_OK) {
            return err;
        }
        s_board_inited = true;
    }

#if CONFIG_KX_MOCK_MODE
    if (force_hw_buses) {
        return init_hw_buses();
    }
    ESP_LOGI(TAG, "kx_board_init: MOCK_MODE active (skipping physical I2C0/I2C1/SPI2 buses)");
    return ESP_OK;
#else
    (void)force_hw_buses;
    return init_hw_buses();
#endif
}

i2c_master_bus_handle_t kx_board_i2c0_get_bus(void) {
    return s_i2c0_bus;
}

i2c_master_bus_handle_t kx_board_i2c1_get_bus(void) {
    return s_i2c1_bus;
}

esp_err_t kx_board_i2c0_recover(void) {
    if (s_i2c0_bus == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    ESP_LOGW(TAG, "Attempting I2C0 bus recovery (GPIO4/5)...");
    esp_err_t err = i2c_master_bus_reset(s_i2c0_bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2C0 bus reset failed: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t kx_board_i2c1_recover(void) {
    if (s_i2c1_bus == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    ESP_LOGW(TAG, "Attempting I2C1 bus recovery (GPIO17/18)...");
    esp_err_t err = i2c_master_bus_reset(s_i2c1_bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2C1 bus reset failed: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t kx_board_ensure_gpio_isr_service(void) {
    if (s_gpio_isr_installed) {
        return ESP_OK;
    }
    esp_err_t err = gpio_install_isr_service(0);
    if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) {
        s_gpio_isr_installed = true;
        return ESP_OK;
    }
    return err;
}

void board_tp_reset(void) {
    /* HARDWARE GOTCHA: GPIO47 goes through inverting NMOS J8 (1 = Reset, 0 = Run) */
    gpio_set_level(KX_PIN_TP_RESET_ASSERT, KX_TP_RESET_LEVEL_ASSERT);
    vTaskDelay(pdMS_TO_TICKS(KX_TP_RESET_HOLD_MS));
    gpio_set_level(KX_PIN_TP_RESET_ASSERT, KX_TP_RESET_LEVEL_RUN);
    vTaskDelay(pdMS_TO_TICKS(KX_TP_RESET_WAIT_MS));
}

esp_err_t board_battery_read_mv_hw(uint32_t *out_mv, uint32_t *out_adc_mv) {
    if (out_mv == NULL || s_adc1_handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (s_adc_mutex != NULL && xSemaphoreTake(s_adc_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    /* Enable switched divider, wait >= 10ms for RC C20=100nF to settle */
    gpio_set_level(KX_PIN_BATADC_EN, 1);
    vTaskDelay(pdMS_TO_TICKS(KX_BAT_SETTLE_MS));

    int samples[KX_BAT_AVG_SAMPLES];
    int valid = 0;
    for (int i = 0; i < KX_BAT_AVG_SAMPLES; i++) {
        int raw = 0;
        if (adc_oneshot_read(s_adc1_handle, KX_BAT_ADC_CHANNEL, &raw) == ESP_OK) {
            int mv = 0;
            if (s_adc_cali_enabled &&
                adc_cali_raw_to_voltage(s_adc_cali_handle, raw, &mv) == ESP_OK) {
                samples[valid++] = mv;
            } else {
                /* Fallback linear estimate matching KX_BAT_ADC_ATTEN (12-bit) */
                samples[valid++] = (raw * KX_BAT_ADC_FALLBACK_FS_MV) / 4095;
            }
        }
        if (i + 1 < KX_BAT_AVG_SAMPLES) {
            esp_rom_delay_us(KX_BAT_SAMPLE_SPACING_US);
        }
    }

    /* Disable divider immediately to eliminate leakage current */
    gpio_set_level(KX_PIN_BATADC_EN, 0);

    if (s_adc_mutex != NULL) {
        xSemaphoreGive(s_adc_mutex);
    }

    if (valid == 0) {
        return ESP_FAIL;
    }

    /* Sort samples and compute interquartile (middle 50%) trimmed mean to reject spikes */
    for (int i = 1; i < valid; i++) {
        int key = samples[i];
        int j = i - 1;
        while (j >= 0 && samples[j] > key) {
            samples[j + 1] = samples[j];
            j--;
        }
        samples[j + 1] = key;
    }

    int trim = (valid >= 8) ? (valid / 4) : 0;
    int kept = valid - 2 * trim;
    int64_t sum_mv = 0;
    for (int i = trim; i < valid - trim; i++) {
        sum_mv += samples[i];
    }

    /* Keep fractional precision before multiplying by 5.7x divider ratio */
    double avg_adc_mv = (double)sum_mv / (double)kept;
    if (out_adc_mv != NULL) {
        *out_adc_mv = (uint32_t)(avg_adc_mv + 0.5);
    }
    *out_mv = (uint32_t)(avg_adc_mv * (double)KX_BAT_DIVIDER_RATIO + 0.5);
    return ESP_OK;
}

esp_err_t board_battery_read_mv(uint32_t *out_mv) {
    if (out_mv == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
#if CONFIG_KX_MOCK_MODE
    /* Realistic slow discharge from 4120 mV (~93%) at ~10 mV/hour in mock mode */
    int64_t uptime_s = esp_timer_get_time() / 1000000LL;
    uint32_t drop_mv = (uint32_t)((uptime_s * 10LL) / 3600LL);
    uint32_t sim_mv = (drop_mv < 600U) ? (4120U - drop_mv) : 3520U;
    *out_mv = sim_mv;
    return ESP_OK;
#else
    return board_battery_read_mv_hw(out_mv, NULL);
#endif
}

uint8_t board_battery_mv_to_pct(uint32_t mv) {
    /* Piecewise-linear Li-Po discharge curve (500 mAh single-cell) */
    static const struct {
        uint32_t mv;
        uint8_t pct;
    } k_lut[] = {
        {4200, 100}, {4100, 92}, {4000, 82}, {3900, 70}, {3800, 55},
        {3700, 35},  {3600, 18}, {3500, 8},  {3300, 2},  {3000, 0},
    };
    if (mv >= k_lut[0].mv) {
        return 100;
    }
    const size_t n = sizeof(k_lut) / sizeof(k_lut[0]);
    if (mv <= k_lut[n - 1].mv) {
        return 0;
    }
    for (size_t i = 0; i + 1 < n; i++) {
        if (mv <= k_lut[i].mv && mv >= k_lut[i + 1].mv) {
            uint32_t span_mv = k_lut[i].mv - k_lut[i + 1].mv;
            uint32_t span_pct = k_lut[i].pct - k_lut[i + 1].pct;
            return (uint8_t)(k_lut[i + 1].pct +
                             ((mv - k_lut[i + 1].mv) * span_pct) / span_mv);
        }
    }
    return 0;
}

uint32_t kx_board_get_device_id(void) {
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    return ((uint32_t)mac[2] << 24) | ((uint32_t)mac[3] << 16) |
           ((uint32_t)mac[4] << 8) | (uint32_t)mac[5];
}

void kx_board_log_hardware_info(void) {
    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);

    uint32_t flash_bytes = 0;
    esp_flash_get_size(NULL, &flash_bytes);

    size_t int_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t psram_total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    size_t psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);

    ESP_LOGI(TAG, "============================================================");
    ESP_LOGI(TAG, " KxWatch ESP32-S3-N16R8 | DevID: 0x%08" PRIX32 " | IDF: %s",
             kx_board_get_device_id(), esp_get_idf_version());
    ESP_LOGI(TAG, " Cores: %d | Rev: v%d.%d | Flash: %" PRIu32 " MB",
             chip_info.cores, chip_info.revision / 100, chip_info.revision % 100,
             flash_bytes / (1024U * 1024U));
    ESP_LOGI(TAG, " Internal SRAM Free: %u KB | Octal PSRAM: %.2f / %.2f MB",
             (unsigned)(int_free / 1024U),
             psram_free / (1024.0 * 1024.0),
             psram_total / (1024.0 * 1024.0));
    ESP_LOGI(TAG, "============================================================");
}
