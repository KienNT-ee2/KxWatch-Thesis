#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KX_PORTAL_AP_SSID  "KxWatch-Setup"
#define KX_PORTAL_AP_PASS  "12345678"
#define KX_PORTAL_AP_IP    "192.168.4.1"

typedef struct {
    char ssid[33];
    char password[65];
    char backend_url[129];
    char mqtt_uri[129];
} kx_net_config_t;

/** Load network config from NVS ("kx_net"), falling back to sdkconfig defaults */
esp_err_t kx_net_config_init(void);

/** Thread-safe copy of active network config */
void kx_net_config_get(kx_net_config_t *out);

/** Persist updated network config to NVS and update in-memory copy */
esp_err_t kx_net_config_save(const kx_net_config_t *in);

/**
 * Callback invoked when the SoftAP portal finishes (saved on phone, user Exit, or timeout).
 * Always called from a task/timer context (never ISR).
 */
typedef void (*kx_portal_finish_cb_t)(bool saved, const char *ssid);

/** Start SoftAP ("KxWatch-Setup") + HTTP setup server on http://192.168.4.1 */
esp_err_t kx_net_portal_start(kx_portal_finish_cb_t on_finish);

/** Stop SoftAP + HTTP setup server cleanly */
void kx_net_portal_stop(bool notify_cb, bool saved);

/** True while SoftAP setup portal is active */
bool kx_net_portal_is_active(void);

#ifdef __cplusplus
}
#endif
