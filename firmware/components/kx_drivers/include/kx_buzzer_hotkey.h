#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KX_HOTKEY_NONE = 0,
    KX_HOTKEY_SHORT_PRESS,   /* < 0.8 s -> Peek 5s / UI wake */
    KX_HOTKEY_HOLD_2S,       /* >= 2.0 s -> Toggle Sleep Mode (TIB_START / TIB_END) */
    KX_HOTKEY_HOLD_5S,       /* >= 5.0 s -> ALERT_SOS */
    KX_HOTKEY_TRIPLE_CLICK,  /* 3x quick press -> ALERT_SOS */
} kx_hotkey_action_t;

typedef void (*kx_hotkey_cb_t)(kx_hotkey_action_t action, void *user_ctx);

/** Initialize Buzzer LEDC PWM (GPIO38) */
esp_err_t kx_buzzer_init(void);

/**
 * @brief Sound buzzer tone asynchronously or synchronously.
 *        Caller (sys_fsm_task) MUST update g_buzzer_blank_until_us BEFORE calling!
 */
esp_err_t kx_buzzer_beep(uint32_t freq_hz, uint32_t duration_ms);

/**
 * @brief Initialize physical Hotkey button (GPIO39 on PCB, or GPIO0 BOOT in MOCK_MODE)
 *        with ISR-safe FreeRTOS timer debounce & press-duration classification.
 */
esp_err_t kx_hotkey_init(kx_hotkey_cb_t cb, void *user_ctx);

/**
 * @brief Enable/disable Light Sleep GPIO wakeup on Hotkey safely without breaking edge ISR.
 */
void kx_hotkey_set_light_sleep_wakeup(bool enable);

/**
 * @brief Return total number of falling-edge interrupts observed on the Hotkey GPIO (diagnostics).
 */
uint32_t kx_hotkey_get_isr_count(void);

#ifdef __cplusplus
}
#endif
