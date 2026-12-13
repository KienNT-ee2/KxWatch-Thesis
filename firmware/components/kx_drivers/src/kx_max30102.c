#include "kx_max30102.h"

#include "board_pins.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "kx_max30102";

#define REG_INTR_STATUS_1   0x00
#define REG_INTR_STATUS_2   0x01
#define REG_INTR_ENABLE_1   0x02
#define REG_INTR_ENABLE_2   0x03
#define REG_FIFO_WR_PTR     0x04
#define REG_OVF_COUNTER     0x05
#define REG_FIFO_RD_PTR     0x06
#define REG_FIFO_DATA       0x07
#define REG_FIFO_CONFIG     0x08
#define REG_MODE_CONFIG     0x09
#define REG_SPO2_CONFIG     0x0A
#define REG_LED1_PA         0x0C
#define REG_LED2_PA         0x0D
#define REG_PART_ID         0xFF

#define I2C_TIMEOUT_MS      50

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

esp_err_t kx_max30102_init(i2c_master_bus_handle_t bus) {
    if (bus == NULL) return ESP_ERR_INVALID_ARG;

    if (s_dev == NULL) {
        i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = KX_I2C_ADDR_MAX30102,
            .scl_speed_hz = KX_I2C_SENS_FREQ_HZ,
        };
        esp_err_t err = i2c_master_bus_add_device(bus, &dev_cfg, &s_dev);
        if (err != ESP_OK) return err;
    }

    uint8_t part_id = 0;
    esp_err_t err = kx_max30102_read_part_id(&part_id);
    if (err != ESP_OK) return err;
    if (part_id != MAX30102_PART_ID_VAL) {
        ESP_LOGE(TAG, "Unexpected PART_ID=0x%02X (expected 0x%02X)", part_id, MAX30102_PART_ID_VAL);
        return ESP_ERR_INVALID_RESPONSE;
    }

    /* Soft reset */
    err = write_reg(REG_MODE_CONFIG, 0x40);
    if (err != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(10));
    return ESP_OK;
}

esp_err_t kx_max30102_read_part_id(uint8_t *out_id) {
    if (out_id == NULL) return ESP_ERR_INVALID_ARG;
    return read_regs(REG_PART_ID, out_id, 1);
}

esp_err_t kx_max30102_config_sleep_fifo(uint8_t led_red_pa, uint8_t led_ir_pa) {
    esp_err_t err;
    /* Clear FIFO pointers */
    err = write_reg(REG_FIFO_WR_PTR, 0x00);
    if (err != ESP_OK) return err;
    err = write_reg(REG_OVF_COUNTER, 0x00);
    if (err != ESP_OK) return err;
    err = write_reg(REG_FIFO_RD_PTR, 0x00);
    if (err != ESP_OK) return err;

    /* SMP_AVE=1 (0x00), FIFO_ROLLOVER_EN=1 (0x10), A_FULL=7 (32-7=25 samples = 0.5s @ 50Hz) */
    err = write_reg(REG_FIFO_CONFIG, 0x17);
    if (err != ESP_OK) return err;

    /* ADC_RGE=4096nA (0x20), SR=50Hz (0x00), LED_PW=411us 18-bit (0x03) */
    err = write_reg(REG_SPO2_CONFIG, 0x23);
    if (err != ESP_OK) return err;

    err = write_reg(REG_LED1_PA, led_red_pa);
    if (err != ESP_OK) return err;
    err = write_reg(REG_LED2_PA, led_ir_pa);
    if (err != ESP_OK) return err;

    /* Enable A_FULL interrupt on PPG_INT (GPIO6) */
    err = write_reg(REG_INTR_ENABLE_1, 0x80);
    if (err != ESP_OK) return err;
    err = write_reg(REG_INTR_ENABLE_2, 0x00);
    if (err != ESP_OK) return err;

    /* SpO2 mode (Red + IR) */
    return write_reg(REG_MODE_CONFIG, 0x03);
}

esp_err_t kx_max30102_set_shutdown(bool enable) {
    return write_reg(REG_MODE_CONFIG, enable ? 0x83 : 0x03);
}

esp_err_t kx_max30102_read_fifo(kx_ppg_sample_t *out, uint16_t max_samples, uint16_t *out_count) {
    if (out == NULL || out_count == NULL) return ESP_ERR_INVALID_ARG;
    *out_count = 0;

    /* Clear interrupt status registers */
    uint8_t intr[2] = {0};
    (void)read_regs(REG_INTR_STATUS_1, intr, 2);

    uint8_t ptrs[3] = {0};
    esp_err_t err = read_regs(REG_FIFO_WR_PTR, ptrs, 3);
    if (err != ESP_OK) return err;

    uint8_t wr_ptr = ptrs[0] & 0x1FU;
    uint8_t rd_ptr = ptrs[2] & 0x1FU;
    uint16_t avail = (uint16_t)((wr_ptr - rd_ptr) & 0x1FU);
    if (avail == 0 && (intr[0] & 0x80U)) {
        avail = 32;
    }
    if (avail > max_samples) avail = max_samples;
    if (avail == 0) return ESP_OK;

    uint8_t buf[KX_MAX_BATCH_SAMPLES * 6];
    err = read_regs(REG_FIFO_DATA, buf, (size_t)avail * 6U);
    if (err != ESP_OK) return err;

    for (uint16_t i = 0; i < avail; i++) {
        const uint8_t *p = &buf[i * 6U];
        uint32_t red = (((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2]) & 0x3FFFFUL;
        uint32_t ir  = (((uint32_t)p[3] << 16) | ((uint32_t)p[4] << 8) | p[5]) & 0x3FFFFUL;
        out[i].red = red;
        out[i].ir  = ir;
    }
    *out_count = avail;
    return ESP_OK;
}
