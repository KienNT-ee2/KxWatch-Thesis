#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Initialize UI Plane (registers esp_event listeners) */
esp_err_t kx_ui_init(void);

/** Start ui_task on Core 1, Priority 3, 8 KB stack */
esp_err_t kx_ui_start(void);

#ifdef __cplusplus
}
#endif
