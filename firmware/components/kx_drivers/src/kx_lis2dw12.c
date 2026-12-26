#include "kx_lis2dw12.h"

#include "board_pins.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "kx_lis2dw12";

#define REG_WHO_AM_I        0x0F
#define REG_CTRL1           0x20
#define REG_CTRL2           0x21
#define REG_CTRL4_INT1      0x23
#define REG_CTRL6           0x25
#define REG_STATUS          0x27
#define REG_OUT_X_L         0x28
#define REG_FIFO_CTRL       0x2E
#define REG_FIFO_SAMPLES    0x2F
#define REG_WAKE_UP_THS     0x34
#define REG_WAKE_UP_DUR     0x35
#define REG_WAKE_UP_SRC     0x38
#define REG_ALL_INT_SRC     0x3B
#define REG_CTRL7           0x3F

#define I2C_TIMEOUT_MS      50
/* Full-scale +/-4g, left-justified signed 16-bit -> 4.0 / 32768.0 g/LSB */
#define ACC_SCALE_4G        (4.0f / 32768.0f)

static i2c_master_dev_handle_t s_dev = NULL;
static uint8_t s_active_addr = 0;
static uint32_t s_active_freq_hz = 0;
static float s_scale_g = ACC_SCALE_4G;

static esp_err_t write_reg(uint8_t reg, uint8_t val) {
    if (s_dev == NULL) return ESP_ERR_INVALID_STATE;
    uint8_t buf[2] = {reg, val};
    return i2c_master_transmit(s_dev, buf, sizeof(buf), I2C_TIMEOUT_MS);
}

static esp_err_t read_regs(uint8_t reg, uint8_t *dst, size_t len) {
    if (s_dev == NULL) return ESP_ERR_INVALID_STATE;
    return i2c_master_transmit_receive(s_dev, &reg, 1, dst, len, I2C_TIMEOUT_MS);
}

uint8_t kx_lis2dw12_get_i2c_addr(void) {
    return s_active_addr;
}

uint32_t kx_lis2dw12_get_i2c_freq_hz(void) {
    return s_active_freq_hz;
}

float kx_lis2dw12_odr_to_hz(kx_lis2dw12_odr_t odr) {
    switch (odr) {
    case KX_LIS2DW12_ODR_12P5HZ: return 12.5f;
    case KX_LIS2DW12_ODR_25HZ:   return 25.0f;
    case KX_LIS2DW12_ODR_50HZ:   return 50.0f;
    case KX_LIS2DW12_ODR_100HZ:  return 100.0f;
    default:                     return 25.0f;
    }
}

float kx_lis2dw12_fs_to_g(kx_lis2dw12_fs_t fs) {
    switch (fs) {
    case KX_LIS2DW12_FS_2G:  return 2.0f;
    case KX_LIS2DW12_FS_4G:  return 4.0f;
    case KX_LIS2DW12_FS_8G:  return 8.0f;
    case KX_LIS2DW12_FS_16G: return 16.0f;
    default:                 return 4.0f;
    }
}

