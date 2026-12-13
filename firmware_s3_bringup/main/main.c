#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "driver/gpio.h"
#include "driver/temperature_sensor.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define BOOT_BTN_GPIO GPIO_NUM_0
#define PSRAM_TEST_BYTES (1024 * 1024) // 1 MB

static const char *TAG = "S3_N16R8_TEST";

static void test_psram_rw(void) {
  size_t psram_total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
  size_t psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);

  if (psram_total == 0) {
    ESP_LOGW(TAG, "PSRAM: KHONG PHAT HIEN! (Kiem tra CONFIG_SPIRAM=y va MODE_OCT)");
    return;
  }

  ESP_LOGI(TAG, "PSRAM: Total = %.2f MB | Free = %.2f MB",
           psram_total / (1024.0 * 1024.0), psram_free / (1024.0 * 1024.0));

  uint32_t *buf = (uint32_t *)heap_caps_malloc(PSRAM_TEST_BYTES, MALLOC_CAP_SPIRAM);
  if (!buf) {
    ESP_LOGE(TAG, "PSRAM: Cap phat thu 1 MB THAT BAI!");
    return;
  }

  size_t words = PSRAM_TEST_BYTES / sizeof(uint32_t);
  for (size_t i = 0; i < words; i++) {
    buf[i] = (uint32_t)(i ^ 0xA5A55A5AUL);
  }

  size_t errors = 0;
  for (size_t i = 0; i < words; i++) {
    if (buf[i] != (uint32_t)(i ^ 0xA5A55A5AUL)) {
      errors++;
    }
  }

  heap_caps_free(buf);
  if (errors == 0) {
    ESP_LOGI(TAG, "PSRAM R/W Test (1 MB): PASS (0 loi)");
  } else {
    ESP_LOGE(TAG, "PSRAM R/W Test (1 MB): FAIL (%u loi)", (unsigned)errors);
  }
}

void app_main(void) {
  // Cho 1.5s de USB Serial/JTAG kip ket noi voi PC truoc khi in banner
  vTaskDelay(pdMS_TO_TICKS(1500));

  ESP_LOGI(TAG, "==========================================");
  ESP_LOGI(TAG, "   ESP32-S3-N16R8 BRING-UP SMOKE TEST     ");
  ESP_LOGI(TAG, "==========================================");

  // 1. Thong tin chip
  esp_chip_info_t chip_info;
  esp_chip_info(&chip_info);
  ESP_LOGI(TAG, "Chip: %s | Cores: %d | Rev: v%d.%d | IDF: %s",
           CONFIG_IDF_TARGET, chip_info.cores,
           chip_info.revision / 100, chip_info.revision % 100,
           esp_get_idf_version());

  // 2. Kiem tra Flash 16 MB
  uint32_t flash_size = 0;
  if (esp_flash_get_size(NULL, &flash_size) == ESP_OK) {
    ESP_LOGI(TAG, "Flash: %" PRIu32 " MB (%s)",
             flash_size / (1024 * 1024),
             (chip_info.features & CHIP_FEATURE_EMB_FLASH) ? "Embedded" : "External");
  } else {
    ESP_LOGE(TAG, "Khong doc duoc dung luong Flash!");
  }

  // 3. Kiem tra Internal RAM & Octal PSRAM 8 MB
  ESP_LOGI(TAG, "Internal RAM Free: %" PRIu32 " KB",
           (uint32_t)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
  test_psram_rw();

  // 4. Cau hinh nut BOOT (GPIO0, Active LOW)
  gpio_config_t btn_cfg = {
      .pin_bit_mask = (1ULL << BOOT_BTN_GPIO),
      .mode = GPIO_MODE_INPUT,
      .pull_up_en = GPIO_PULLUP_ENABLE,
      .pull_down_en = GPIO_PULLDOWN_DISABLE,
      .intr_type = GPIO_INTR_DISABLE,
  };
  gpio_config(&btn_cfg);

  // 5. Cam bien nhiet do noi bo chip ESP32-S3
  temperature_sensor_handle_t temp_sensor = NULL;
  temperature_sensor_config_t temp_cfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(10, 80);
  bool temp_ok = (temperature_sensor_install(&temp_cfg, &temp_sensor) == ESP_OK) &&
                 (temperature_sensor_enable(temp_sensor) == ESP_OK);

  ESP_LOGI(TAG, "San sang! Nhan nut BOOT (GPIO0) de test input...");

  uint32_t tick = 0;
  while (1) {
    int boot_pressed = (gpio_get_level(BOOT_BTN_GPIO) == 0);
    float chip_temp = 0.0f;
    if (temp_ok) {
      temperature_sensor_get_celsius(temp_sensor, &chip_temp);
    }

    ESP_LOGI(TAG, "[#%04" PRIu32 "] Uptime: %lld s | Chip Temp: %.1f C | BOOT(GPIO0): %s",
             ++tick,
             esp_timer_get_time() / 1000000LL,
             chip_temp,
             boot_pressed ? "PRESSED" : "RELEASED");

    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}
