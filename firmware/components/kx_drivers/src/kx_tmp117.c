#include "kx_tmp117.h"

#include "board_pins.h"
#include "esp_log.h"

static const char *TAG = "kx_tmp117";

#define REG_TEMP_RESULT     0x00
#define REG_CONFIGURATION   0x01
#define REG_TEMP_OFFSET     0x07
#define REG_DEVICE_ID       0x0F

/* Configuration register field masks (TI TMP117 datasheet SBOS940):
 *  MOD[11:10] : 00 = Continuous, 01 = Shutdown (0x0400), 11 = One-Shot (0x0C00)
 *  CONV[9:7]  : Cycle period in Continuous mode
 *  AVG[6:5]   : 00 = 1, 01 = 8, 10 = 32, 11 = 64 samples
 *  POL[3]     : 0 = Active LOW (matches GPIO15 TEMP_ALERT pull-up R5=10k)
 *  DR/nAlert[2]: 1 = ALERT pin reflects Data_Ready (0x0004)
 */
#define TMP117_MOD_CONT     0x0000U
#define TMP117_MOD_SHUTDOWN 0x0400U
#define TMP117_MOD_ONESHOT  0x0C00U
#define TMP117_DR_ALERT_BIT 0x0004U

#define TMP117_CFG_SHUTDOWN (TMP117_MOD_SHUTDOWN | ((uint16_t)KX_TMP117_AVG_8 << 5) | TMP117_DR_ALERT_BIT)

#define I2C_TIMEOUT_MS      50

static i2c_master_dev_handle_t s_dev = NULL;
static uint32_t s_active_freq_hz = 0;

static esp_err_t write_reg16(uint8_t reg, uint16_t val) {
    if (s_dev == NULL) return ESP_ERR_INVALID_STATE;
    uint8_t buf[3] = {reg, (uint8_t)(val >> 8), (uint8_t)(val & 0xFFU)};
    return i2c_master_transmit(s_dev, buf, sizeof(buf), I2C_TIMEOUT_MS);
}

static esp_err_t read_reg16(uint8_t reg, uint16_t *out) {
    if (s_dev == NULL || out == NULL) return ESP_ERR_INVALID_STATE;
    uint8_t raw[2] = {0};
    esp_err_t err = i2c_master_transmit_receive(s_dev, &reg, 1, raw, 2, I2C_TIMEOUT_MS);
    if (err != ESP_OK) return err;
    *out = (uint16_t)(((uint16_t)raw[0] << 8) | raw[1]);
    return ESP_OK;
}

uint32_t kx_tmp117_get_i2c_freq_hz(void) {
    return s_active_freq_hz;
}

uint32_t kx_tmp117_conversion_time_ms(kx_tmp117_avg_t avg) {
    switch (avg) {
    case KX_TMP117_AVG_1:  return 16U;
    case KX_TMP117_AVG_8:  return 125U;
    case KX_TMP117_AVG_32: return 500U;
    case KX_TMP117_AVG_64: return 1000U;
    default:               return 125U;
    }
}