esp_err_t kx_lis2dw12_init(i2c_master_bus_handle_t bus) {
    if (bus == NULL) return ESP_ERR_INVALID_ARG;

    if (s_dev != NULL) {
        (void)i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
        s_active_addr = 0;
        s_active_freq_hz = 0;
    }

    /* Try both 7-bit LIS2DW12 addresses:
     *  - 0x19 (SA0=VDD, 8-bit W=0x32/R=0x33) — matches KxWatch-Sensors-ver3 schematic
     *  - 0x18 (SA0=GND, 8-bit W=0x30/R=0x31) — fallback if SA0 is pulled low/shorted
     * Also fall back from 400 kHz to 100 kHz in case I2C0 external pull-ups are weak/DNP.
     */
    static const uint8_t k_addrs[] = {
        KX_I2C_ADDR_LIS2DW12,
        KX_I2C_ADDR_LIS2DW12_ALT,
    };
    static const uint32_t k_freqs[] = {
        KX_I2C_SENS_FREQ_HZ,
        KX_I2C_SENS_SAFE_FREQ_HZ,
    };

    esp_err_t last_err = ESP_ERR_NOT_FOUND;

    for (size_t fi = 0; fi < (sizeof(k_freqs) / sizeof(k_freqs[0])); fi++) {
        for (size_t ai = 0; ai < (sizeof(k_addrs) / sizeof(k_addrs[0])); ai++) {
            uint8_t addr = k_addrs[ai];
            uint32_t freq = k_freqs[fi];

            i2c_device_config_t dev_cfg = {
                .dev_addr_length = I2C_ADDR_BIT_LEN_7,
                .device_address = addr,
                .scl_speed_hz = freq,
            };
            esp_err_t err = i2c_master_bus_add_device(bus, &dev_cfg, &s_dev);
            if (err != ESP_OK) {
                last_err = err;
                continue;
            }

            uint8_t who = 0;
            err = kx_lis2dw12_read_who_am_i(&who);
            if (err == ESP_OK && who == LIS2DW12_WHO_AM_I_VAL) {
                s_active_addr = addr;
                s_active_freq_hz = freq;
                s_scale_g = ACC_SCALE_4G;
                ESP_LOGI(TAG,
                         "Detected LIS2DW12 at 7-bit 0x%02X (8-bit W=0x%02X/R=0x%02X) @ %lu Hz | WHO_AM_I=0x%02X",
                         addr, (unsigned)(addr << 1), (unsigned)((addr << 1) | 1U),
                         (unsigned long)freq, who);
                /* Enable BDU (bit3) + auto address increment (bit2) */
                return write_reg(REG_CTRL2, 0x0C);
            }

            if (err == ESP_OK) {
                ESP_LOGW(TAG, "Addr 0x%02X @ %lu Hz replied unexpected WHO_AM_I=0x%02X (expected 0x%02X)",
                         addr, (unsigned long)freq, who, LIS2DW12_WHO_AM_I_VAL);
                last_err = ESP_ERR_INVALID_RESPONSE;
            } else {
                last_err = err;
            }

            (void)i2c_master_bus_rm_device(s_dev);
            s_dev = NULL;
        }
    }

    ESP_LOGE(TAG, "LIS2DW12 not found at 7-bit 0x19 (8-bit 0x32/0x33) or 0x18 (8-bit 0x30/0x31) @ 400k/100k (%s)",
             esp_err_to_name(last_err));
    return last_err;
}

esp_err_t kx_lis2dw12_read_who_am_i(uint8_t *out_id) {
    if (out_id == NULL) return ESP_ERR_INVALID_ARG;
    return read_regs(REG_WHO_AM_I, out_id, 1);
}

esp_err_t kx_lis2dw12_config_fifo_ex(kx_lis2dw12_odr_t odr, kx_lis2dw12_fs_t fs,
                                     bool low_noise, uint8_t watermark) {
    if (watermark == 0 || watermark > 31) watermark = 25;
    esp_err_t err;
    /* Reset FIFO first (Bypass mode) */
    err = write_reg(REG_FIFO_CTRL, 0x00);
    if (err != ESP_OK) return err;
    /* CTRL6: FS[5:4] | LOW_NOISE[2] */
    uint8_t ctrl6 = (uint8_t)((((uint8_t)fs & 0x03U) << 4) | (low_noise ? 0x04U : 0x00U));
    err = write_reg(REG_CTRL6, ctrl6);
    if (err != ESP_OK) return err;
    s_scale_g = kx_lis2dw12_fs_to_g(fs) / 32768.0f;
    /* Stream mode (0xC0) + FIFO threshold watermark */
    err = write_reg(REG_FIFO_CTRL, (uint8_t)(0xC0U | (watermark & 0x1FU)));
    if (err != ESP_OK) return err;
    /* Route FIFO threshold interrupt to INT1 (GPIO7) */
    err = write_reg(REG_CTRL4_INT1, 0x02);
    if (err != ESP_OK) return err;
    /* Enable interrupts */
    err = write_reg(REG_CTRL7, 0x20);
    if (err != ESP_OK) return err;
    /* CTRL1: ODR[7:4] + Low-Power Mode 2 (14-bit, MODE=00, LP_MODE=01) */
    uint8_t ctrl1 = (uint8_t)((((uint8_t)odr & 0x0FU) << 4) | 0x01U);
    return write_reg(REG_CTRL1, ctrl1);
}

esp_err_t kx_lis2dw12_config_sleep_fifo(uint8_t watermark) {
    return kx_lis2dw12_config_fifo_ex(KX_LIS2DW12_ODR_25HZ, KX_LIS2DW12_FS_4G, false, watermark);
}

