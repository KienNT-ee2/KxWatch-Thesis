#pragma once

#include "driver/gpio.h"
#include "driver/i2c_types.h"
#include "driver/spi_master.h"
#include "esp_adc/adc_oneshot.h"

/**
 * @file board_pins.h
 * @brief Single Source of Truth pinout for KxWatch (gerber-kxwatch_Y2)
 *        MCU: ESP32-S3-WROOM-1-N16R8 (16 MB Quad Flash, 8 MB Octal PSRAM)
 *
 * CRITICAL HARDWARE CONSTRAINTS:
 *  - GPIO35, GPIO36, GPIO37 are RESERVED for Octal PSRAM (DO NOT USE!).
 *  - GPIO47 (TP_RESET_ASSERT) is INVERTED via NMOS J8: 1 = Reset, 0 = Run.
 *  - GPIO39 (BTN_HOTKEY) is NOT an RTC GPIO: Light Sleep wakeup OK, Deep Sleep
 * EXT1 NOT OK!
 *  - GPIO15 is TEMP_ALERT (no external 32.768 kHz crystal on board).
 *  - GPIO19/20 are Native USB Serial/JTAG (no UART0 header on final PCB).
 */

/* ============================================================================
 * 1. I2C_NUM_0 — Sensor Cluster (FPC 10-pin J4 <-> J1)
 *    Single-Owner: sensor_acq_task
 * ============================================================================
 */
#define KX_I2C_SENS_PORT I2C_NUM_0
#define KX_PIN_SENS_SDA GPIO_NUM_4
#define KX_PIN_SENS_SCL GPIO_NUM_5
#define KX_I2C_SENS_FREQ_HZ 400000
#define KX_I2C_SENS_SAFE_FREQ_HZ 100000

#define KX_PIN_PPG_INT GPIO_NUM_6     /* RTC GPIO, Open-Drain, Active LOW */
#define KX_PIN_ACC_INT1 GPIO_NUM_7    /* RTC GPIO, Light & Deep Sleep Wakeup */
#define KX_PIN_TEMP_ALERT GPIO_NUM_15 /* RTC GPIO, Open-Drain, Active LOW */
#define KX_PIN_PPG_LED_EN_NC GPIO_NUM_16 /* NC on Sensorboard v3 — keep input \
                                          */

/* 7-bit I2C Addresses on I2C_NUM_0 (ESP-IDF shifts <<1 internally for R/W bit) */
#define KX_I2C_ADDR_LIS2DW12 0x19     /* CS=3V3, SDO/SA0=3V3 -> WHO_AM_I=0x44 (8-bit: 0x32/0x33) */
#define KX_I2C_ADDR_LIS2DW12_ALT 0x18 /* CS=3V3, SDO/SA0=GND -> WHO_AM_I=0x44 (8-bit: 0x30/0x31) */
#define KX_I2C_ADDR_TMP117 0x48       /* ADD0=GND            -> DEVICE_ID=0x0117 */
#define KX_I2C_ADDR_MAX30102 0x57     /* Fixed               -> PART_ID=0x15 */

/* ============================================================================
 * 2. SPI2_HOST (ST7789) & I2C_NUM_1 (CST816T) — Display & Touch (FPC 18-pin J3)
 *    Single-Owner: ui_task (Core 1)
 * ============================================================================
 */
#define KX_LCD_SPI_HOST SPI2_HOST
#define KX_PIN_LCD_SCLK GPIO_NUM_12
#define KX_PIN_LCD_MOSI GPIO_NUM_11
#define KX_PIN_LCD_MISO GPIO_NUM_NC
#define KX_PIN_LCD_CS GPIO_NUM_10     /* Active LOW */
#define KX_PIN_LCD_DC GPIO_NUM_9      /* 0=Cmd, 1=Data */
#define KX_PIN_LCD_RST_N GPIO_NUM_14  /* Active LOW */
#define KX_PIN_LCD_BL_PWM GPIO_NUM_48 /* Active HIGH via NMOS J7 */

#define KX_LCD_H_RES 240
#define KX_LCD_V_RES 280 /* P169H002-CTP 1.69" ST7789V2 (240x280, +20 row offset) */
#define KX_LCD_Y_OFFSET 20
#define KX_LCD_SPI_CLK_HZ (20 * 1000 * 1000) /* 20 MHz: rock-solid over 18-pin FPC */

#define KX_I2C_TOUCH_PORT I2C_NUM_1
#define KX_PIN_TP_SDA GPIO_NUM_17
#define KX_PIN_TP_SCL GPIO_NUM_18
#define KX_I2C_TOUCH_FREQ_HZ 400000
#define KX_I2C_TOUCH_SAFE_FREQ_HZ 100000
#define KX_PIN_TP_INT GPIO_NUM_8 /* RTC GPIO, Active LOW */
#define KX_PIN_TP_RESET_ASSERT                                                 \
  GPIO_NUM_47 /* INVERTED via NMOS J8: 1=Reset, 0=Run */
