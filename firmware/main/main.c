#include <stdio.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kx_board.h"
#include "kx_bringup.h"
#include "kx_pipeline.h"
#include "kx_storage_sync.h"
#include "kx_sys_fsm.h"
#include "kx_ui.h"

static const char *TAG = "kx_main";

static const char *wakeup_cause_str(esp_sleep_wakeup_cause_t cause) {
    switch (cause) {
    case ESP_SLEEP_WAKEUP_EXT1:  return "EXT1 (GPIO7 ACC_INT1 Wake-on-Motion)";
    case ESP_SLEEP_WAKEUP_GPIO:  return "GPIO (Light Sleep)";
    case ESP_SLEEP_WAKEUP_TIMER: return "TIMER";
    default:                     return "COLD_BOOT / RESET";
    }
}

void app_main(void) {
    /* Brief delay so USB Serial/JTAG or UART monitor catches the boot banner */
    vTaskDelay(pdMS_TO_TICKS(1000));

    ESP_LOGI(TAG, "============================================================");
    ESP_LOGI(TAG, "   KxWatch Dual-Plane Firmware v1.0 (ESP32-S3-WROOM-1-N16R8)");
    ESP_LOGI(TAG, "   Wakeup Cause : %s", wakeup_cause_str(esp_sleep_get_wakeup_cause()));
    ESP_LOGI(TAG, "   Bring-up Mode: %s | Mock Mode: %s | Light Sleep: %s",
#if CONFIG_KX_BRINGUP_MODE
             "ON",
#else
             "OFF",
#endif
#if CONFIG_KX_MOCK_MODE
             "ON",
#else
             "OFF",
#endif
#if CONFIG_KX_PM_LIGHT_SLEEP
             "ON"
#else
             "OFF"
#endif
    );
    ESP_LOGI(TAG, "============================================================");

#if CONFIG_KX_BRINGUP_MODE
    /* Boot straight into interactive Hardware Bring-up CLI (bringup_checklist.md) */
    kx_bringup_run();
    return;
#endif

    /* Tier 1: HAL Board Init (GPIO safe states, ADC1, I2C0/I2C1/SPI2 in HW mode) */
    ESP_ERROR_CHECK(kx_board_init(false));
    kx_board_log_hardware_info();

    /* Tier 4: Control Plane (esp_event_loop, PM Lock, 3-Tier kx_time, Hotkey, Buzzer) */
    ESP_ERROR_CHECK(kx_sys_fsm_init());

    /* Tier 4: Data Plane (sensor_acq_task + dsp_epoch_task) */
    ESP_ERROR_CHECK(kx_pipeline_init());

    /* Tier 4: Storage & Sync Plane (LittleFS + Crash Recovery + Wi-Fi/HTTP/MQTT) */
    ESP_ERROR_CHECK(kx_storage_sync_init());

    /* Tier 4: UI Plane (Core 1 — ST7789 + CST816T / Mock Console UI) */
    ESP_ERROR_CHECK(kx_ui_init());

    /* Launch all 5 FreeRTOS tasks according to docs/05_firmware_architecture.md */
    ESP_ERROR_CHECK(kx_sys_fsm_start());      /* Core 0, Prio 6, 4 KB */
    ESP_ERROR_CHECK(kx_storage_sync_start()); /* Core 0, Prio 4, 6 KB */
    ESP_ERROR_CHECK(kx_ui_start());           /* Core 1, Prio 3, 8 KB */
    ESP_ERROR_CHECK(kx_pipeline_start());     /* Core 0, Prio 7 (4 KB) + Prio 5 (8 KB) */

    ESP_LOGI(TAG, "All 5 Dual-Plane FreeRTOS tasks launched cleanly.");
}
