#ifndef HEALTH_DATA_H
#define HEALTH_DATA_H

#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_err.h"
#include <stdint.h>

typedef enum
{
    HEALTH_EVENT_VITALS,
    HEALTH_EVENT_STEP_COUNT,
    HEALTH_EVENT_BLOOD_PRESSURE,
    HEALTH_EVENT_MEASURING_PROGRESS,
} health_event_type_t;

typedef struct
{
    health_event_type_t type;
    int64_t timestamp_ms;// check thoi diem co event
    union
    {
        struct
        {
            uint8_t spo2;
            uint8_t heart_rate;
            bool wrist_detected;
            uint8_t confidence;
        } vitals;
        uint32_t step_count;
        struct
        {
            uint16_t systolic;
            uint16_t diastolic;
        } blood_pressure;
        uint8_t measure_progress; // Thêm trường tiến trình (0-100%)
    } data;
} health_event_t;
_Static_assert(sizeof(health_event_t) == 24, "health_event_t size đã thay đổi — kiểm tra lại union");
#define HEALTH_DATA_QUEUE_LEN 10
extern QueueHandle_t g_health_data_queue;
extern QueueHandle_t g_log_data_queue; // Hàng đợi dành riêng cho việc gửi data đi (Serial/WiFi)
esp_err_t health_data_init(void);

#endif // HEALTH_DATA_H
