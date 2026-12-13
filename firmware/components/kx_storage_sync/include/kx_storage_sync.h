#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Initialize LittleFS mount, run Boot Crash Recovery, and register event handlers */
esp_err_t kx_storage_sync_init(void);

/** Start storage_sync_task (Core 0, Prio 4, 6 KB internal stack) */
esp_err_t kx_storage_sync_start(void);

#ifdef __cplusplus
}
#endif
