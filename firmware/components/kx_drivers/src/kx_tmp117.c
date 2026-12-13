#include "kx_tmp117.h"

#include "board_pins.h"
#include "esp_log.h"

static const char *TAG = "kx_tmp117";

#define REG_TEMP_RESULT     0x00
#define REG_CONFIGURATION   0x01
#define REG_DEVICE_ID       0x0F

/* MOD[11:10]=01 (Shutdown=0x0400), 11 (One-Shot=0x0C00); AVG=8 (0x0020); DR/nAlert=1 (0x0004) */
#define TMP117_CFG_SHUTDOWN 0x0424U
#define TMP117_CFG_ONESHOT  0x0C24U

#define I2C_TIMEOUT_MS      50

static i2c_master_dev_handle_t s_dev = NULL;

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

esp_err_t kx_tmp117_init(i2c_master_bus_handle_t bus) {
    if (bus == NULL) return ESP_ERR_INVALID_ARG;

    if (s_dev == NULL) {
        i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = KX_I2C_ADDR_TMP117,
            .scl_speed_hz = KX_I2C_SENS_FREQ_HZ,
        };
        esp_err_t err = i2c_master_bus_add_device(bus, &dev_cfg, &s_dev);
        if (err != ESP_OK) return err;
    }

    uint16_t id = 0;
    esp_err_t err = kx_tmp117_read_device_id(&id);
    if (err != ESP_OK) return err;
    if ((id & 0x0FFFU) != TMP117_DEVICE_ID_VAL) {
        ESP_LOGE(TAG, "Unexpected DEVICE_ID=0x%04X (expected 0x%04X)", id, TMP117_DEVICE_ID_VAL);
        return ESP_ERR_INVALID_RESPONSE;
    }
    return kx_tmp117_shutdown();
}

esp_err_t kx_tmp117_read_device_id(uint16_t *out_id) {
    return read_reg16(REG_DEVICE_ID, out_id);
}

esp_err_t kx_tmp117_shutdown(void) {
    return write_reg16(REG_CONFIGURATION, TMP117_CFG_SHUTDOWN);
}

esp_err_t kx_tmp117_trigger_oneshot(void) {
    return write_reg16(REG_CONFIGURATION, TMP117_CFG_ONESHOT);
}

esp_err_t kx_tmp117_read_temp_c(float *out_temp_c) {
    if (out_temp_c == NULL) return ESP_ERR_INVALID_ARG;
    uint16_t raw_u16 = 0;
    esp_err_t err = read_reg16(REG_TEMP_RESULT, &raw_u16);
    if (err != ESP_OK) return err;
    int16_t raw_s16 = (int16_t)raw_u16;
    *out_temp_c = (float)raw_s16 * 0.0078125f;
    return ESP_OK;
}