esp_err_t kx_lis2dw12_config_wake_on_motion(uint8_t threshold_lsb) {
    if (threshold_lsb == 0 || threshold_lsb > 63) threshold_lsb = 6;
    esp_err_t err;
    /* 1. Disable INT1 routing & interrupts first so any active FIFO watermark pin drops LOW */
    err = write_reg(REG_CTRL7, 0x00);
    if (err != ESP_OK) return err;
    err = write_reg(REG_CTRL4_INT1, 0x00);
    if (err != ESP_OK) return err;
    err = write_reg(REG_FIFO_CTRL, 0x00); /* Disable FIFO */
    if (err != ESP_OK) return err;
    err = write_reg(REG_CTRL6, 0x10); /* +/-4g, FDS=0 (internal slope/HPF for wake-up) */
    if (err != ESP_OK) return err;
    s_scale_g = ACC_SCALE_4G;
    /* Require 1 ODR sample (80ms @ 12.5Hz) sustained above threshold to reject single-sample noise */
    err = write_reg(REG_WAKE_UP_DUR, 0x20);
    if (err != ESP_OK) return err;
    err = write_reg(REG_WAKE_UP_THS, (uint8_t)(threshold_lsb & 0x3FU));
    if (err != ESP_OK) return err;
    /* 2. Start 12.5 Hz Low-Power Mode 1 (~1.6 uA) and wait >= 2 ODR cycles (~200ms)
     *    so the internal wake-up reference settles BEFORE enabling INT1 (prevents instant
     *    0g->1g transient wakeup / Deep Sleep reset loop!). */
    err = write_reg(REG_CTRL1, 0x20);
    if (err != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(200));

    /* 3. Clear any latched wake-up / interrupt status bits before routing to INT1 */
    uint8_t dummy = 0;
    (void)read_regs(REG_WAKE_UP_SRC, &dummy, 1);
    (void)read_regs(REG_ALL_INT_SRC, &dummy, 1);

    /* 4. Route Wake-Up interrupt to INT1 (GPIO7 RTC GPIO for Deep Sleep EXT1) */
    err = write_reg(REG_CTRL4_INT1, 0x20);
    if (err != ESP_OK) return err;
    return write_reg(REG_CTRL7, 0x20);
}

esp_err_t kx_lis2dw12_power_down(void) {
    esp_err_t err = write_reg(REG_FIFO_CTRL, 0x00);
    if (err != ESP_OK) return err;
    err = write_reg(REG_CTRL7, 0x00);
    if (err != ESP_OK) return err;
    return write_reg(REG_CTRL1, 0x00);
}

esp_err_t kx_lis2dw12_read_status(uint8_t *out_status, uint8_t *out_fifo_samples,
                                  uint8_t *out_wake_src) {
    esp_err_t err = ESP_OK;
    if (out_status != NULL) {
        err = read_regs(REG_STATUS, out_status, 1);
        if (err != ESP_OK) return err;
    }
    if (out_fifo_samples != NULL) {
        err = read_regs(REG_FIFO_SAMPLES, out_fifo_samples, 1);
        if (err != ESP_OK) return err;
    }
    if (out_wake_src != NULL) {
        err = read_regs(REG_WAKE_UP_SRC, out_wake_src, 1);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}

esp_err_t kx_lis2dw12_read_ctrl_regs(uint8_t *out_ctrl1, uint8_t *out_ctrl4,
                                     uint8_t *out_ctrl6, uint8_t *out_fifo_ctrl) {
    esp_err_t err = ESP_OK;
    if (out_ctrl1 != NULL) {
        err = read_regs(REG_CTRL1, out_ctrl1, 1);
        if (err != ESP_OK) return err;
    }
    if (out_ctrl4 != NULL) {
        err = read_regs(REG_CTRL4_INT1, out_ctrl4, 1);
        if (err != ESP_OK) return err;
    }
    if (out_ctrl6 != NULL) {
        err = read_regs(REG_CTRL6, out_ctrl6, 1);
        if (err != ESP_OK) return err;
    }
    if (out_fifo_ctrl != NULL) {
        err = read_regs(REG_FIFO_CTRL, out_fifo_ctrl, 1);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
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
        out[i].ax_g = (float)rx * s_scale_g;
        out[i].ay_g = (float)ry * s_scale_g;
        out[i].az_g = (float)rz * s_scale_g;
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
    out->ax_g = (float)rx * s_scale_g;
    out->ay_g = (float)ry * s_scale_g;
    out->az_g = (float)rz * s_scale_g;
    return ESP_OK;
}
