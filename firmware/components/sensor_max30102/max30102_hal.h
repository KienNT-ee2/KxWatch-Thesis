#ifndef __MAX30102_HAL__
#define __MAX30102_HAL__

#include <stdint.h>
#include <esp_err.h>
#include "driver/i2c_master.h"

/*
    @brief callback type that service layer regis to receive events from Vendor
    call from cõntex of reading task in driver_max30102 ( not in ISR )
    ESP_LOGI, update state machine
    @param 
    @return 

*/
typedef void (*max30102_hal_event_cb_t)(uint8_t event_type);
esp_err_t max30102_hal_init(i2c_master_dev_handle_t bus);

/*
    @brief 
    @param cb
    @return 
*/
void max30102_hal_set_event_cb(max30102_hal_event_cb_t cb);

//link to macro
uint8_t max30102_hal_iic_init(void);
uint8_t max30102_hal_iic_deinit(void);
uint8_t max30102_hal_iic_read(uint8_t addr, uint8_t reg,
                               uint8_t *buf, uint16_t len);
uint8_t max30102_hal_iic_write(uint8_t addr, uint8_t reg,
                                uint8_t *buf, uint16_t len);
void    max30102_hal_delay_ms(uint32_t ms);
void    max30102_hal_debug_print(const char *const fmt, ...);
void    max30102_hal_receive_callback(uint8_t type);
#endif