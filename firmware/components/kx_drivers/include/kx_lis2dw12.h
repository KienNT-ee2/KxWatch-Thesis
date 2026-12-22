#pragma once

#include "driver/i2c_master.h"
#include "esp_err.h"
#include "kx_sensor_types.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LIS2DW12_WHO_AM_I_REG 0x0F
#define LIS2DW12_WHO_AM_I_VAL 0x44

/* FIFO_SAMPLES (0x2F) status bits */
#define LIS2DW12_FIFO_FTH_BIT (1U << 7)
#define LIS2DW12_FIFO_OVR_BIT (1U << 6)
#define LIS2DW12_FIFO_DIFF_MASK 0x3FU

/* WAKE_UP_SRC (0x38) status bits */
#define LIS2DW12_WU_IA_BIT (1U << 3)
#define LIS2DW12_WU_X_BIT (1U << 2)
#define LIS2DW12_WU_Y_BIT (1U << 1)
#define LIS2DW12_WU_Z_BIT (1U << 0)

/** Full-scale measurement range (CTRL6 FS[5:4]) */
typedef enum {
  KX_LIS2DW12_FS_2G = 0, /*!< +/-2g  (0.244 mg/LSB @ 14-bit) */
  KX_LIS2DW12_FS_4G = 1, /*!< +/-4g  (0.488 mg/LSB @ 14-bit, KxWatch default) */
  KX_LIS2DW12_FS_8G = 2, /*!< +/-8g  (0.976 mg/LSB @ 14-bit) */
  KX_LIS2DW12_FS_16G = 3, /*!< +/-16g (1.952 mg/LSB @ 14-bit) */
} kx_lis2dw12_fs_t;

/** Output Data Rate (CTRL1 ODR[7:4]) */
typedef enum {
  KX_LIS2DW12_ODR_12P5HZ = 2, /*!< 12.5 Hz */
  KX_LIS2DW12_ODR_25HZ = 3,   /*!< 25 Hz (KxWatch sleep default) */
  KX_LIS2DW12_ODR_50HZ = 4,   /*!< 50 Hz */
  KX_LIS2DW12_ODR_100HZ = 5,  /*!< 100 Hz */
} kx_lis2dw12_odr_t;

esp_err_t kx_lis2dw12_init(i2c_master_bus_handle_t bus);
/** Return detected 7-bit I2C address (0x19 or 0x18), or 0 if not initialized */
uint8_t kx_lis2dw12_get_i2c_addr(void);
/** Return active I2C clock frequency in Hz (400000 or 100000) */
uint32_t kx_lis2dw12_get_i2c_freq_hz(void);
esp_err_t kx_lis2dw12_read_who_am_i(uint8_t *out_id);
/** Configure 25 Hz Low-Power Mode 2, +/-4g, FIFO Stream watermark=25 -> INT1 */
esp_err_t kx_lis2dw12_config_sleep_fifo(uint8_t watermark);
/** Configure FIFO Stream mode with selectable ODR, Full-Scale, Low-Noise, and
 * watermark -> INT1 */
esp_err_t kx_lis2dw12_config_fifo_ex(kx_lis2dw12_odr_t odr, kx_lis2dw12_fs_t fs,
                                     bool low_noise, uint8_t watermark);
/** Configure 12.5 Hz LP Mode 1 Wake-on-Motion -> INT1 (GPIO7 EXT1 Deep Sleep
 * wakeup) */
esp_err_t kx_lis2dw12_config_wake_on_motion(uint8_t threshold_lsb);
/** Put LIS2DW12 in Power-Down mode (~50 nA) */
esp_err_t kx_lis2dw12_power_down(void);
/** Read STATUS (0x27), FIFO_SAMPLES (0x2F), and WAKE_UP_SRC (0x38) registers
 * (nullable outputs) */
esp_err_t kx_lis2dw12_read_status(uint8_t *out_status,
                                  uint8_t *out_fifo_samples,
                                  uint8_t *out_wake_src);
/** Read CTRL1 (0x20), CTRL4_INT1 (0x23), CTRL6 (0x25), FIFO_CTRL (0x2E)
 * (nullable outputs) */
esp_err_t kx_lis2dw12_read_ctrl_regs(uint8_t *out_ctrl1, uint8_t *out_ctrl4,
                                     uint8_t *out_ctrl6,
                                     uint8_t *out_fifo_ctrl);
/** Read all available samples from hardware FIFO (up to max_samples) */
esp_err_t kx_lis2dw12_read_fifo(kx_acc_sample_t *out, uint16_t max_samples,
                                uint16_t *out_count);
/** Read single XYZ sample (for bring-up) */
esp_err_t kx_lis2dw12_read_single(kx_acc_sample_t *out);
/** Return nominal ODR in Hz for a given enum setting */
float kx_lis2dw12_odr_to_hz(kx_lis2dw12_odr_t odr);
/** Return Full-Scale range in g (2, 4, 8, or 16) */
float kx_lis2dw12_fs_to_g(kx_lis2dw12_fs_t fs);

#ifdef __cplusplus
}
#endif