esp_err_t kx_tmp117_init(i2c_master_bus_handle_t bus) {
    if (bus == NULL) return ESP_ERR_INVALID_ARG;

    if (s_dev != NULL) {
        (void)i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
        s_active_freq_hz = 0;
    }

    /* Try 400 kHz first, fall back to 100 kHz if I2C0 pull-ups are weak/DNP */
    static const uint32_t k_freqs[] = {
        KX_I2C_SENS_FREQ_HZ,
        KX_I2C_SENS_SAFE_FREQ_HZ,
    };

    esp_err_t last_err = ESP_ERR_NOT_FOUND;
    for (size_t fi = 0; fi < (sizeof(k_freqs) / sizeof(k_freqs[0])); fi++) {
        uint32_t freq = k_freqs[fi];
        i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = KX_I2C_ADDR_TMP117,
            .scl_speed_hz = freq,
        };
        esp_err_t err = i2c_master_bus_add_device(bus, &dev_cfg, &s_dev);
        if (err != ESP_OK) {
            last_err = err;
            continue;
        }

        uint16_t id = 0;
        err = kx_tmp117_read_device_id(&id);
        if (err == ESP_OK && (id & 0x0FFFU) == TMP117_DEVICE_ID_VAL) {
            s_active_freq_hz = freq;
            ESP_LOGI(TAG, "Detected TMP117 at 7-bit 0x%02X @ %lu Hz | DEV_ID=0x%04X (Rev %u)",
                     KX_I2C_ADDR_TMP117, (unsigned long)freq, (unsigned)id,
                     (unsigned)((id >> 12) & 0x0FU));
            return kx_tmp117_shutdown();
        }

        if (err == ESP_OK) {
            ESP_LOGW(TAG, "Addr 0x%02X @ %lu Hz replied unexpected DEVICE_ID=0x%04X (expected 0x%04X)",
                     KX_I2C_ADDR_TMP117, (unsigned long)freq, (unsigned)id, TMP117_DEVICE_ID_VAL);
            last_err = ESP_ERR_INVALID_RESPONSE;
        } else {
            last_err = err;
        }

        (void)i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
    }

    ESP_LOGE(TAG, "TMP117 not found at 7-bit 0x%02X @ 400k/100k (%s)",
             KX_I2C_ADDR_TMP117, esp_err_to_name(last_err));
    return last_err;
}

esp_err_t kx_tmp117_read_device_id(uint16_t *out_id) {
    return read_reg16(REG_DEVICE_ID, out_id);
}

esp_err_t kx_tmp117_read_config(uint16_t *out_cfg) {
    return read_reg16(REG_CONFIGURATION, out_cfg);
}

esp_err_t kx_tmp117_read_offset_c(float *out_offset_c) {
    if (out_offset_c == NULL) return ESP_ERR_INVALID_ARG;
    uint16_t raw_u16 = 0;
    esp_err_t err = read_reg16(REG_TEMP_OFFSET, &raw_u16);
    if (err != ESP_OK) return err;
    *out_offset_c = (float)((int16_t)raw_u16) * TMP117_LSB_C;
    return ESP_OK;
}

esp_err_t kx_tmp117_shutdown(void) {
    return write_reg16(REG_CONFIGURATION, TMP117_CFG_SHUTDOWN);
}

esp_err_t kx_tmp117_trigger_oneshot_avg(kx_tmp117_avg_t avg) {
    uint16_t avg_bits = ((uint16_t)avg & 0x03U) << 5;
    uint16_t cfg = TMP117_MOD_ONESHOT | avg_bits | TMP117_DR_ALERT_BIT;
    return write_reg16(REG_CONFIGURATION, cfg);
}

esp_err_t kx_tmp117_trigger_oneshot(void) {
    return kx_tmp117_trigger_oneshot_avg(KX_TMP117_AVG_8);
}

esp_err_t kx_tmp117_start_continuous(kx_tmp117_avg_t avg, kx_tmp117_conv_t conv) {
    uint16_t conv_bits = ((uint16_t)conv & 0x07U) << 7;
    uint16_t avg_bits  = ((uint16_t)avg & 0x03U) << 5;
    uint16_t cfg = TMP117_MOD_CONT | conv_bits | avg_bits | TMP117_DR_ALERT_BIT;
    return write_reg16(REG_CONFIGURATION, cfg);
}

esp_err_t kx_tmp117_read_raw_and_temp(int16_t *out_raw, float *out_temp_c) {
    if (out_raw == NULL && out_temp_c == NULL) return ESP_ERR_INVALID_ARG;
    uint16_t raw_u16 = 0;
    esp_err_t err = read_reg16(REG_TEMP_RESULT, &raw_u16);
    if (err != ESP_OK) return err;
    int16_t raw_s16 = (int16_t)raw_u16;
    if (out_raw != NULL) {
        *out_raw = raw_s16;
    }
    if (out_temp_c != NULL) {
        *out_temp_c = (float)raw_s16 * TMP117_LSB_C;
    }
    return ESP_OK;
}

esp_err_t kx_tmp117_read_temp_c(float *out_temp_c) {
    if (out_temp_c == NULL) return ESP_ERR_INVALID_ARG;
    return kx_tmp117_read_raw_and_temp(NULL, out_temp_c);
}
