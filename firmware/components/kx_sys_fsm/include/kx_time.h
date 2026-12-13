#pragma once

/**
 * @file kx_time.h
 * @brief 3-Tier Timestamp Engine for ESP32-S3 Internal RC RTC (no external 32kHz crystal)
 *
 * Rules from docs/05_firmware_architecture.md Section 5:
 *  - Monotonic esp_timer_get_time() cuts exact 30,000,000 us epochs.
 *  - Wall-clock time(NULL) stamps session_id, tib_start_ts, tib_end_ts, epoch_ts.
 *  - settimeofday() is STRICTLY FORBIDDEN during SLEEP_MONITORING.
 *  - Recalibrates internal RC every 15 minutes during SLEEP_MONITORING.
 *  - Sets KX_HDR_FLAG_TIME_UNSYNCED if time(NULL) < 1700000000 at TIB_START.
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KX_TIME_VALID_EPOCH_MIN  1700000000UL /* Nov 2023 */

esp_err_t kx_time_init(void);

/** Current wall-clock seconds (UTC if synced, else boot-relative seconds) */
uint32_t kx_time_now_utc(void);

/** True if wall-clock >= KX_TIME_VALID_EPOCH_MIN */
bool kx_time_is_synced(void);

/** Lock/unlock wall-clock updates (locked while in SLEEP_MONITORING!) */
void kx_time_set_sleep_lock(bool locked);

/** Update wall-clock from server_utc / SNTP / MQTT cmd (rejected if sleep-locked) */
esp_err_t kx_time_set_utc(uint32_t utc_sec);

/**
 * @brief Perform Tier-2 internal RC slow clock recalibration using 40 MHz XTAL.
 *        Called every 15 minutes during SLEEP_MONITORING while CPU is awake.
 */
void kx_time_recalibrate_rc(void);

/** Compute deterministic epoch_ts = session_start_wall_s + epoch_idx * 30 */
uint32_t kx_time_epoch_ts(uint32_t session_start_wall_s, uint16_t epoch_idx);

#ifdef __cplusplus
}
#endif
