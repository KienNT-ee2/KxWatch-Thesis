#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "board_pins.h"
#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize Tier-1 HAL board peripherals (GPIO safe states, I2C0, I2C1, SPI2, ADC1).
 *
 * In CONFIG_KX_MOCK_MODE=y, skips physical I2C/SPI bus creation unless force_hw_buses=true
 * (used by kx_bringup CLI).
 *
 * @param force_hw_buses Set true in Bring-up CLI to always initialize real I2C0/I2C1/SPI2.
 * @return ESP_OK on success.
 */
esp_err_t kx_board_init(bool force_hw_buses);

/**
 * @brief Get I2C_NUM_0 master bus handle (Single-Owner: sensor_acq_task / bringup).
 */
i2c_master_bus_handle_t kx_board_i2c0_get_bus(void);

/**
 * @brief Get I2C_NUM_1 master bus handle (Single-Owner: ui_task / bringup).
 */
i2c_master_bus_handle_t kx_board_i2c1_get_bus(void);

/**
 * @brief Attempt I2C_NUM_0 bus recovery after NACK/timeout (e.g., 1.8V pull-up glitch).
 */
esp_err_t kx_board_i2c0_recover(void);

/**
 * @brief Attempt I2C_NUM_1 bus recovery after NACK/timeout on CST816T touch bus.
 */
esp_err_t kx_board_i2c1_recover(void);

/**
 * @brief Idempotently install the ESP-IDF GPIO ISR service once across all components
 *        (prevents spurious "GPIO isr service already installed" error logs at boot).
 */
esp_err_t kx_board_ensure_gpio_isr_service(void);

/**
 * @brief Inverted-logic reset sequence for CST816T touch controller (GPIO47 via NMOS J8).
 *        Executes: GPIO47 = 1 (10 ms) -> GPIO47 = 0 (100 ms).
 */
void board_tp_reset(void);

/**
 * @brief Measure battery voltage in millivolts via switched resistor divider (GPIO1/GPIO2).
 *        Executes: GPIO2 = 1 -> wait 10 ms -> 32 spaced ADC samples (middle-50% trimmed mean)
 *        -> GPIO2 = 0 -> float * 5.7.
 *        In CONFIG_KX_MOCK_MODE (when hardware ADC is not attached), returns a realistic
 *        simulated Li-Po voltage unless real_adc=true.
 *
 * @param out_mv Output battery voltage in mV.
 * @return ESP_OK on success.
 */
esp_err_t board_battery_read_mv(uint32_t *out_mv);

/**
 * @brief Force real hardware ADC battery measurement (for bring-up checklist).
 */
esp_err_t board_battery_read_mv_hw(uint32_t *out_mv, uint32_t *out_adc_mv);

/**
 * @brief Convert Li-Po cell voltage (3000..4200 mV) to percentage (0..100%).
 */
uint8_t board_battery_mv_to_pct(uint32_t mv);

/**
 * @brief Get 32-bit KxWatch device ID (last 4 bytes of ESP32-S3 base MAC).
 */
uint32_t kx_board_get_device_id(void);

/**
 * @brief Log ESP32-S3 chip, Flash, Internal RAM, and Octal PSRAM diagnostics.
 */
void kx_board_log_hardware_info(void);

#ifdef __cplusplus
}
#endif
