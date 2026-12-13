#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <inttypes.h>
#include <stdio.h>

// ─── Health & Sensor Layer ───
#include "bmi160_step_service.h"
#include "driver/i2c_master.h"
#include "health_data.h"
#include "i2c_bus.h"
#include "max30102_service.h"
#include "soc/gpio_num.h"

// ─── Display Layer ───
#include "demo_ui.h"
#include "driver/spi_master.h"
#include "esp_lcd_gc9a01.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "lvgl.h"

static esp_lcd_panel_handle_t panel_handle = NULL;
static lv_display_t *disp;

// đẩy dữ liệu đồ hoạ
static void lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area,
                          uint8_t *px_map) {
  esp_lcd_panel_handle_t panel_handle =
      (esp_lcd_panel_handle_t)lv_display_get_user_data(disp);
  // bitmpa đẩy khối màu (pxmap) lên gc9a01 qua DMA của esp
  esp_lcd_panel_draw_bitmap(panel_handle, area->x1, area->y1, area->x2 + 1,
                            area->y2 + 1, px_map);
  lv_display_flush_ready(disp);
}
// task xử lý giao diện
void vTask_LVGL_Consumer(void *pvParameters) {
  // 1. Initialize LVGL
  lv_init();

  // 2. Dual buffering in internal RAM
  const int H_RES = 240;
  const int V_RES = 240;
  // Buffer size: 240 * 50 = 12000 pixels = 24000 bytes each
  void *buf1 = heap_caps_malloc(H_RES * 50 * sizeof(uint16_t),
                                MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  void *buf2 = heap_caps_malloc(H_RES * 50 * sizeof(uint16_t),
                                MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);

  disp = lv_display_create(H_RES, V_RES);
  lv_display_set_user_data(disp, panel_handle);
  lv_display_set_flush_cb(disp, lvgl_flush_cb);
  lv_display_set_buffers(disp, buf1, buf2, H_RES * 50 * sizeof(uint16_t),
                         LV_DISPLAY_RENDER_MODE_PARTIAL);

  // 3. Khởi tạo Giao diện tùy chỉnh của bạn thay vì dùng Label mặc định
  demo_ui_init();

  health_event_t ev;
  uint32_t total_steps = 0;
  uint32_t current_hr = 0;
  uint32_t current_spo2 = 0;
  // 4. Infinite loop to handle UI and Queue
  while (1) {
    lv_timer_handler();

    // lv_tick_inc nhận giá trị là milli-giây (ms), chứ không phải tick của
    // FreeRTOS! Vòng lặp này delay 10ms ở cuối, nên ta báo cho LVGL biết thời
    // gian trôi qua là 10ms.
    lv_tick_inc(10);

    if (xQueueReceive(g_health_data_queue, &ev, 0) == pdTRUE) {
      // Đẩy nguyên gói dữ liệu sang hàng đợi của Logger/WiFi Task
      xQueueSend(g_log_data_queue, &ev, 0);

      if (ev.type == HEALTH_EVENT_VITALS) {
        current_hr = ev.data.vitals.heart_rate;
        current_spo2 = ev.data.vitals.spo2;
        ESP_LOGI("UI", "HR: %" PRIu32 " SpO2: %" PRIu32, current_hr,
                 current_spo2);

        // Chỉ vẽ giao diện, tuyệt đối không gọi hàm printf tốn thời gian ở đây
        demo_ui_update_vitals(current_hr, current_spo2, ev.data.vitals.wrist_detected);

      } else if (ev.type == HEALTH_EVENT_STEP_COUNT) {
        total_steps = ev.data.step_count;
        ESP_LOGI("UI", "Steps: %" PRIu32, total_steps);

        // Chỉ vẽ giao diện
        demo_ui_update_steps(total_steps);
      }
    }

    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

// void vTask_Data_Logger(void *pvParameters) {
//   health_event_t ev;
//   uint32_t total_steps = 0;
//   uint32_t current_hr = 0;
//   uint32_t current_spo2 = 0;
  
//   while(1) {
//     if (xQueueReceive(g_log_data_queue, &ev, portMAX_DELAY) == pdTRUE) {
//       if (ev.type == HEALTH_EVENT_VITALS) {
//         current_hr = ev.data.vitals.heart_rate;
//         current_spo2 = ev.data.vitals.spo2;
//         printf("DATA_CSV,%lld,%" PRIu32 ",%" PRIu32 ",%" PRIu32 "\n",
//                ev.timestamp_ms, current_hr, current_spo2, total_steps);
//       } else if (ev.type == HEALTH_EVENT_STEP_COUNT) {
//         total_steps = ev.data.step_count;
//         printf("DATA_CSV,%lld,%" PRIu32 ",%" PRIu32 ",%" PRIu32 "\n",
//                ev.timestamp_ms, current_hr, current_spo2, total_steps);
//       }
//     }
//   }
// }

static const char *TAG = "main";

void app_main(void) {
  ESP_LOGI(TAG, "=================================================");
  ESP_LOGI(TAG, "                       Start                     ");
  ESP_LOGI(TAG, "=================================================");

    //CẤU HÌNH SPI VÀ MÀN HÌNH GC9A01 
  //setup spi esp32
  spi_bus_config_t buscfg = {.sclk_io_num = 18,
                             .mosi_io_num = 23,
                             .miso_io_num = -1,
                             .quadwp_io_num = -1, // quad spi mode
                             .quadhd_io_num = -1,
                             .max_transfer_sz = 240 * 240 * sizeof(uint16_t)};
  // khoi tao SPI, SPI_DMA_CH_AUTO : tu chọn kenh DMA
  ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO));

  // cấu hình giao tiếp SPI
  esp_lcd_panel_io_handle_t io_handle = NULL;
  esp_lcd_panel_io_spi_config_t io_config = {
      .dc_gpio_num = 19,
      .cs_gpio_num = 5,
      .pclk_hz = 20 * 1000 * 1000, // 20mhz
      .lcd_cmd_bits = 8,           // 8 bit command
      .lcd_param_bits = 8,         // 8 bit data
      .spi_mode = 0,               // CPOL=0, CPHA=0
      .trans_queue_depth = 10,
  };
  ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST,
                                           &io_config, &io_handle));

  esp_lcd_panel_dev_config_t panel_config = {
      .reset_gpio_num = 15,
      .rgb_endian = LCD_RGB_ENDIAN_RGB,
      .bits_per_pixel = 16,
  };
  ESP_ERROR_CHECK(
      esp_lcd_new_panel_gc9a01(io_handle, &panel_config, &panel_handle));

  esp_lcd_panel_reset(panel_handle);              // reset gc9a01
  esp_lcd_panel_init(panel_handle);               // cau hinh gc9a01
  esp_lcd_panel_invert_color(panel_handle, true); // đảo màu
  // Lật gương trục X (Trái/Phải)
  esp_lcd_panel_mirror(panel_handle, true, false);
  esp_lcd_panel_disp_on_off(panel_handle, true);

  // ─── 8. KHỞI CHẠY CÁC TASK GIAO DIỆN VÀ TRUYỀN THÔNG ───
  xTaskCreatePinnedToCore(vTask_LVGL_Consumer, "LVGL_Task", 8192, NULL, 5, NULL, 1);
  // xTaskCreatePinnedToCore(vTask_Data_Logger, "Logger_Task", 4096, NULL, 4, NULL, 1);
  
  // KHỞI TẠO queue lưu dữ liệu sức khoẻ chung
  health_data_init();
  // Khởi tạo i2c bus cho toàn hệ thống  
  i2c_master_bus_config_t i2c_bus_cfg = {
      .clk_source = I2C_CLK_SRC_DEFAULT,
      .i2c_port = I2C_NUM_0,
      .scl_io_num = GPIO_NUM_22, // SCL pin (xung clock)
      .sda_io_num = GPIO_NUM_21, // SDA pin (dữ liệu)
      .glitch_ignore_cnt = 7,
      .flags.enable_internal_pullup = true,
  };

  i2c_master_bus_handle_t bus_handle = NULL;
  esp_err_t ret = i2c_new_master_bus(&i2c_bus_cfg, &bus_handle);
  if (ret != ESP_OK) {
    ESP_LOGE(TAG, "Khởi tạo I2C bus thất bại!");
    return;
  }
  ESP_LOGI(TAG, "I2C bus khởi tạo thành công");

  //Thêm cảm biến BMI160 vào bus
  i2c_master_dev_handle_t bmi160_dev_handle = NULL;
  i2c_device_config_t bmi160_dev_cfg = {
      .dev_addr_length = I2C_ADDR_BIT_LEN_7,
      .device_address = 0x68, // sdo nối GND -> 0x68
      .scl_speed_hz = 400000, // 400 kHz I2C speed
  };

  ret = i2c_master_bus_add_device(bus_handle, &bmi160_dev_cfg,
                                  &bmi160_dev_handle);
  if (ret != ESP_OK) {
    ESP_LOGE(TAG, "Thêm BMI160 vào I2C bus thất bại!");
    return;
  }
  // ─── 6. KHỞI CHẠY DỊCH VỤ ĐỌC SENSOR MAX30102  ───
  i2c_master_dev_handle_t max30102_dev_handle = NULL;
  i2c_device_config_t max_dev_cfg = {
      .dev_addr_length = I2C_ADDR_BIT_LEN_7,
      .device_address = 0x57,
      .scl_speed_hz = 100000,
  };

  ret =
      i2c_master_bus_add_device(bus_handle, &max_dev_cfg, &max30102_dev_handle);
  if (ret != ESP_OK) {
    ESP_LOGE(TAG, "Add MAX30102 to I2C bus failed!");
    return;
  }

  max30102_service_config_t max_cfg = {
      .bus = max30102_dev_handle,
      .int_pin = GPIO_NUM_39,
      .output_queue = g_health_data_queue,
  };

  if (max30102_service_init(&max_cfg) != ESP_OK) {
    ESP_LOGE(TAG, "MAX30102 service init failed!");
    return;
  }
  max30102_service_start();


  /*
   * Khởi tạo BMI160 Step Detection Service để đếm bước chân
   */
  bmi160_step_service_config_t step_cfg = {
      .i2c_dev = bmi160_dev_handle, /* Device handle từ bus tổng */
      .int_pin = GPIO_NUM_36,       /* chân INT của BMI160 */
      .output_queue = g_health_data_queue};

  ret = bmi160_step_service_init(&step_cfg);
  if (ret != ESP_OK) {
    ESP_LOGE(TAG, "BMI160 step service init thất bại!");
    return;
  }
  ESP_LOGI(TAG, "BMI160 khởi tạo thành công");

  /*
   * Bước 3: Bắt đầu dịch vụ phát hiện bước chân
   */
  ret = bmi160_step_service_start();
  if (ret != ESP_OK) {
    ESP_LOGE(TAG, "Khởi động step detection thất bại!");
    return;
  }
  ESP_LOGI(TAG, "Step detection service đã bắt đầu");


}
