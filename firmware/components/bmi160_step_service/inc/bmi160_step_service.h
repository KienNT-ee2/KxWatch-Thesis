#ifndef BMI160_STEP_SERVICE_H
#define BMI160_STEP_SERVICE_H

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_err.h"

typedef struct
{
    i2c_master_dev_handle_t i2c_dev; /* I2C device handle từ i2c_master_bus_add_device() */
    gpio_num_t int_pin;              /* chân INT của BMI160 (step detection interrupt) */
    QueueHandle_t output_queue;      /* g_health_data_queue — gửi HEALTH_EVENT_STEP_COUNT */
} bmi160_step_service_config_t;

/* Cấu hình BMI160 + driverc */
esp_err_t bmi160_step_service_init(const bmi160_step_service_config_t *config);

/* Bắt đầu tác vụ phát hiện bước chân */
esp_err_t bmi160_step_service_start(void);

/* Dừng tác vụ phát hiện bước chân */
esp_err_t bmi160_step_service_stop(void);

/* Đọc giá trị bước chân hiện tại từ cảm biến */
esp_err_t bmi160_step_service_get_step_count(uint16_t *step_count);

/* Reset bộ đếm bước về 0 */
esp_err_t bmi160_step_service_reset_step_count(void);

#endif // BMI160_STEP_SERVICE_H
