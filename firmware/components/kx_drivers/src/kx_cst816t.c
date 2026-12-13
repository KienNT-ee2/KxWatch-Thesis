#include "kx_cst816t.h"

#include "board_pins.h"
#include "esp_log.h"
#include "kx_board.h"

static const char *TAG = "kx_cst816t";

#define REG_GESTURE_ID      0x01
#define REG_CHIP_ID         0xA7
#define REG_SLEEP_MODE      0xE5
#define I2C_TIMEOUT_MS      50

static i2c_master_dev_handle_t s_dev = NULL;

esp_err_t kx_cst816t_init(i2c_master_bus_handle_t bus) {
    if (bus == NULL) return ESP_ERR_INVALID_ARG;

    /* Ensure inverted-logic reset was applied before probing CST816T */
    board_tp_reset();

    if (s_dev == NULL) {
        i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = KX_I2C_ADDR_CST816T,
            .scl_speed_hz = KX_I2C_TOUCH_FREQ_HZ,
        };
        esp_err_t err = i2c_master_bus_add_device(bus, &dev_cfg, &s_dev);
        if (err != ESP_OK) return err;
    }

    uint8_t chip_id = 0;
    esp_err_t err = kx_cst816t_read_chip_id(&chip_id);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "CST816T ChipID = 0x%02X", chip_id);
    } else {
        ESP_LOGW(TAG, "CST816T probe returned %s (normal if untouched/asleep)", esp_err_to_name(err));
    }
    return err;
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
