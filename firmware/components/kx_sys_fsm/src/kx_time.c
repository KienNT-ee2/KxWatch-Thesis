#include "kx_time.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <sys/time.h>
#include <time.h>

#include "esp_log.h"
#include "esp_private/esp_clk.h"
#include "esp_timer.h"
#include "soc/rtc.h"

static const char *TAG = "kx_time";

static _Atomic bool s_sleep_locked = false;
static uint32_t s_recal_count = 0;

esp_err_t kx_time_init(void) {
    setenv("TZ", "UTC0", 1);
    tzset();
    kx_time_recalibrate_rc();
    ESP_LOGI(TAG, "kx_time ready | wall=%" PRIu32 " | synced=%s",
             kx_time_now_utc(), kx_time_is_synced() ? "YES" : "NO (offline fallback)");
    return ESP_OK;
}

uint32_t kx_time_now_utc(void) {
    time_t now = time(NULL);
    if (now < 0) {
        return (uint32_t)(esp_timer_get_time() / 1000000LL);
    }
    return (uint32_t)now;
}

bool kx_time_is_synced(void) {
    return (kx_time_now_utc() >= KX_TIME_VALID_EPOCH_MIN);
}

void kx_time_set_sleep_lock(bool locked) {
    atomic_store(&s_sleep_locked, locked);
}

esp_err_t kx_time_set_utc(uint32_t utc_sec) {
    if (atomic_load(&s_sleep_locked)) {
        ESP_LOGW(TAG, "Refused settimeofday(%" PRIu32 ") during SLEEP_MONITORING!", utc_sec);
        return ESP_ERR_INVALID_STATE;
    }
    if (utc_sec < KX_TIME_VALID_EPOCH_MIN) {
        return ESP_ERR_INVALID_ARG;
    }
    struct timeval tv = {
        .tv_sec = (time_t)utc_sec,
        .tv_usec = 0,
    };
    settimeofday(&tv, NULL);
    ESP_LOGI(TAG, "Wall-clock synced to UTC=%" PRIu32, utc_sec);
    return ESP_OK;
}

void kx_time_recalibrate_rc(void) {
    uint32_t cal = rtc_clk_cal(RTC_CAL_RTC_MUX, 2048);
    if (cal != 0) {
        esp_clk_slowclk_cal_set(cal);
        s_recal_count++;
        ESP_LOGI(TAG, "RTC slow-clock RC recalibrated (#%" PRIu32 ", cal=%" PRIu32 ")",
                 s_recal_count, cal);
    }
}

uint32_t kx_time_epoch_ts(uint32_t session_start_wall_s, uint16_t epoch_idx) {
    return session_start_wall_s + (uint32_t)epoch_idx * 30U;
}