#define KX_TP_RESET_LEVEL_ASSERT 1
#define KX_TP_RESET_LEVEL_RUN 0
#define KX_TP_RESET_HOLD_MS 10
#define KX_TP_RESET_WAIT_MS 100

#define KX_I2C_ADDR_CST816T 0x15 /* ChipID (0xA7) = 0xB4/0xB5/0xB6 */

/* ============================================================================
 * 3. Battery Measurement (Switched Divider), Alert & User Input
 *    Single-Owner: sys_fsm_task
 * ============================================================================
 */
#define KX_PIN_BAT_ADC GPIO_NUM_1 /* ADC1_CH0 */
#define KX_BAT_ADC_UNIT ADC_UNIT_1
#define KX_BAT_ADC_CHANNEL ADC_CHANNEL_0
#define KX_BAT_ADC_ATTEN ADC_ATTEN_DB_0 /* 0..950 mV covers 0.526..0.737 V (+25% LSB res) */
#define KX_BAT_ADC_FALLBACK_FS_MV 950   /* Fallback full-scale mV for DB_0 if eFuse cali absent */
#define KX_PIN_BATADC_EN                                                       \
  GPIO_NUM_2 /* Active HIGH: 1=Enable divider, 0=Zero leakage */
#define KX_BAT_DIVIDER_RATIO 5.7f /* (47k + 10k) / 10k = 5.7 */
#define KX_BAT_SETTLE_MS 10       /* RC tau=0.825ms -> >= 10ms settle */
#define KX_BAT_AVG_SAMPLES 32
#define KX_BAT_SAMPLE_SPACING_US 150 /* 32 * 150us = 4.8ms spans Buck-Boost PFM/PWM ripple */

#define KX_PIN_BUZZER GPIO_NUM_38 /* Active HIGH via NMOS Q1 on Sensorboard */
#define KX_BUZZER_FREQ_HZ 2700

#define KX_PIN_BTN_HOTKEY GPIO_NUM_39 /* Active LOW, NOT an RTC GPIO! */
#define KX_PIN_BOOT_BTN                                                        \
  GPIO_NUM_0 /* Dev kit BOOT button (Active LOW, RTC GPIO) */

/* Native USB-C */
#define KX_PIN_USB_DN GPIO_NUM_19
#define KX_PIN_USB_DP GPIO_NUM_20

/* ============================================================================
 * 4. Compile-time Safety Guards — Octal PSRAM Pins (GPIO35/36/37) FORBIDDEN
 * ============================================================================
 */
#define KX_IS_PSRAM_PIN(p)                                                     \
  ((p) == GPIO_NUM_35 || (p) == GPIO_NUM_36 || (p) == GPIO_NUM_37)

_Static_assert(!KX_IS_PSRAM_PIN(KX_PIN_SENS_SDA) &&
                   !KX_IS_PSRAM_PIN(KX_PIN_SENS_SCL),
               "I2C0 cannot use Octal PSRAM pins GPIO35/36/37");
_Static_assert(!KX_IS_PSRAM_PIN(KX_PIN_LCD_SCLK) &&
                   !KX_IS_PSRAM_PIN(KX_PIN_LCD_MOSI) &&
                   !KX_IS_PSRAM_PIN(KX_PIN_LCD_CS) &&
                   !KX_IS_PSRAM_PIN(KX_PIN_LCD_DC) &&
                   !KX_IS_PSRAM_PIN(KX_PIN_LCD_RST_N) &&
                   !KX_IS_PSRAM_PIN(KX_PIN_LCD_BL_PWM),
               "LCD cannot use Octal PSRAM pins GPIO35/36/37");
_Static_assert(!KX_IS_PSRAM_PIN(KX_PIN_TP_SDA) &&
                   !KX_IS_PSRAM_PIN(KX_PIN_TP_SCL) &&
                   !KX_IS_PSRAM_PIN(KX_PIN_TP_INT) &&
                   !KX_IS_PSRAM_PIN(KX_PIN_TP_RESET_ASSERT),
               "Touch cannot use Octal PSRAM pins GPIO35/36/37");
_Static_assert(!KX_IS_PSRAM_PIN(KX_PIN_BUZZER) &&
                   !KX_IS_PSRAM_PIN(KX_PIN_BTN_HOTKEY),
               "Buzzer/Hotkey cannot use Octal PSRAM pins GPIO35/36/37");
_Static_assert(
    KX_PIN_ACC_INT1 <= GPIO_NUM_21,
    "Deep Sleep wakeup ACC_INT1 MUST be an RTC GPIO (GPIO0..GPIO21)");
