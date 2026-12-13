#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "kx_events.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Initialize Control Plane (esp_event_loop, PM locks, kx_time, Buzzer, Hotkey) */
esp_err_t kx_sys_fsm_init(void);

/** Start sys_fsm_task (Core 0, Prio 6, 4 KB stack) */
esp_err_t kx_sys_fsm_start(void);

/** Get current FSM state */
kx_fsm_state_t kx_sys_fsm_get_state(void);

/** Trigger Sleep Toggle (TIB_START / TIB_END) programmatically or from UI/CLI */
esp_err_t kx_sys_fsm_toggle_sleep(kx_tib_trigger_t trigger);

/** Trigger Peek 5s when in SLEEP_MONITORING */
esp_err_t kx_sys_fsm_request_peek(void);

/** Trigger manual SOS Alert */
esp_err_t kx_sys_fsm_trigger_sos(kx_alert_type_t type, uint8_t severity,
                                 uint16_t hr_x10, uint16_t spo2_x10, int16_t temp_c_x100);

#ifdef __cplusplus
}
#endif
