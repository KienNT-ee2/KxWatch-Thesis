#include "kx_lis2dw12.h"

#include "board_pins.h"
#include "esp_log.h"

static const char *TAG = "kx_lis2dw12";

#define REG_WHO_AM_I        0x0F
#define REG_CTRL1           0x20
#define REG_CTRL2           0x21
#define REG_CTRL4_INT1      0x23
#define REG_CTRL6           0x25
#define REG_OUT_X_L         0x28
#define REG_FIFO_CTRL       0x2E
#define REG_FIFO_SAMPLES    0x2F
#define REG_WAKE_UP_THS     0x34
#define REG_WAKE_UP_DUR     0x35
#define REG_CTRL7           0x3F

#define I2C_TIMEOUT_MS      50
/* Full-scale +/-4g, left-justified signed 16-bit -> 4.0 / 32768.0 g/LSB */
#define ACC_SCALE_4G        (4.0f / 32768.0f)

static i2c_master_dev_handle_t s_dev = NULL;

static esp_err_t write_reg(uint8_t reg, uint8_t val) {
    if (s_dev == NULL) return ESP_ERR_INVALID_STATE;
    uint8_t buf[2] = {reg, val};
    return i2c_master_transmit(s_dev, buf, sizeof(buf), I2C_TIMEOUT_MS);
}

static esp_err_t read_regs(uint8_t reg, uint8_t *dst, size_t len) {
    if (s_dev == NULL) return ESP_ERR_INVALID_STATE;
    return i2c_master_transmit_receive(s_dev, &reg, 1, dst, len, I2C_TIMEOUT_MS);
}

esp_err_t kx_lis2dw12_init(i2c_master_bus_handle_t bus) {
    if (bus == NULL) return ESP_ERR_INVALID_ARG;

    if (s_dev == NULL) {
        i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = KX_I2C_ADDR_LIS2DW12,
            .scl_speed_hz = KX_I2C_SENS_FREQ_HZ,
        };
        esp_err_t err = i2c_master_bus_add_device(bus, &dev_cfg, &s_dev);
        if (err != ESP_OK) return err;
    }

    uint8_t who = 0;
    esp_err_t err = kx_lis2dw12_read_who_am_i(&who);
    if (err != ESP_OK) return err;
    if (who != LIS2DW12_WHO_AM_I_VAL) {
        ESP_LOGE(TAG, "Unexpected WHO_AM_I=0x%02X (expected 0x%02X)", who, LIS2DW12_WHO_AM_I_VAL);
        return ESP_ERR_INVALID_RESPONSE;
    }

    /* Enable BDU (bit3) + auto address increment (bit2) */
    return write_reg(REG_CTRL2, 0x0C);
}

esp_err_t kx_lis2dw12_read_who_am_i(uint8_t *out_id) {
    if (out_id == NULL) return ESP_ERR_INVALID_ARG;
    return read_regs(REG_WHO_AM_I, out_id, 1);
}

esp_err_t kx_lis2dw12_config_sleep_fifo(uint8_t watermark) {
    if (watermark == 0 || watermark > 31) watermark = 25;
    esp_err_t err;
    /* Reset FIFO first (Bypass mode) */
    err = write_reg(REG_FIFO_CTRL, 0x00);
    if (err != ESP_OK) return err;
    /* FS = +/-4g (0x10), Low-Noise = 0 for LP power saving */
    err = write_reg(REG_CTRL6, 0x10);
    if (err != ESP_OK) return err;
    /* Stream mode (0xC0) + FIFO threshold watermark (default 25 -> 1.0s @ 25 Hz) */
    err = write_reg(REG_FIFO_CTRL, (uint8_t)(0xC0U | (watermark & 0x1FU)));
    if (err != ESP_OK) return err;
    /* Route FIFO threshold interrupt to INT1 (GPIO7) */
    err = write_reg(REG_CTRL4_INT1, 0x02);
    if (err != ESP_OK) return err;
    /* Enable interrupts */
    err = write_reg(REG_CTRL7, 0x20);
    if (err != ESP_OK) return err;
    /* 25 Hz (0x30) + Low-Power Mode 2 (0x01) = 0x31 */
    return write_reg(REG_CTRL1, 0x31);
}

