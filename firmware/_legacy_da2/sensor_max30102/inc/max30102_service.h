// components/max30102/include/max30102_service.h
#ifndef MAX30102_SERVICE_H
#define MAX30102_SERVICE_H

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_err.h"
#include "driver/i2c_master.h"

typedef struct
{
    i2c_master_dev_handle_t bus; /* Device handle từ bus tổng */
    gpio_num_t int_pin;         /* chân INT vật lý của MAX30102 */
    QueueHandle_t output_queue; /* g_health_data_queue — Bước 1 */
} max30102_service_config_t;

/* Cấu hình sensor + driver, CHƯA bắt đầu lấy mẫu.
 * Tách init/start để sau này có thể cấu hình trước, bắt đầu đo sau
 * (ví dụ màn hình hỏi "sẵn sàng đo?" trước khi service_start). */
esp_err_t max30102_service_init(const max30102_service_config_t *config);

esp_err_t max30102_service_start(void);
esp_err_t max30102_service_stop(void);

#endif