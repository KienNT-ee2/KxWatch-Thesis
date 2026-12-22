#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TMP117_DEVICE_ID_REG        0x0F
#define TMP117_DEVICE_ID_VAL        0x0117
#define TMP117_LSB_C                0.0078125f

/* TMP117 Configuration register (0x01) status bits */
#define TMP117_CFG_HIGH_ALERT_BIT   (1U << 15)
#define TMP117_CFG_LOW_ALERT_BIT    (1U << 14)
#define TMP117_CFG_DATA_READY_BIT   (1U << 13)
#define TMP117_CFG_EEPROM_BUSY_BIT  (1U << 12)

/** Hardware internal averaging (AVG[6:5]) — controls conversion time & noise */
typedef enum {
    KX_TMP117_AVG_1  = 0, /*!< 1 sample   (~15.5 ms conversion) */
    KX_TMP117_AVG_8  = 1, /*!< 8 samples  (~125 ms, KxWatch default) */
    KX_TMP117_AVG_32 = 2, /*!< 32 samples (~500 ms) */
    KX_TMP117_AVG_64 = 3, /*!< 64 samples (~1000 ms, lowest noise) */
} kx_tmp117_avg_t;

/** Continuous conversion cycle time (CONV[9:7]) */
typedef enum {
    KX_TMP117_CONV_15P5MS = 0,
    KX_TMP117_CONV_125MS  = 1,
    KX_TMP117_CONV_250MS  = 2,
    KX_TMP117_CONV_500MS  = 3,
    KX_TMP117_CONV_1S     = 4,
    KX_TMP117_CONV_4S     = 5,
    KX_TMP117_CONV_8S     = 6,
    KX_TMP117_CONV_16S    = 7,
} kx_tmp117_conv_t;

esp_err_t kx_tmp117_init(i2c_master_bus_handle_t bus);
uint32_t kx_tmp117_get_i2c_freq_hz(void);
esp_err_t kx_tmp117_read_device_id(uint16_t *out_id);
esp_err_t kx_tmp117_read_config(uint16_t *out_cfg);
esp_err_t kx_tmp117_read_offset_c(float *out_offset_c);
/** Put TMP117 in Shutdown mode (~150 nA) */
esp_err_t kx_tmp117_shutdown(void);
/** Trigger One-Shot conversion with default AVG=8 (call at sec 28 of epoch) */
esp_err_t kx_tmp117_trigger_oneshot(void);
/** Trigger One-Shot conversion with selectable hardware averaging */
esp_err_t kx_tmp117_trigger_oneshot_avg(kx_tmp117_avg_t avg);
/** Start Continuous conversion mode with selectable averaging and cycle time */
esp_err_t kx_tmp117_start_continuous(kx_tmp117_avg_t avg, kx_tmp117_conv_t conv);
/** Read last converted temperature in Celsius (call at sec 29 of epoch) */
esp_err_t kx_tmp117_read_temp_c(float *out_temp_c);
/** Read both raw signed 16-bit register value and temperature in Celsius */
esp_err_t kx_tmp117_read_raw_and_temp(int16_t *out_raw, float *out_temp_c);
/** Nominal conversion time in ms for a given AVG setting */
uint32_t kx_tmp117_conversion_time_ms(kx_tmp117_avg_t avg);

#ifdef __cplusplus
}
#endif
