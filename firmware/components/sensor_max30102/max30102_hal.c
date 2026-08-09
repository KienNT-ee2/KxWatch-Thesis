#include "max30102_hal.h"

#include <stdarg.h>
#include <stddef.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include <stdlib.h>
#include <string.h>

static const char *TAG = "max30102_hal";

static i2c_master_dev_handle_t s_bus = NULL;
static max30102_hal_event_cb_t s_event_cb = NULL;

esp_err_t max30102_hal_init(i2c_master_dev_handle_t bus)
{
    if (bus == NULL)
    {
        ESP_LOGE(TAG, "bus handle NULL — call i2c_bus_create() first");
        return ESP_ERR_INVALID_ARG;
    }
    s_bus = bus;
    s_event_cb = NULL;
    ESP_LOGI(TAG, "HAL ready");
    return ESP_OK;
}

void max30102_hal_set_event_cb(max30102_hal_event_cb_t cb)
{
    s_event_cb = cb;
}
// bus has been created by i2c_bus -> 2 func iic_init and iic_deinit be no operation
uint8_t max30102_hal_iic_init(void)
{

    if (s_bus == NULL)
    {
        ESP_LOGE(TAG, "iic_init: gọi max30102_hal_init() trước");
        return 1;
    }
    return 0;
}

uint8_t max30102_hal_iic_deinit(void)
{
    return 0;
}

uint8_t max30102_hal_iic_read(uint8_t addr, uint8_t reg,
                              uint8_t *buf, uint16_t len)
{
    if (s_bus == NULL)
        return 1;

    esp_err_t err = i2c_master_transmit_receive(s_bus, &reg, 1, buf, len, -1);

    /* esp_err_t: ESP_OK = 0,  Error = non-zero
     * vendor:    0 = OK,      Error = non-zero
     *  */
    return (err == ESP_OK) ? 0 : 1;
}

uint8_t max30102_hal_iic_write(uint8_t addr, uint8_t reg,
                               uint8_t *buf, uint16_t len)
{
    if (s_bus == NULL)
        return 1;

    uint8_t *temp = (uint8_t *)malloc(len + 1);
    if (temp == NULL) return 1;
    temp[0] = reg;
    memcpy(temp + 1, buf, len);
    
    esp_err_t err = i2c_master_transmit(s_bus, temp, len + 1, -1);
    free(temp);
    
    return (err == ESP_OK) ? 0 : 1;
}

void max30102_hal_delay_ms(uint32_t ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

void max30102_hal_debug_print(const char *const fmt, ...)
{
    char buf[128];
    va_list args;
    va_start(args, fmt);
    int len = vsnprintf(buf, sizeof(buf) - 1, fmt, args);
    va_end(args);

    if (len > 0) {
        buf[len] = '\0';
        // Dùng %s với string đã render — không có variadic issue
        esp_log_write(ESP_LOG_DEBUG, "MAX30102", "%s", buf);
    }
}

void max30102_hal_receive_callback(uint8_t type)
{
    if (s_event_cb != NULL)
    {
        s_event_cb(type); /*  */
    }
    else
    {
        ESP_LOGD(TAG, "receive_callback type=0x%02X (chưa có handler)", type);
    }
}