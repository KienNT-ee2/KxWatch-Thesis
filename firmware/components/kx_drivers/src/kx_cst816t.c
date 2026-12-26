#include "kx_cst816t.h"

#include <stdatomic.h>

#include "board_pins.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kx_board.h"

static const char *TAG = "kx_cst816t";

#define REG_GESTURE_ID      0x01
#define REG_CHIP_ID         0xA7
#define REG_SLEEP_MODE      0xE5
#define I2C_TIMEOUT_MS      50

static i2c_master_dev_handle_t s_dev = NULL;
static _Atomic bool s_probed = false;
static _Atomic uint32_t s_active_freq_hz = 0;

static esp_err_t attach_dev_at_freq(i2c_master_bus_handle_t bus, uint32_t freq_hz) {
    if (s_dev != NULL) {
        (void)i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
    }
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = KX_I2C_ADDR_CST816T,
        .scl_speed_hz = freq_hz,
    };
    esp_err_t err = i2c_master_bus_add_device(bus, &dev_cfg, &s_dev);
    if (err == ESP_OK) {
        atomic_store(&s_active_freq_hz, freq_hz);
    }
    return err;
}

esp_err_t kx_cst816t_init(i2c_master_bus_handle_t bus) {
    if (bus == NULL) return ESP_ERR_INVALID_ARG;

    atomic_store(&s_probed, false);

    /* Ensure inverted-logic reset was applied (GPIO47=1 10ms -> GPIO47=0 100ms) */
    board_tp_reset();

    /* Reset I2C1 FSM once after TP reset pulse in case CST816T glitched SDA/SCL during reset */
    (void)i2c_master_bus_reset(bus);

    /* Try 100 kHz first (most reliable over 18-pin FPC), then 400 kHz if desired;
     * actually probe 100 kHz -> retry after 50ms -> keep 100 kHz even if asleep! */
    static const uint32_t k_freqs[] = {
        KX_I2C_TOUCH_SAFE_FREQ_HZ,
        KX_I2C_TOUCH_FREQ_HZ,
    };

    esp_err_t last_err = ESP_ERR_INVALID_STATE;
    for (size_t fi = 0; fi < (sizeof(k_freqs) / sizeof(k_freqs[0])); fi++) {
        uint32_t freq = k_freqs[fi];
        esp_err_t add_err = attach_dev_at_freq(bus, freq);
        if (add_err != ESP_OK) {
            last_err = add_err;
            continue;
        }

        for (int attempt = 0; attempt < 2; attempt++) {
            uint8_t chip_id = 0;
            esp_err_t err = kx_cst816t_read_chip_id(&chip_id);
            if (err == ESP_OK) {
                atomic_store(&s_probed, true);
                ESP_LOGI(TAG, "CST816T detected @ %lu kHz | ChipID = 0x%02X",
                         (unsigned long)(freq / 1000U), chip_id);
                return ESP_OK;
            }
            last_err = err;
            (void)i2c_master_bus_reset(bus);
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }

    /* Keep device attached at safe 100 kHz so first finger touch (TP_INT) can wake & read cleanly */
    (void)attach_dev_at_freq(bus, KX_I2C_TOUCH_SAFE_FREQ_HZ);
    ESP_LOGW(TAG, "CST816T probe returned %s (kept @ 100 kHz; normal if untouched/asleep, otherwise check J3 FPC / GPIO47)",
             esp_err_to_name(last_err));
    return last_err;
}

bool kx_cst816t_is_probed(void) {
    return atomic_load(&s_probed);
}

uint32_t kx_cst816t_get_i2c_freq_hz(void) {
    return atomic_load(&s_active_freq_hz);
}

esp_err_t kx_cst816t_read_chip_id(uint8_t *out_id) {
    if (s_dev == NULL || out_id == NULL) return ESP_ERR_INVALID_STATE;
    uint8_t reg = REG_CHIP_ID;
    return i2c_master_transmit_receive(s_dev, &reg, 1, out_id, 1, I2C_TIMEOUT_MS);
}

esp_err_t kx_cst816t_read_point(kx_touch_point_t *out_pt) {
    if (s_dev == NULL || out_pt == NULL) return ESP_ERR_INVALID_STATE;
    uint8_t reg = REG_GESTURE_ID;
    uint8_t buf[6] = {0};
    esp_err_t err = i2c_master_transmit_receive(s_dev, &reg, 1, buf, sizeof(buf), I2C_TIMEOUT_MS);
    if (err != ESP_OK) return err;

    atomic_store(&s_probed, true);
    out_pt->gesture = buf[0];
    out_pt->touched = (buf[1] > 0);
    out_pt->x = (uint16_t)(((uint16_t)(buf[2] & 0x0FU) << 8) | buf[3]);
    out_pt->y = (uint16_t)(((uint16_t)(buf[4] & 0x0FU) << 8) | buf[5]);
    return ESP_OK;
}

esp_err_t kx_cst816t_enter_sleep(void) {
    if (s_dev == NULL) return ESP_ERR_INVALID_STATE;
    uint8_t buf[2] = {REG_SLEEP_MODE, 0x03};
    return i2c_master_transmit(s_dev, buf, sizeof(buf), I2C_TIMEOUT_MS);
}