esp_err_t kx_lis2dw12_config_wake_on_motion(uint8_t threshold_lsb) {
    if (threshold_lsb == 0 || threshold_lsb > 63) threshold_lsb = 3;
    esp_err_t err;
    err = write_reg(REG_FIFO_CTRL, 0x00); /* Disable FIFO */
    if (err != ESP_OK) return err;
    err = write_reg(REG_CTRL6, 0x10); /* +/-4g */
    if (err != ESP_OK) return err;
    err = write_reg(REG_WAKE_UP_DUR, 0x00);
    if (err != ESP_OK) return err;
    err = write_reg(REG_WAKE_UP_THS, (uint8_t)(threshold_lsb & 0x3FU));
    if (err != ESP_OK) return err;
    /* Route Wake-Up interrupt to INT1 (GPIO7 RTC GPIO for Deep Sleep EXT1) */
    err = write_reg(REG_CTRL4_INT1, 0x20);
    if (err != ESP_OK) return err;
    err = write_reg(REG_CTRL7, 0x20);
    if (err != ESP_OK) return err;
    /* 12.5 Hz Low-Power Mode 1 (~1.6 uA) */
    return write_reg(REG_CTRL1, 0x20);
}

esp_err_t kx_lis2dw12_read_fifo(kx_acc_sample_t *out, uint16_t max_samples, uint16_t *out_count) {
    if (out == NULL || out_count == NULL) return ESP_ERR_INVALID_ARG;
    *out_count = 0;

    uint8_t fifo_stat = 0;
    esp_err_t err = read_regs(REG_FIFO_SAMPLES, &fifo_stat, 1);
    if (err != ESP_OK) return err;

    uint16_t n = (uint16_t)(fifo_stat & 0x3FU);
    if (n > max_samples) n = max_samples;
    if (n == 0) return ESP_OK;

    for (uint16_t i = 0; i < n; i++) {
        uint8_t raw[6] = {0};
        err = read_regs(REG_OUT_X_L, raw, sizeof(raw));
        if (err != ESP_OK) {
            *out_count = i;
            return err;
        }
        int16_t rx = (int16_t)((uint16_t)raw[0] | ((uint16_t)raw[1] << 8));
        int16_t ry = (int16_t)((uint16_t)raw[2] | ((uint16_t)raw[3] << 8));
        int16_t rz = (int16_t)((uint16_t)raw[4] | ((uint16_t)raw[5] << 8));
        out[i].ax_g = (float)rx * ACC_SCALE_4G;
        out[i].ay_g = (float)ry * ACC_SCALE_4G;
        out[i].az_g = (float)rz * ACC_SCALE_4G;
    }
    *out_count = n;
    return ESP_OK;
}

esp_err_t kx_lis2dw12_read_single(kx_acc_sample_t *out) {
    if (out == NULL) return ESP_ERR_INVALID_ARG;
    uint8_t raw[6] = {0};
    esp_err_t err = read_regs(REG_OUT_X_L, raw, sizeof(raw));
    if (err != ESP_OK) return err;
    int16_t rx = (int16_t)((uint16_t)raw[0] | ((uint16_t)raw[1] << 8));
    int16_t ry = (int16_t)((uint16_t)raw[2] | ((uint16_t)raw[3] << 8));
    int16_t rz = (int16_t)((uint16_t)raw[4] | ((uint16_t)raw[5] << 8));
    out->ax_g = (float)rx * ACC_SCALE_4G;
    out->ay_g = (float)ry * ACC_SCALE_4G;
    out->az_g = (float)rz * ACC_SCALE_4G;
    return ESP_OK;
}
