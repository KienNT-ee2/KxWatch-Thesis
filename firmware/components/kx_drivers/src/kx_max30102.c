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
static bool s_last_alc_ovf = false;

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

    if (s_dev != NULL) {
        (void)i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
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
            .device_address = KX_I2C_ADDR_MAX30102,
            .scl_speed_hz = freq,
        };
        esp_err_t err = i2c_master_bus_add_device(bus, &dev_cfg, &s_dev);
        if (err != ESP_OK) {
            last_err = err;
            continue;
        }

        uint8_t part_id = 0;
        err = kx_max30102_read_part_id(&part_id);
        if (err == ESP_OK && part_id == MAX30102_PART_ID_VAL) {
            ESP_LOGI(TAG, "Detected MAX30102 at 7-bit 0x%02X @ %lu Hz | PART_ID=0x%02X",
                     KX_I2C_ADDR_MAX30102, (unsigned long)freq, part_id);
            /* Soft reset */
            err = write_reg(REG_MODE_CONFIG, 0x40);
            if (err != ESP_OK) {
                (void)i2c_master_bus_rm_device(s_dev);
                s_dev = NULL;
                last_err = err;
                continue;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
            return ESP_OK;
        }

        if (err == ESP_OK) {
            ESP_LOGW(TAG, "Addr 0x%02X @ %lu Hz replied unexpected PART_ID=0x%02X (expected 0x%02X)",
                     KX_I2C_ADDR_MAX30102, (unsigned long)freq, part_id, MAX30102_PART_ID_VAL);
            last_err = ESP_ERR_INVALID_RESPONSE;
        } else {
            last_err = err;
        }

        (void)i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
    }

    ESP_LOGE(TAG, "MAX30102 not found at 7-bit 0x%02X @ 400k/100k (%s)",
             KX_I2C_ADDR_MAX30102, esp_err_to_name(last_err));
    return last_err;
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

    /* SMP_AVE=4 (0x40), FIFO_ROLLOVER_EN=1 (0x10), A_FULL=7 (32-7=25 samples = 0.5s @ 50Hz eff) */
    err = write_reg(REG_FIFO_CONFIG, 0x57);
    if (err != ESP_OK) return err;

    /* ADC_RGE=8192nA (0x40), SR=200Hz (0x08 -> /4 avg = 50Hz FIFO), LED_PW=411us 18-bit (0x03) */
    err = write_reg(REG_SPO2_CONFIG, 0x4B);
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

esp_err_t kx_max30102_set_led_pa(uint8_t led_red_pa, uint8_t led_ir_pa) {
    esp_err_t err = write_reg(REG_LED1_PA, led_red_pa);
    if (err != ESP_OK) return err;
    return write_reg(REG_LED2_PA, led_ir_pa);
}

esp_err_t kx_max30102_set_shutdown(bool enable) {
    return write_reg(REG_MODE_CONFIG, enable ? 0x83 : 0x03);
}

esp_err_t kx_max30102_probe_ir_wearing(uint8_t ir_led_pa, uint32_t *out_ir_raw) {
    if (out_ir_raw == NULL) return ESP_ERR_INVALID_ARG;
    *out_ir_raw = 0U;

    /* Disable interrupts & reset FIFO so probe never spurs PPG_INT */
    esp_err_t err = write_reg(REG_INTR_ENABLE_1, 0x00);
    if (err != ESP_OK) return err;
    (void)write_reg(REG_INTR_ENABLE_2, 0x00);
    (void)write_reg(REG_FIFO_WR_PTR, 0x00);
    (void)write_reg(REG_OVF_COUNTER, 0x00);
    (void)write_reg(REG_FIFO_RD_PTR, 0x00);

    /* SMP_AVE=1 (0x00), FIFO_ROLLOVER_EN=1 (0x10); same 8192nA/200Hz/411us ADC scale as normal mode */
    err = write_reg(REG_FIFO_CONFIG, 0x10);
    if (err != ESP_OK) {
        (void)kx_max30102_set_shutdown(true);
        return err;
    }
    err = write_reg(REG_SPO2_CONFIG, 0x4B);
    if (err != ESP_OK) {
        (void)kx_max30102_set_shutdown(true);
        return err;
    }

    /* Red LED completely OFF (0 mA); IR LED at calibrated proximity current for ~20 ms (~3-4 samples) */
    (void)write_reg(REG_LED1_PA, 0x00);
    (void)write_reg(REG_LED2_PA, ir_led_pa);
    err = write_reg(REG_MODE_CONFIG, 0x03);
    if (err != ESP_OK) {
        (void)kx_max30102_set_shutdown(true);
        return err;
    }

    vTaskDelay(pdMS_TO_TICKS(22));

    kx_ppg_sample_t samples[8];
    uint16_t cnt = 0;
    esp_err_t rd_err = kx_max30102_read_fifo(samples, 8, &cnt);

    /* Immediately return MAX30102 to hardware shutdown (~0.7 uA) to preserve thermal isolation */
    (void)write_reg(REG_LED2_PA, 0x00);
    (void)write_reg(REG_MODE_CONFIG, 0x83);

    if (rd_err != ESP_OK) return rd_err;
    if (cnt == 0U) return ESP_ERR_TIMEOUT;

    /* Skip first wake-up settling sample if multiple samples are available */
    uint16_t start = (cnt > 1U) ? 1U : 0U;
    uint64_t sum_ir = 0;
    uint16_t n = 0;
    for (uint16_t i = start; i < cnt; i++) {
        sum_ir += samples[i].ir;
        n++;
    }
    *out_ir_raw = (n > 0U) ? (uint32_t)(sum_ir / n) : 0U;
    return ESP_OK;
}

bool kx_max30102_last_alc_ovf(void) {
    return s_last_alc_ovf;
}

esp_err_t kx_max30102_read_fifo(kx_ppg_sample_t *out, uint16_t max_samples, uint16_t *out_count) {
    if (out == NULL || out_count == NULL) return ESP_ERR_INVALID_ARG;
    *out_count = 0;

    /* Clear interrupt status registers (bit 5 of INTR_STATUS_1 = ALC_OVF ambient light overflow) */
    uint8_t intr[2] = {0};
    (void)read_regs(REG_INTR_STATUS_1, intr, 2);
    s_last_alc_ovf = ((intr[0] & 0x20U) != 0U);

    uint8_t ptrs[3] = {0};
    esp_err_t err = read_regs(REG_FIFO_WR_PTR, ptrs, 3);
    if (err != ESP_OK) return err;

    uint8_t wr_ptr = ptrs[0] & 0x1FU;
    uint8_t ovf_cnt = ptrs[1] & 0x1FU;
    uint8_t rd_ptr = ptrs[2] & 0x1FU;
    uint16_t avail = (uint16_t)((wr_ptr - rd_ptr) & 0x1FU);
    if (avail == 0 && ((intr[0] & 0x80U) || ovf_cnt > 0U)) {
        avail = 32;
    }
    if (avail > max_samples) avail = max_samples;
    if (avail > KX_MAX_BATCH_SAMPLES) avail = KX_MAX_BATCH_SAMPLES;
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
