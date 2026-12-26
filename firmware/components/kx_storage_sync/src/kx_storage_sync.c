#include "kx_storage_sync.h"

#include <dirent.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cJSON.h"
#include "esp_attr.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_pm.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "kx_board.h"
#include "kx_events.h"
#include "kx_net_config.h"
#include "kx_pipeline.h"
#include "kx_protocol.h"
#include "kx_sleep_algo.h"
#include "kx_sys_fsm.h"
#include "kx_time.h"
#include "mqtt_client.h"
#include "nvs_flash.h"

static const char *TAG = "kx_storage";

#define KX_FS_MOUNT_PATH        "/littlefs"
#define KX_FS_PARTITION_LABEL   "littlefs"
#define KX_EPOCH_RAM_BUF_CAP    8U  /* 8 epochs * 32B = 256B = 4 minutes per flash append */
#define KX_MAX_PENDING_FILES    16U
#define KX_HR_LOG_SPOOL_PATH    KX_FS_MOUNT_PATH "/hr_logs.bin"
#define KX_HR_LOG_SPOOL_MAX_REC 240U /* Up to 4 hours of 1-minute offline HR logs (3.8 KB) */

/* Wi-Fi Fast-Reconnect cache surviving Deep Sleep (RTC Slow Memory) */
static RTC_DATA_ATTR bool    s_wifi_cache_valid = false;
static RTC_DATA_ATTR uint8_t s_wifi_cached_bssid[6] = {0};
static RTC_DATA_ATTR uint8_t s_wifi_cached_channel = 0;

static EventGroupHandle_t s_wifi_eg = NULL;
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1
static bool s_wifi_inited = false;
static volatile bool s_wifi_sta_connected = false;
static bool s_portal_locks_held = false;

typedef enum {
    SYNC_MSG_SESSION_START = 0,
    SYNC_MSG_EPOCH_REC,
    SYNC_MSG_SESSION_END,
    SYNC_MSG_SYNC_BATCH,
    SYNC_MSG_ALERT_PKT,
    SYNC_MSG_LIST_FILES,
    SYNC_MSG_PORTAL_START,
    SYNC_MSG_PORTAL_STOP,
    SYNC_MSG_LIVE_CONNECT,
    SYNC_MSG_LIVE_SLEEP_MODE,
    SYNC_MSG_LIVE_DISCONNECT,
    SYNC_MSG_LIVE_STATUS,
    SYNC_MSG_MEASURE_REPLY,
    SYNC_MSG_HR_LOG,
} storage_msg_type_t;

typedef struct {
    storage_msg_type_t type;
    union {
        kx_session_start_evt_t start;
        kx_epoch_record_t      epoch;
        kx_session_end_evt_t   end;
        kx_alert_packet_t      alert;
        kx_hr_log_record_t     hr_log;
        bool                   portal_saved;
    } u;
} storage_msg_t;

static QueueHandle_t s_queue = NULL;
static esp_pm_lock_handle_t s_pm_cpu_lock = NULL;
static esp_pm_lock_handle_t s_pm_nols_lock = NULL;

/* Active session state (owned exclusively by storage_sync_task) */
static bool s_session_open = false;
static char s_active_path[64] = {0};
static kx_session_header_t s_active_hdr;
static kx_epoch_record_t s_ram_buf[KX_EPOCH_RAM_BUF_CAP];
static uint8_t s_ram_buf_cnt = 0;
static uint16_t s_total_epochs_written = 0;
/* Static pending path table (avoids 1.5 KB stack allocation in storage_sync_task) */
static char s_pending_paths[KX_MAX_PENDING_FILES][96];

static void acquire_flash_wifi_locks(void) {
#if CONFIG_PM_ENABLE
    if (s_pm_cpu_lock) esp_pm_lock_acquire(s_pm_cpu_lock);
    if (s_pm_nols_lock) esp_pm_lock_acquire(s_pm_nols_lock);
#endif
}

static void release_flash_wifi_locks(void) {
#if CONFIG_PM_ENABLE
    if (s_pm_nols_lock) esp_pm_lock_release(s_pm_nols_lock);
    if (s_pm_cpu_lock) esp_pm_lock_release(s_pm_cpu_lock);
#endif
}

static void build_session_path(uint32_t session_id, char *dst, size_t dst_len) {
    snprintf(dst, dst_len, KX_FS_MOUNT_PATH "/sess_%" PRIu32 ".kxb", session_id);
}

static bool is_kxb_filename(const char *name) {
    if (strncmp(name, "sess_", 5) != 0) return false;
    size_t len = strlen(name);
    return (len >= 9 && strcmp(name + len - 4, ".kxb") == 0);
}

/* ============================================================================
 * LittleFS Mount & Boot Crash Recovery
 * ============================================================================ */
static esp_err_t mount_littlefs(void) {
    esp_vfs_littlefs_conf_t conf = {
        .base_path = KX_FS_MOUNT_PATH,
        .partition_label = KX_FS_PARTITION_LABEL,
        .format_if_mount_failed = true,
        .dont_mount = false,
    };
    esp_err_t err = esp_vfs_littlefs_register(&conf);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LittleFS mount failed: %s", esp_err_to_name(err));
        return err;
    }

    size_t total = 0, used = 0;
    if (esp_littlefs_info(KX_FS_PARTITION_LABEL, &total, &used) == ESP_OK) {
        ESP_LOGI(TAG, "LittleFS mounted at %s | Used: %u KB / %u KB",
                 KX_FS_MOUNT_PATH, (unsigned)(used / 1024U), (unsigned)(total / 1024U));
    }
    return ESP_OK;
}

static void run_boot_crash_recovery(void) {
    DIR *dir = opendir(KX_FS_MOUNT_PATH);
    if (dir == NULL) return;

    int recovered = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (!is_kxb_filename(ent->d_name)) continue;

        char full_path[96];
        snprintf(full_path, sizeof(full_path), KX_FS_MOUNT_PATH "/%.64s", ent->d_name);

        struct stat st;
        if (stat(full_path, &st) != 0 || st.st_size < (off_t)sizeof(kx_session_header_t)) {
            continue;
        }

        FILE *f = fopen(full_path, "r+b");
        if (f == NULL) continue;

        kx_session_header_t hdr;
        if (fread(&hdr, 1, sizeof(hdr), f) == sizeof(hdr) &&
            hdr.magic == KX_MAGIC_SESSION && hdr.tib_end_ts == 0) {
            uint16_t rec_epochs = (uint16_t)((st.st_size - (off_t)sizeof(kx_session_header_t)) /
                                             (off_t)sizeof(kx_epoch_record_t));
            hdr.epoch_count = rec_epochs;
            hdr.tib_end_ts = hdr.tib_start_ts + (uint32_t)rec_epochs * hdr.epoch_sec;
            hdr.header_flags |= KX_HDR_FLAG_CRASH_RECOVER;
            kx_session_header_finalize_crc(&hdr);

            fseek(f, 0, SEEK_SET);
            fwrite(&hdr, 1, sizeof(hdr), f);
            fflush(f);
            fsync(fileno(f));
            recovered++;
            ESP_LOGW(TAG, "CRASH RECOVERY: repaired %s -> %u epochs rescued (flags=0x%02X)",
                     ent->d_name, (unsigned)rec_epochs, (unsigned)hdr.header_flags);
        }
        fclose(f);
    }
    closedir(dir);

    if (recovered == 0) {
        ESP_LOGI(TAG, "Boot Crash Recovery: all .kxb files clean");
    }
}

/* ============================================================================
 * .kxb File Append & Verification Helpers
 * ============================================================================ */
static void flush_ram_buffer_to_flash(void) {
    if (!s_session_open || s_ram_buf_cnt == 0) return;

    acquire_flash_wifi_locks();
    FILE *f = fopen(s_active_path, "ab");
    if (f != NULL) {
        size_t bytes = (size_t)s_ram_buf_cnt * sizeof(kx_epoch_record_t);
        size_t written = fwrite(s_ram_buf, 1, bytes, f);
        fflush(f);
        fsync(fileno(f));
        fclose(f);
        if (written == bytes) {
            s_total_epochs_written += s_ram_buf_cnt;
            ESP_LOGI(TAG, "Flushed %u epochs (%u B) -> %s (total=%u epochs)",
                     (unsigned)s_ram_buf_cnt, (unsigned)bytes, s_active_path,
                     (unsigned)s_total_epochs_written);
        } else {
            ESP_LOGE(TAG, "Short write to %s (%u/%u B)", s_active_path, (unsigned)written, (unsigned)bytes);
        }
    } else {
        ESP_LOGE(TAG, "Failed to open %s for append", s_active_path);
    }
    s_ram_buf_cnt = 0;
    release_flash_wifi_locks();
}

static void handle_session_start(const kx_session_start_evt_t *evt) {
    /* Prevent overwriting an older unsynced .kxb file when RTC resets after reboot */
    uint32_t sid = evt->session_id;
    struct stat st;
    for (uint32_t tries = 0; tries < 1000U; tries++) {
        build_session_path(sid, s_active_path, sizeof(s_active_path));
        if (stat(s_active_path, &st) != 0) {
            break;
        }
        sid++;
    }
    if (sid != evt->session_id) {
        ESP_LOGW(TAG, "Session file collision for id=%" PRIu32 " -> using unique id=%" PRIu32,
                 evt->session_id, sid);
    }

    kx_session_header_init(&s_active_hdr,
                           kx_board_get_device_id(),
                           sid,
                           evt->tib_start_ts,
                           evt->trigger,
                           evt->battery_start_pct,
                           evt->header_flags);
    s_ram_buf_cnt = 0;
    s_total_epochs_written = 0;

    acquire_flash_wifi_locks();
    FILE *f = fopen(s_active_path, "wb");
    if (f != NULL) {
        fwrite(&s_active_hdr, 1, sizeof(s_active_hdr), f);
        fflush(f);
        fsync(fileno(f));
        fclose(f);
        s_session_open = true;
        ESP_LOGI(TAG, "Opened %s (32B header, flags=0x%02X)",
                 s_active_path, (unsigned)s_active_hdr.header_flags);
    } else {
        ESP_LOGE(TAG, "Failed to create %s", s_active_path);
        s_session_open = false;
    }
    release_flash_wifi_locks();
}

static void handle_epoch_record(const kx_epoch_record_t *rec) {
    if (!s_session_open) return;
    s_ram_buf[s_ram_buf_cnt++] = *rec;
    if (s_ram_buf_cnt >= KX_EPOCH_RAM_BUF_CAP) {
        flush_ram_buffer_to_flash();
    }
}

static void handle_session_end(const kx_session_end_evt_t *evt) {
    if (!s_session_open) return;

    /* Flush remaining epochs (< 8) */
    flush_ram_buffer_to_flash();

    s_active_hdr.tib_end_ts = evt->tib_end_ts;
    s_active_hdr.epoch_count = s_total_epochs_written;
    s_active_hdr.end_trigger = (uint8_t)evt->trigger;
    s_active_hdr.battery_end_pct = evt->battery_end_pct;
    kx_session_header_finalize_crc(&s_active_hdr);

    acquire_flash_wifi_locks();
    FILE *f = fopen(s_active_path, "r+b");
    if (f != NULL) {
        fseek(f, 0, SEEK_SET);
        fwrite(&s_active_hdr, 1, sizeof(s_active_hdr), f);
        fflush(f);
        fsync(fileno(f));
        fclose(f);
        ESP_LOGI(TAG, "Closed %s | epochs=%u | bat=%u%%->%u%% | crc=0x%04X",
                 s_active_path, (unsigned)s_active_hdr.epoch_count,
                 (unsigned)s_active_hdr.battery_start_pct,
                 (unsigned)s_active_hdr.battery_end_pct,
                 (unsigned)s_active_hdr.crc16);
    }
    s_session_open = false;
    release_flash_wifi_locks();
}

/* Verify a .kxb file on LittleFS and compute summary metrics */
static bool verify_kxb_file(const char *path, kx_session_header_t *out_hdr,
                            uint16_t *out_valid_epochs, uint16_t *out_crc_errors) {
    FILE *f = fopen(path, "rb");
    if (f == NULL) return false;

    kx_session_header_t hdr;
    if (fread(&hdr, 1, sizeof(hdr), f) != sizeof(hdr) || !kx_session_header_verify(&hdr)) {
        fclose(f);
        return false;
    }

    uint16_t valid = 0, crc_err = 0;
    uint8_t *probs = (uint8_t *)heap_caps_malloc(1440, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!probs) probs = (uint8_t *)malloc(1440);
    uint16_t prob_n = 0;

    kx_epoch_record_t rec;
    while (fread(&rec, 1, sizeof(rec), f) == sizeof(rec)) {
        if (kx_epoch_record_verify(&rec)) {
            valid++;
            if (probs && prob_n < 1440) {
                probs[prob_n++] = rec.edge_sleep_prob;
            }
        } else {
            crc_err++;
        }
    }
    fclose(f);

    if (probs && prob_n > 0) {
        kx_sleep_metrics_t m;
        kx_sleep_algo_compute_metrics(probs, prob_n, 128, &m);
        ESP_LOGI(TAG, "Session Summary (%s): TIB=%.1fm | TST=%.1fm | SOL=%.1fm | WASO=%.1fm | SE=%.1f%%",
                 path, m.tib_min, m.tst_min, m.sol_min, m.waso_min, m.se_pct);
    }
    if (probs) free(probs);

    if (out_hdr) *out_hdr = hdr;
    if (out_valid_epochs) *out_valid_epochs = valid;
    if (out_crc_errors) *out_crc_errors = crc_err;
    return (crc_err == 0);
}

static int collect_pending_kxb_files(char paths[][96], int max_files) {
    DIR *dir = opendir(KX_FS_MOUNT_PATH);
    if (dir == NULL) return 0;

    int count = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL && count < max_files) {
        if (!is_kxb_filename(ent->d_name)) continue;
        char full[96];
        snprintf(full, sizeof(full), KX_FS_MOUNT_PATH "/%.64s", ent->d_name);
        /* Never touch an actively open session file */
        if (s_session_open && strcmp(full, s_active_path) == 0) continue;
        strncpy(paths[count], full, 95);
        paths[count][95] = '\0';
        count++;
    }
    closedir(dir);
    return count;
}

static void list_littlefs_sessions(void) {
    DIR *dir = opendir(KX_FS_MOUNT_PATH);
    if (dir == NULL) {
        ESP_LOGW(TAG, "Cannot open %s", KX_FS_MOUNT_PATH);
        return;
    }
    ESP_LOGI(TAG, "=== LittleFS .kxb Session Files ===");
    int count = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (!is_kxb_filename(ent->d_name)) continue;
        char full[96];
        snprintf(full, sizeof(full), KX_FS_MOUNT_PATH "/%.64s", ent->d_name);
        struct stat st;
        stat(full, &st);
        kx_session_header_t hdr;
        uint16_t valid = 0, errs = 0;
        bool ok = verify_kxb_file(full, &hdr, &valid, &errs);
        ESP_LOGI(TAG, "  %s | %ld B | epochs=%u (crc_err=%u) | flags=0x%02X | %s",
                 ent->d_name, (long)st.st_size, (unsigned)valid, (unsigned)errs,
                 ok ? (unsigned)hdr.header_flags : 0U, ok ? "CRC OK" : "CORRUPT");
        count++;
    }
    closedir(dir);
    if (count == 0) {
        ESP_LOGI(TAG, "  (empty — press 's' to start/stop a sleep session)");
    }
}

static void spool_append_hr_log(const kx_hr_log_record_t *rec) {
    if (rec == NULL) return;
    acquire_flash_wifi_locks();
    struct stat st = {0};
    if (stat(KX_HR_LOG_SPOOL_PATH, &st) == 0) {
        size_t max_bytes = (size_t)KX_HR_LOG_SPOOL_MAX_REC * sizeof(kx_hr_log_record_t);
        if ((size_t)st.st_size >= max_bytes) {
            /* Keep newest half when offline spool is full */
            FILE *fr = fopen(KX_HR_LOG_SPOOL_PATH, "rb");
            if (fr != NULL) {
                size_t keep_recs = KX_HR_LOG_SPOOL_MAX_REC / 2U;
                size_t keep_bytes = keep_recs * sizeof(kx_hr_log_record_t);
                uint8_t *tmp = (uint8_t *)malloc(keep_bytes);
                if (tmp != NULL) {
                    fseek(fr, -(long)keep_bytes, SEEK_END);
                    size_t n = fread(tmp, 1, keep_bytes, fr);
                    fclose(fr);
                    FILE *fw = fopen(KX_HR_LOG_SPOOL_PATH, "wb");
                    if (fw != NULL) {
                        fwrite(tmp, 1, n, fw);
                        fflush(fw);
                        fsync(fileno(fw));
                        fclose(fw);
                    }
                    free(tmp);
                } else {
                    fclose(fr);
                }
            }
        }
    }

    FILE *f = fopen(KX_HR_LOG_SPOOL_PATH, "ab");
    if (f != NULL) {
        fwrite(rec, 1, sizeof(*rec), f);
        fflush(f);
        fsync(fileno(f));
        fclose(f);
        ESP_LOGI(TAG, "HR_LOG_1M buffered offline -> %s (HR=%.1f bpm, ts=%" PRIu32 ")",
                 KX_HR_LOG_SPOOL_PATH, rec->hr_bpm_x10 / 10.0f, rec->recorded_at_utc);
    }
    release_flash_wifi_locks();
}

static bool has_spooled_hr_logs(void) {
    struct stat st = {0};
    return (stat(KX_HR_LOG_SPOOL_PATH, &st) == 0 && st.st_size >= (off_t)sizeof(kx_hr_log_record_t));
}

static void wifi_evt_handler(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    (void)data;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (!kx_net_portal_is_active()) {
            esp_wifi_connect();
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_wifi_sta_connected = false;
        if (s_wifi_eg != NULL) xEventGroupSetBits(s_wifi_eg, WIFI_FAIL_BIT);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_wifi_sta_connected = true;
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            memcpy(s_wifi_cached_bssid, ap.bssid, 6);
            s_wifi_cached_channel = ap.primary;
            s_wifi_cache_valid = true;
        }
        if (s_wifi_eg != NULL) xEventGroupSetBits(s_wifi_eg, WIFI_CONNECTED_BIT);
    }
}

void kx_storage_wifi_ensure_inited(void) {
    if (s_wifi_inited) return;
    esp_netif_init();
    esp_err_t loop_err = esp_event_loop_create_default();
    if (loop_err != ESP_OK && loop_err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "esp_event_loop_create_default: %s", esp_err_to_name(loop_err));
    }
    esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&cfg);
    s_wifi_eg = xEventGroupCreate();
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_evt_handler, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_evt_handler, NULL);
    s_wifi_inited = true;
}

void kx_storage_wifi_invalidate_cache(void) {
    s_wifi_cache_valid = false;
    s_wifi_cached_channel = 0;
    memset(s_wifi_cached_bssid, 0, sizeof(s_wifi_cached_bssid));
}

void kx_storage_request_portal_stop_async(bool saved) {
    if (s_queue == NULL) return;
    storage_msg_t msg = {.type = SYNC_MSG_PORTAL_STOP, .u.portal_saved = saved};
    xQueueSend(s_queue, &msg, 0);
}

/* ============================================================================
 * Wi-Fi Fast-Reconnect, HTTP Binary Sync & MQTT QoS 1
 * ============================================================================ */
#if CONFIG_KX_WIFI_ENABLE_SYNC
static char s_http_resp[512];
static int  s_http_resp_len = 0;

static EventGroupHandle_t s_mqtt_eg = NULL;
#define MQTT_CONNECTED_BIT BIT0
#define MQTT_PUBLISHED_BIT BIT1
#define MQTT_ERROR_BIT     BIT2
static int s_mqtt_expected_msg_id = -1;
static uint32_t s_last_sync_utc = 0;
static volatile bool s_mqtt_vitals_refresh_req = false;

/* Persistent low-power MQTT session active ONLY during ACTIVE_UI (stopped in SLEEP/DEEP/PORTAL) */
static esp_mqtt_client_handle_t s_live_mqtt = NULL;
static volatile bool s_live_mqtt_connected = false;
static bool s_live_wifi_up = false;
static esp_timer_handle_t s_live_status_tmr = NULL;
static esp_timer_handle_t s_live_boot_tmr = NULL;
static char s_mqtt_client_id[24] = {0};

static void post_storage_msg_simple(storage_msg_type_t type) {
    if (s_queue == NULL) return;
    storage_msg_t msg = {.type = type};
    xQueueSend(s_queue, &msg, 0);
}

static void live_status_tmr_cb(void *arg) {
    (void)arg;
    post_storage_msg_simple(SYNC_MSG_LIVE_STATUS);
}

static void live_boot_tmr_cb(void *arg) {
    (void)arg;
    post_storage_msg_simple(SYNC_MSG_LIVE_CONNECT);
}

static esp_err_t http_evt_handler(esp_http_client_event_t *evt) {
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data_len > 0) {
        int space = (int)sizeof(s_http_resp) - 1 - s_http_resp_len;
        if (space > 0) {
            int copy = (evt->data_len < space) ? evt->data_len : space;
            memcpy(s_http_resp + s_http_resp_len, evt->data, copy);
            s_http_resp_len += copy;
            s_http_resp[s_http_resp_len] = '\0';
        }
    }
    return ESP_OK;
}

static bool wifi_connect_once(bool use_cache) {
    kx_storage_wifi_ensure_inited();

    kx_net_config_t net_cfg;
    kx_net_config_get(&net_cfg);

    wifi_config_t wcfg = {0};
    strncpy((char *)wcfg.sta.ssid, net_cfg.ssid, sizeof(wcfg.sta.ssid) - 1);
    strncpy((char *)wcfg.sta.password, net_cfg.password, sizeof(wcfg.sta.password) - 1);
    if (use_cache && s_wifi_cache_valid) {
        memcpy(wcfg.sta.bssid, s_wifi_cached_bssid, 6);
        wcfg.sta.bssid_set = true;
        wcfg.sta.channel = s_wifi_cached_channel;
        ESP_LOGI(TAG, "Wi-Fi Fast-Reconnect '%s' using cached BSSID ch=%u",
                 net_cfg.ssid, s_wifi_cached_channel);
    } else {
        ESP_LOGI(TAG, "Wi-Fi connecting to '%s'...", net_cfg.ssid);
    }

    xEventGroupClearBits(s_wifi_eg, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_set_config(WIFI_IF_STA, &wcfg);
    esp_wifi_start();

    EventBits_t bits = xEventGroupWaitBits(s_wifi_eg, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                                           pdTRUE, pdFALSE, pdMS_TO_TICKS(8000));
    if (bits & WIFI_CONNECTED_BIT) {
        return true;
    }
    esp_wifi_stop();
    return false;
}

static bool wifi_fast_connect(void) {
    if (s_wifi_cache_valid) {
        if (wifi_connect_once(true)) return true;
        ESP_LOGW(TAG, "Cached BSSID reconnect failed -> falling back to full Wi-Fi scan");
        s_wifi_cache_valid = false;
    }
    return wifi_connect_once(false);
}

static void handle_mqtt_cmd_json(const char *data, int len) {
    if (data == NULL || len <= 0 || len > 512) return;
    char buf[516];
    memcpy(buf, data, len);
    buf[len] = '\0';

    cJSON *root = cJSON_Parse(buf);
    if (root == NULL) {
        ESP_LOGW(TAG, "MQTT cmd JSON parse failed: %s", buf);
        return;
    }
    cJSON *cmd_item = cJSON_GetObjectItem(root, "cmd");
    if (!cJSON_IsString(cmd_item) || cmd_item->valuestring == NULL) {
        cJSON_Delete(root);
        return;
    }

    const char *cmd = cmd_item->valuestring;
    ESP_LOGI(TAG, "MQTT cmd received: %s", cmd);

    if (strcmp(cmd, "set_time") == 0) {
        cJSON *utc = cJSON_GetObjectItem(root, "utc");
        if (cJSON_IsNumber(utc) && utc->valuedouble >= (double)KX_TIME_VALID_EPOCH_MIN) {
            if (kx_sys_fsm_get_state() == KX_STATE_SLEEP_MONITORING) {
                ESP_LOGW(TAG, "Deferred set_time during SLEEP_MONITORING (monotonic clock guard)");
            } else {
                kx_time_set_utc((uint32_t)utc->valuedouble);
                if (s_live_mqtt != NULL) {
                    post_storage_msg_simple(SYNC_MSG_LIVE_STATUS);
                }
            }
        }
    } else if (strcmp(cmd, "start_sleep") == 0) {
        kx_sys_fsm_start_sleep(KX_TRIG_APP_REMOTE);
    } else if (strcmp(cmd, "stop_sleep") == 0) {
        kx_sys_fsm_stop_sleep(KX_TRIG_APP_REMOTE);
    } else if (strcmp(cmd, "set_thresholds") == 0) {
        kx_alert_thresholds_t th;
        kx_sys_fsm_get_thresholds(&th);
        cJSON *hr_hi = cJSON_GetObjectItem(root, "hr_high");
        cJSON *hr_lo = cJSON_GetObjectItem(root, "hr_low");
        cJSON *spo2  = cJSON_GetObjectItem(root, "spo2_low");
        cJSON *tmp   = cJSON_GetObjectItem(root, "temp_high");
        if (cJSON_IsNumber(hr_hi)) th.hr_high_x10 = (uint16_t)(hr_hi->valuedouble * 10.0);
        if (cJSON_IsNumber(hr_lo)) th.hr_low_x10  = (uint16_t)(hr_lo->valuedouble * 10.0);
        if (cJSON_IsNumber(spo2))  th.spo2_low_x10 = (uint16_t)(spo2->valuedouble * 10.0);
        if (cJSON_IsNumber(tmp))   th.temp_high_x100 = (int16_t)(tmp->valuedouble * 100.0);
        kx_sys_fsm_set_thresholds(&th);
    } else if (strcmp(cmd, "measure_vitals") == 0) {
        /* Trigger TMP117 one-shot via single-owner sensor_acq_task & reply via status publish */
        kx_pipeline_request_temp_trigger();
        s_mqtt_vitals_refresh_req = true;
        if (s_live_mqtt != NULL) {
            post_storage_msg_simple(SYNC_MSG_MEASURE_REPLY);
        }
    } else if (strcmp(cmd, "sync_now") == 0) {
        if (kx_sys_fsm_get_state() == KX_STATE_ACTIVE_UI) {
            kx_sys_fsm_request_sync();
        } else {
            ESP_LOGI(TAG, "MQTT sync_now noted (current state=%s)",
                     kx_fsm_state_name(kx_sys_fsm_get_state()));
        }
    } else if (strcmp(cmd, "ring_buzzer") == 0) {
        kx_sys_fsm_ring_buzzer();
    } else if (strcmp(cmd, "trigger_sos") == 0) {
        kx_latest_vitals_t v;
        kx_pipeline_get_latest_vitals(&v);
        kx_sys_fsm_trigger_sos(KX_ALERT_SOS_BUTTON,
                               2,
                               v.hr_valid ? v.hr_x10 : KX_INVALID_U16,
                               v.spo2_valid ? v.spo2_x10 : KX_INVALID_U16,
                               v.temp_valid ? v.temp_c_x100 : KX_INVALID_I16);
    } else {
        ESP_LOGW(TAG, "Unknown MQTT cmd: %s", cmd);
    }

    cJSON_Delete(root);
}

static void mqtt_evt_handler(void *arg, esp_event_base_t base, int32_t event_id, void *event_data) {
    (void)arg;
    (void)base;
    esp_mqtt_event_handle_t evt = (esp_mqtt_event_handle_t)event_data;
    bool is_live = (s_live_mqtt != NULL && evt->client == s_live_mqtt);
    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED:
        if (is_live) {
            s_live_mqtt_connected = true;
            char topic_cmd[64];
            snprintf(topic_cmd, sizeof(topic_cmd), "kxwatch/%08" PRIX32 "/cmd", kx_board_get_device_id());
            esp_mqtt_client_subscribe(evt->client, topic_cmd, 1);
            post_storage_msg_simple(SYNC_MSG_LIVE_STATUS);
            ESP_LOGI(TAG, "Live MQTT connected (persistent %s) -> subscribed %s",
                     s_mqtt_client_id, topic_cmd);
        }
        if (s_mqtt_eg) xEventGroupSetBits(s_mqtt_eg, MQTT_CONNECTED_BIT);
        break;
    case MQTT_EVENT_DISCONNECTED:
        if (is_live) {
            s_live_mqtt_connected = false;
        }
        break;
    case MQTT_EVENT_PUBLISHED:
        if (s_mqtt_eg && (s_mqtt_expected_msg_id < 0 || evt->msg_id == s_mqtt_expected_msg_id)) {
            xEventGroupSetBits(s_mqtt_eg, MQTT_PUBLISHED_BIT);
        }
        break;
    case MQTT_EVENT_DATA:
        handle_mqtt_cmd_json(evt->data, evt->data_len);
        break;
    case MQTT_EVENT_ERROR:
        if (is_live) {
            s_live_mqtt_connected = false;
        }
        if (s_mqtt_eg) xEventGroupSetBits(s_mqtt_eg, MQTT_ERROR_BIT);
        break;
    default:
        break;
    }
}

static esp_mqtt_client_handle_t mqtt_create_client_persistent(uint32_t timeout_ms, int keepalive_s) {
    if (s_mqtt_eg == NULL) {
        s_mqtt_eg = xEventGroupCreate();
    }
    if (s_mqtt_client_id[0] == '\0') {
        snprintf(s_mqtt_client_id, sizeof(s_mqtt_client_id), "kxwatch_%08" PRIX32,
                 kx_board_get_device_id());
    }

    kx_net_config_t net_cfg;
    kx_net_config_get(&net_cfg);

    esp_mqtt_client_config_t mcfg = {
        .broker.address.uri = net_cfg.mqtt_uri,
        .credentials.client_id = s_mqtt_client_id,
        .network.timeout_ms = (int)timeout_ms,
        .session.keepalive = keepalive_s,
        .session.disable_clean_session = true, /* Queue QoS 1 downlink cmds in Mosquitto */
    };
    return esp_mqtt_client_init(&mcfg);
}

static esp_mqtt_client_handle_t mqtt_connect_transient(uint32_t timeout_ms) {
    if (s_mqtt_eg == NULL) {
        s_mqtt_eg = xEventGroupCreate();
    }
    xEventGroupClearBits(s_mqtt_eg, MQTT_CONNECTED_BIT | MQTT_PUBLISHED_BIT | MQTT_ERROR_BIT);
    s_mqtt_expected_msg_id = -1;

    kx_net_config_t net_cfg;
    kx_net_config_get(&net_cfg);

    esp_mqtt_client_handle_t client = mqtt_create_client_persistent(timeout_ms, 15);
    if (client == NULL) return NULL;

    esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, mqtt_evt_handler, NULL);
    if (esp_mqtt_client_start(client) != ESP_OK) {
        esp_mqtt_client_destroy(client);
        return NULL;
    }

    EventBits_t bits = xEventGroupWaitBits(s_mqtt_eg, MQTT_CONNECTED_BIT | MQTT_ERROR_BIT,
                                           pdTRUE, pdFALSE, pdMS_TO_TICKS(timeout_ms));
    if (bits & MQTT_CONNECTED_BIT) {
        return client;
    }
    ESP_LOGW(TAG, "MQTT broker unreachable at %s (continuing)", net_cfg.mqtt_uri);
    esp_mqtt_client_stop(client);
    esp_mqtt_client_destroy(client);
    return NULL;
}

static void mqtt_disconnect_transient(esp_mqtt_client_handle_t client) {
    if (client == NULL) return;
    esp_mqtt_client_stop(client);
    esp_mqtt_client_destroy(client);
}

static void mqtt_publish_status_json(esp_mqtt_client_handle_t client,
                                     uint32_t dev_id,
                                     int pending_sessions) {
    char topic_status[64];
    snprintf(topic_status, sizeof(topic_status), "kxwatch/%08" PRIX32 "/status", dev_id);

    uint32_t bat_mv = 0;
    uint8_t bat_pct = 0;
    kx_sys_fsm_get_cached_battery(&bat_mv, &bat_pct);

    kx_latest_vitals_t v;
    kx_pipeline_get_latest_vitals(&v);

    char hr_json[16], spo2_json[16], temp_json[16];
    if (v.hr_valid && v.hr_x10 != KX_INVALID_U16) {
        snprintf(hr_json, sizeof(hr_json), "%.1f", v.hr_x10 / 10.0f);
    } else {
        strcpy(hr_json, "null");
    }
    if (v.spo2_valid && v.spo2_x10 != KX_INVALID_U16) {
        snprintf(spo2_json, sizeof(spo2_json), "%.1f", v.spo2_x10 / 10.0f);
    } else {
        strcpy(spo2_json, "null");
    }
    if (v.wearing && v.temp_valid && v.temp_c_x100 != KX_INVALID_I16) {
        snprintf(temp_json, sizeof(temp_json), "%.2f", v.temp_c_x100 / 100.0f);
    } else {
        strcpy(temp_json, "null");
    }

    uint32_t now_utc = kx_time_now_utc();
    uint32_t sync_utc = (s_last_sync_utc > 0) ? s_last_sync_utc : now_utc;
    const char *fsm_str = kx_fsm_state_name(kx_sys_fsm_get_state());

    char status_json[384];
    snprintf(status_json, sizeof(status_json),
             "{\"device_id\":\"%08" PRIX32 "\",\"fsm_state\":\"%s\",\"state\":\"%s\","
             "\"battery_pct\":%u,\"battery_mv\":%" PRIu32 ",\"wearing\":%s,"
             "\"fw_version\":\"%u.%u\",\"last_sync_utc\":%" PRIu32 ","
             "\"hr_bpm\":%s,\"spo2_pct\":%s,\"temp_c\":%s,"
             "\"pending_sessions\":%d,\"acc_present\":%s,\"utc\":%" PRIu32 "}",
             dev_id, fsm_str, fsm_str,
             (unsigned)bat_pct, bat_mv, v.wearing ? "true" : "false",
             (unsigned)KX_FW_VER_MAJOR, (unsigned)KX_FW_VER_MINOR, sync_utc,
             hr_json, spo2_json, temp_json,
             pending_sessions,
             kx_sys_fsm_is_acc_present() ? "true" : "false",
             now_utc);

    xEventGroupClearBits(s_mqtt_eg, MQTT_PUBLISHED_BIT);
    s_mqtt_expected_msg_id = esp_mqtt_client_publish(client, topic_status, status_json, 0, 1, 1);
    xEventGroupWaitBits(s_mqtt_eg, MQTT_PUBLISHED_BIT, pdTRUE, pdFALSE, pdMS_TO_TICKS(2000));
    ESP_LOGI(TAG, "MQTT QoS 1 status published -> %s", topic_status);
}

static bool mqtt_publish_hr_log_json(esp_mqtt_client_handle_t client,
                                     uint32_t dev_id,
                                     const kx_hr_log_record_t *rec) {
    if (client == NULL || rec == NULL) return false;

    char topic[64];
    snprintf(topic, sizeof(topic), "kxwatch/%08" PRIX32 "/hr_log", dev_id);

    uint32_t now_utc = kx_time_now_utc();
    bool time_synced = (rec->flags & KX_HR_LOG_FLAG_TIME_SYNCED) != 0U;

    char payload[288];
    snprintf(payload, sizeof(payload),
             "{\"device_id\":\"%08" PRIX32 "\",\"recorded_at_utc\":%" PRIu32 ","
             "\"device_now_utc\":%" PRIu32 ",\"hr_bpm\":%.1f,\"hr_min_bpm\":%.1f,"
             "\"hr_max_bpm\":%.1f,\"sqi\":%u,\"sample_count\":%u,"
             "\"source\":\"LIVE_HR_TAB2\",\"time_synced\":%s}",
             dev_id,
             rec->recorded_at_utc,
             now_utc,
             rec->hr_bpm_x10 / 10.0f,
             rec->hr_min_x10 / 10.0f,
             rec->hr_max_x10 / 10.0f,
             (unsigned)rec->sqi_avg,
             (unsigned)rec->sample_count,
             time_synced ? "true" : "false");

    xEventGroupClearBits(s_mqtt_eg, MQTT_PUBLISHED_BIT);
    int msg_id = esp_mqtt_client_publish(client, topic, payload, 0, 1, 0);
    if (msg_id < 0) return false;
    s_mqtt_expected_msg_id = msg_id;
    EventBits_t pub = xEventGroupWaitBits(
        s_mqtt_eg, MQTT_PUBLISHED_BIT, pdTRUE, pdFALSE, pdMS_TO_TICKS(2000));
    bool ok = (pub & MQTT_PUBLISHED_BIT) != 0;
    ESP_LOGI(TAG, "MQTT QoS 1 HR_LOG (%s) -> %s | HR=%.1f bpm ts=%" PRIu32,
             ok ? "PUBACK OK" : "TIMEOUT", topic, rec->hr_bpm_x10 / 10.0f, rec->recorded_at_utc);
    return ok;
}

static void flush_spooled_hr_logs_mqtt(esp_mqtt_client_handle_t client) {
    if (client == NULL || !has_spooled_hr_logs()) return;

    struct stat st = {0};
    if (stat(KX_HR_LOG_SPOOL_PATH, &st) != 0 || st.st_size < (off_t)sizeof(kx_hr_log_record_t)) {
        return;
    }
    size_t total_recs = (size_t)st.st_size / sizeof(kx_hr_log_record_t);
    if (total_recs == 0U) return;

    kx_hr_log_record_t *recs = (kx_hr_log_record_t *)malloc(total_recs * sizeof(kx_hr_log_record_t));
    if (recs == NULL) return;

    FILE *f = fopen(KX_HR_LOG_SPOOL_PATH, "rb");
    size_t read_recs = 0;
    if (f != NULL) {
        read_recs = fread(recs, sizeof(kx_hr_log_record_t), total_recs, f);
        fclose(f);
    }

    uint32_t dev_id = kx_board_get_device_id();
    size_t sent = 0;
    for (size_t i = 0; i < read_recs; i++) {
        if (!mqtt_publish_hr_log_json(client, dev_id, &recs[i])) {
            break;
        }
        sent++;
    }

    if (sent == read_recs) {
        unlink(KX_HR_LOG_SPOOL_PATH);
        ESP_LOGI(TAG, "Flushed %u spooled HR log(s) over MQTT & cleared spool", (unsigned)sent);
    } else if (sent > 0U) {
        FILE *fw = fopen(KX_HR_LOG_SPOOL_PATH, "wb");
        if (fw != NULL) {
            fwrite(&recs[sent], sizeof(kx_hr_log_record_t), read_recs - sent, fw);
            fflush(fw);
            fsync(fileno(fw));
            fclose(fw);
        }
        ESP_LOGW(TAG, "Partially flushed %u/%u spooled HR logs over MQTT",
                 (unsigned)sent, (unsigned)read_recs);
    }
    free(recs);
}

static bool build_hr_batch_url(const char *sync_url, char *out_url, size_t out_len) {
    if (sync_url == NULL || sync_url[0] == '\0' || out_len < 32U) return false;
    const char *needle = "/api/v1/sessions/binary";
    const char *pos = strstr(sync_url, needle);
    if (pos == NULL) return false;
    size_t prefix_len = (size_t)(pos - sync_url);
    int written = snprintf(out_url, out_len, "%.*s/api/v1/vitals/hr-logs/batch",
                           (int)prefix_len, sync_url);
    return (written > 0 && (size_t)written < out_len);
}

static void flush_spooled_hr_logs_http(void) {
    if (!has_spooled_hr_logs()) return;

    kx_net_config_t net_cfg;
    kx_net_config_get(&net_cfg);
    char batch_url[160];
    if (!build_hr_batch_url(net_cfg.backend_url, batch_url, sizeof(batch_url))) {
        return;
    }

    struct stat st = {0};
    if (stat(KX_HR_LOG_SPOOL_PATH, &st) != 0 || st.st_size < (off_t)sizeof(kx_hr_log_record_t)) {
        return;
    }
    size_t total_recs = (size_t)st.st_size / sizeof(kx_hr_log_record_t);
    if (total_recs == 0U) return;

    kx_hr_log_record_t *recs = (kx_hr_log_record_t *)malloc(total_recs * sizeof(kx_hr_log_record_t));
    if (recs == NULL) return;
    FILE *f = fopen(KX_HR_LOG_SPOOL_PATH, "rb");
    size_t read_recs = 0;
    if (f != NULL) {
        read_recs = fread(recs, sizeof(kx_hr_log_record_t), total_recs, f);
        fclose(f);
    }
    if (read_recs == 0U) {
        free(recs);
        return;
    }

    char dev_str[16];
    snprintf(dev_str, sizeof(dev_str), "%08" PRIX32, kx_board_get_device_id());
    uint32_t dev_now_utc = kx_time_now_utc();

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "device_id", dev_str);
    cJSON_AddNumberToObject(root, "device_now_utc", (double)dev_now_utc);
    cJSON *arr = cJSON_AddArrayToObject(root, "records");
    for (size_t i = 0; i < read_recs; i++) {
        cJSON *item = cJSON_CreateObject();
        cJSON_AddNumberToObject(item, "recorded_at_utc", (double)recs[i].recorded_at_utc);
        cJSON_AddNumberToObject(item, "hr_bpm", recs[i].hr_bpm_x10 / 10.0);
        cJSON_AddNumberToObject(item, "hr_min_bpm", recs[i].hr_min_x10 / 10.0);
        cJSON_AddNumberToObject(item, "hr_max_bpm", recs[i].hr_max_x10 / 10.0);
        cJSON_AddNumberToObject(item, "sqi", recs[i].sqi_avg);
        cJSON_AddNumberToObject(item, "sample_count", recs[i].sample_count);
        cJSON_AddStringToObject(item, "source", "LIVE_HR_TAB2");
        cJSON_AddBoolToObject(item, "time_synced", (recs[i].flags & KX_HR_LOG_FLAG_TIME_SYNCED) != 0U);
        cJSON_AddItemToArray(arr, item);
    }
    free(recs);

    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (body == NULL) return;

    s_http_resp_len = 0;
    s_http_resp[0] = '\0';
    esp_http_client_config_t hcfg = {
        .url = batch_url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 8000,
        .event_handler = http_evt_handler,
    };
    esp_http_client_handle_t client = esp_http_client_init(&hcfg);
    if (client != NULL) {
        esp_http_client_set_header(client, "Content-Type", "application/json");
        esp_http_client_set_post_field(client, body, (int)strlen(body));
        esp_err_t perr = esp_http_client_perform(client);
        int status = esp_http_client_get_status_code(client);
        if (perr == ESP_OK && status == 200) {
            unlink(KX_HR_LOG_SPOOL_PATH);
            ESP_LOGI(TAG, "HTTP batch uploaded %u spooled HR log(s) -> %s", (unsigned)read_recs, batch_url);
        } else {
            ESP_LOGW(TAG, "HTTP batch HR log upload failed (err=%s status=%d)", esp_err_to_name(perr), status);
        }
        esp_http_client_cleanup(client);
    }
    free(body);
}

static void mqtt_exchange_status_and_cmd(int pending_sessions) {
    esp_mqtt_client_handle_t client = mqtt_connect_transient(4000);
    if (client == NULL) return;

    uint32_t dev_id = kx_board_get_device_id();
    char topic_cmd[64];
    snprintf(topic_cmd, sizeof(topic_cmd), "kxwatch/%08" PRIX32 "/cmd", dev_id);

    s_mqtt_vitals_refresh_req = false;

    esp_mqtt_client_subscribe(client, topic_cmd, 1);
    mqtt_publish_status_json(client, dev_id, pending_sessions);
    flush_spooled_hr_logs_mqtt(client);

    /* Brief window to drain any queued downlink commands on kxwatch/{id}/cmd */
    vTaskDelay(pdMS_TO_TICKS(1000));

    if (s_mqtt_vitals_refresh_req) {
        s_mqtt_vitals_refresh_req = false;
        kx_pipeline_request_temp_read();
        vTaskDelay(pdMS_TO_TICKS(150));
        mqtt_publish_status_json(client, dev_id, pending_sessions);
    }

    mqtt_disconnect_transient(client);
}

static bool upload_single_kxb_http(const char *path,
                                   const kx_session_header_t *hdr,
                                   uint16_t *out_accepted,
                                   uint32_t *out_server_utc) {
    struct stat st = {0};
    if (stat(path, &st) != 0 || st.st_size < (off_t)sizeof(kx_session_header_t)) {
        return false;
    }

    uint8_t *payload = (uint8_t *)heap_caps_malloc(st.st_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!payload) payload = (uint8_t *)malloc(st.st_size);
    FILE *f = fopen(path, "rb");
    if (!payload || !f || fread(payload, 1, st.st_size, f) != (size_t)st.st_size) {
        if (f) fclose(f);
        if (payload) free(payload);
        ESP_LOGE(TAG, "Failed to read %s (%ld B) into RAM", path, (long)st.st_size);
        return false;
    }
    fclose(f);

    uint32_t dev_now_utc = kx_time_now_utc();
    char hdr_dev[16], hdr_sess[16], hdr_utc[16];
    snprintf(hdr_dev, sizeof(hdr_dev), "%08" PRIX32, hdr->device_id);
    snprintf(hdr_sess, sizeof(hdr_sess), "%" PRIu32, hdr->session_id);
    snprintf(hdr_utc, sizeof(hdr_utc), "%" PRIu32, dev_now_utc);

    kx_net_config_t net_cfg;
    kx_net_config_get(&net_cfg);

    s_http_resp_len = 0;
    s_http_resp[0] = '\0';
    esp_http_client_config_t hcfg = {
        .url = net_cfg.backend_url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 10000,
        .event_handler = http_evt_handler,
    };
    esp_http_client_handle_t client = esp_http_client_init(&hcfg);
    if (client == NULL) {
        ESP_LOGE(TAG, "esp_http_client_init failed (out of memory)");
        free(payload);
        return false;
    }
    esp_http_client_set_header(client, "Content-Type", "application/octet-stream");
    esp_http_client_set_header(client, "X-Device-ID", hdr_dev);
    esp_http_client_set_header(client, "X-Session-ID", hdr_sess);
    esp_http_client_set_header(client, "X-Device-Now-UTC", hdr_utc);
    esp_http_client_set_post_field(client, (const char *)payload, st.st_size);

    bool ok = false;
    esp_err_t perr = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    if (perr == ESP_OK && status == 200) {
        cJSON *root = cJSON_Parse(s_http_resp);
        if (root) {
            cJSON *acc = cJSON_GetObjectItem(root, "accepted_epochs");
            cJSON *sutc = cJSON_GetObjectItem(root, "server_utc");
            if (cJSON_IsNumber(sutc) && out_server_utc) {
                *out_server_utc = (uint32_t)sutc->valuedouble;
            }
            if (cJSON_IsNumber(acc) && acc->valueint == (int)hdr->epoch_count) {
                ok = true;
                if (out_accepted) *out_accepted = (uint16_t)acc->valueint;
            } else {
                ESP_LOGW(TAG, "ACK mismatch for %s: resp=%s", path, s_http_resp);
            }
            cJSON_Delete(root);
        }
    } else {
        ESP_LOGW(TAG, "HTTP POST %s failed: err=%s status=%d resp=%s",
                 path, esp_err_to_name(perr), status, s_http_resp);
    }

    esp_http_client_cleanup(client);
    free(payload);
    return ok;
}

static void live_mqtt_stop(bool publish_final_status) {
    if (s_live_status_tmr != NULL) {
        esp_timer_stop(s_live_status_tmr);
    }
    if (s_live_mqtt != NULL) {
        if (publish_final_status && s_live_mqtt_connected) {
            int pend = collect_pending_kxb_files(s_pending_paths, KX_MAX_PENDING_FILES);
            mqtt_publish_status_json(s_live_mqtt, kx_board_get_device_id(), pend);
        }
        esp_mqtt_client_handle_t c = s_live_mqtt;
        s_live_mqtt = NULL;
        s_live_mqtt_connected = false;
        esp_mqtt_client_stop(c);
        esp_mqtt_client_destroy(c);
    }
    if (s_live_wifi_up) {
        esp_wifi_stop();
        s_live_wifi_up = false;
        s_wifi_sta_connected = false;
        ESP_LOGI(TAG, "ACTIVE_UI live Wi-Fi/MQTT stopped cleanly (0 mA radio)");
    }
}

static void live_mqtt_ensure_connected(wifi_ps_type_t ps_mode, int64_t status_period_us) {
    if (kx_net_portal_is_active()) {
        return;
    }
    if (s_live_wifi_up && !s_wifi_sta_connected) {
        live_mqtt_stop(false);
    }

    if (s_live_mqtt != NULL && s_live_wifi_up && s_wifi_sta_connected) {
        esp_wifi_set_ps(ps_mode);
        if (s_live_status_tmr != NULL) {
            esp_timer_stop(s_live_status_tmr);
            esp_timer_start_periodic(s_live_status_tmr, status_period_us);
        }
        if (s_live_mqtt_connected) {
            post_storage_msg_simple(SYNC_MSG_LIVE_STATUS);
        }
        return;
    }

    kx_net_config_t net_cfg;
    kx_net_config_get(&net_cfg);
    if (net_cfg.ssid[0] == '\0' || net_cfg.mqtt_uri[0] == '\0') {
        return;
    }

    if (!s_live_wifi_up) {
        if (!wifi_fast_connect()) {
            ESP_LOGW(TAG, "Live Wi-Fi connect skipped (AP '%s' unreachable)", net_cfg.ssid);
            return;
        }
        s_live_wifi_up = true;
    }
    esp_wifi_set_ps(ps_mode);

    if (s_live_mqtt == NULL) {
        if (s_mqtt_eg == NULL) {
            s_mqtt_eg = xEventGroupCreate();
        }
        xEventGroupClearBits(s_mqtt_eg, MQTT_CONNECTED_BIT | MQTT_ERROR_BIT);
        s_live_mqtt = mqtt_create_client_persistent(4000, 30);
        if (s_live_mqtt == NULL) {
            live_mqtt_stop(false);
            return;
        }
        esp_mqtt_client_register_event(s_live_mqtt, ESP_EVENT_ANY_ID, mqtt_evt_handler, NULL);
        if (esp_mqtt_client_start(s_live_mqtt) != ESP_OK) {
            live_mqtt_stop(false);
            return;
        }
        EventBits_t bits = xEventGroupWaitBits(s_mqtt_eg, MQTT_CONNECTED_BIT | MQTT_ERROR_BIT,
                                               pdTRUE, pdFALSE, pdMS_TO_TICKS(4500));
        if (!(bits & MQTT_CONNECTED_BIT)) {
            ESP_LOGW(TAG, "Live MQTT broker unreachable (%s) -> stopping radio", net_cfg.mqtt_uri);
            live_mqtt_stop(false);
            return;
        }
    }

    if (s_live_status_tmr == NULL) {
        esp_timer_create_args_t ta = {.callback = live_status_tmr_cb, .name = "kx_mqtt_stat"};
        esp_timer_create(&ta, &s_live_status_tmr);
    }
    if (s_live_status_tmr != NULL) {
        esp_timer_stop(s_live_status_tmr);
        esp_timer_start_periodic(s_live_status_tmr, status_period_us);
    }
}

static void live_mqtt_start_if_active_ui(void) {
    if (kx_sys_fsm_get_state() != KX_STATE_ACTIVE_UI || kx_net_portal_is_active()) {
        return;
    }
    live_mqtt_ensure_connected(WIFI_PS_MIN_MODEM, 8LL * 1000000LL);
}

#if CONFIG_KX_SLEEP_KEEP_MQTT_ALIVE
static void live_mqtt_enter_sleep_mode(void) {
    if (kx_sys_fsm_get_state() != KX_STATE_SLEEP_MONITORING || kx_net_portal_is_active()) {
        return;
    }
    live_mqtt_ensure_connected(WIFI_PS_MAX_MODEM, 30LL * 1000000LL);
    if (s_live_wifi_up) {
        ESP_LOGI(TAG, "SLEEP_MONITORING live MQTT kept alive (WIFI_PS_MAX_MODEM, 30s status)");
    }
}
#endif

static void handle_live_status_publish(void) {
    if (kx_net_portal_is_active()) return;
    kx_fsm_state_t st = kx_sys_fsm_get_state();
#if CONFIG_KX_SLEEP_KEEP_MQTT_ALIVE
    bool can_reconn = (st == KX_STATE_ACTIVE_UI || st == KX_STATE_SLEEP_MONITORING);
#else
    bool can_reconn = (st == KX_STATE_ACTIVE_UI);
#endif
    if (s_live_wifi_up && !s_wifi_sta_connected) {
        if (can_reconn) {
            /* Gentle periodic reconnect attempt if router dropped STA */
            esp_wifi_connect();
        }
        return;
    }
    if (s_live_mqtt == NULL || !s_live_mqtt_connected) return;
    int pend = collect_pending_kxb_files(s_pending_paths, KX_MAX_PENDING_FILES);
    mqtt_publish_status_json(s_live_mqtt, kx_board_get_device_id(), pend);
    if (has_spooled_hr_logs()) {
        flush_spooled_hr_logs_mqtt(s_live_mqtt);
    }
}

static void handle_hr_log_record(const kx_hr_log_record_t *rec) {
    if (rec == NULL) return;
    if (kx_net_portal_is_active()) {
        spool_append_hr_log(rec);
        return;
    }
    if (s_live_mqtt != NULL && s_live_mqtt_connected) {
        if (has_spooled_hr_logs()) {
            flush_spooled_hr_logs_mqtt(s_live_mqtt);
        }
        if (!mqtt_publish_hr_log_json(s_live_mqtt, kx_board_get_device_id(), rec)) {
            spool_append_hr_log(rec);
        }
    } else {
        spool_append_hr_log(rec);
    }
}

static void handle_measure_vitals_reply(void) {
    if (s_live_mqtt == NULL || !s_live_mqtt_connected) return;
    vTaskDelay(pdMS_TO_TICKS(220));
    kx_pipeline_request_temp_read();
    vTaskDelay(pdMS_TO_TICKS(80));
    handle_live_status_publish();
}
#endif

static void handle_portal_stop(bool saved);

static void handle_portal_start(void) {
    if (kx_net_portal_is_active()) return;
#if CONFIG_KX_WIFI_ENABLE_SYNC
    live_mqtt_stop(false);
#endif
    if (!s_portal_locks_held) {
        acquire_flash_wifi_locks();
        s_portal_locks_held = true;
    }
    if (kx_net_portal_start(NULL) != ESP_OK) {
        handle_portal_stop(false);
    }
}

static void handle_portal_stop(bool saved) {
    bool was_active = kx_net_portal_is_active();
    kx_net_portal_stop(false, saved);
    if (s_portal_locks_held) {
        release_flash_wifi_locks();
        s_portal_locks_held = false;
    }
    if (was_active || saved) {
        kx_net_config_t cur;
        kx_net_config_get(&cur);
        kx_portal_done_evt_t done = {.saved = saved};
        strncpy(done.ssid, cur.ssid, sizeof(done.ssid) - 1);
        done.ssid[sizeof(done.ssid) - 1] = '\0';
        esp_event_post_to(kx_events_get_loop(), KX_EVENTS, KX_EVT_WIFI_PORTAL_STOP,
                          &done, sizeof(done), pdMS_TO_TICKS(100));
#if CONFIG_KX_WIFI_ENABLE_SYNC
        if (saved && kx_sys_fsm_get_state() == KX_STATE_ACTIVE_UI) {
            post_storage_msg_simple(SYNC_MSG_LIVE_CONNECT);
        }
#endif
    }
}

static void handle_sync_batch(void) {
    if (kx_net_portal_is_active()) {
        handle_portal_stop(false);
    }
    acquire_flash_wifi_locks();

    kx_sync_done_evt_t done = {
        .success = false,
        .session_id = s_active_hdr.session_id,
        .accepted_epochs = 0,
        .server_utc = 0,
    };

    int n_files = collect_pending_kxb_files(s_pending_paths, KX_MAX_PENDING_FILES);
    ESP_LOGI(TAG, "SYNC_BATCH | Found %d pending .kxb file(s) on LittleFS", n_files);

#if CONFIG_KX_WIFI_ENABLE_SYNC
    if (s_live_wifi_up && !s_wifi_sta_connected) {
        live_mqtt_stop(false);
    }
    bool wifi_ok = (s_live_wifi_up && s_wifi_sta_connected) || wifi_fast_connect();
    if (wifi_ok) {
        if (s_live_wifi_up) {
            esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
        }
        if (s_live_mqtt != NULL && s_live_mqtt_connected) {
            /* Push SYNC_BATCH state immediately so the app shows syncing in realtime */
            mqtt_publish_status_json(s_live_mqtt, kx_board_get_device_id(), n_files);
        }
        int uploaded = 0;
        int removed = 0;
        uint16_t total_accepted = 0;

        for (int i = 0; i < n_files; i++) {
            kx_session_header_t hdr;
            uint16_t valid_epochs = 0, crc_errs = 0;
            bool file_ok = verify_kxb_file(s_pending_paths[i], &hdr, &valid_epochs, &crc_errs);
            if (!file_ok) {
                ESP_LOGW(TAG, "Skipping corrupt file %s (crc_errs=%u)", s_pending_paths[i], (unsigned)crc_errs);
                continue;
            }
            if (valid_epochs == 0) {
                ESP_LOGW(TAG, "Removing empty 0-epoch file %s", s_pending_paths[i]);
                unlink(s_pending_paths[i]);
                removed++;
                continue;
            }

            uint16_t accepted = 0;
            uint32_t srv_utc = 0;
            if (upload_single_kxb_http(s_pending_paths[i], &hdr, &accepted, &srv_utc)) {
                uploaded++;
                removed++;
                total_accepted += accepted;
                done.session_id = hdr.session_id;
                if (srv_utc >= KX_TIME_VALID_EPOCH_MIN) {
                    done.server_utc = srv_utc;
                    s_last_sync_utc = srv_utc;
                    kx_time_set_utc(srv_utc);
                } else {
                    s_last_sync_utc = kx_time_now_utc();
                }
                /* Per docs/02: remove .kxb ONLY after verified HTTP 200 & accepted_epochs match */
                unlink(s_pending_paths[i]);
                ESP_LOGI(TAG, "Synced & removed %s (%u epochs, server_utc=%" PRIu32 ")",
                         s_pending_paths[i], (unsigned)accepted, srv_utc);
            }
        }

        int remaining = n_files - removed;
        if (s_live_mqtt != NULL && s_live_mqtt_connected) {
            mqtt_publish_status_json(s_live_mqtt, kx_board_get_device_id(),
                                     remaining > 0 ? remaining : 0);
            flush_spooled_hr_logs_mqtt(s_live_mqtt);
            if (has_spooled_hr_logs()) {
                flush_spooled_hr_logs_http();
            }
        } else {
            mqtt_exchange_status_and_cmd(remaining > 0 ? remaining : 0);
            if (has_spooled_hr_logs()) {
                flush_spooled_hr_logs_http();
            }
            if (!s_live_wifi_up) {
                esp_wifi_stop();
                s_wifi_sta_connected = false;
            }
        }

        done.success = (n_files == 0 || uploaded > 0 || removed == n_files);
        done.accepted_epochs = total_accepted;
    } else {
        ESP_LOGW(TAG, "Wi-Fi connect failed -> keeping %d .kxb file(s) safely on LittleFS", n_files);
    }
#else
    uint16_t verified_epochs = 0;
    for (int i = 0; i < n_files; i++) {
        kx_session_header_t hdr;
        uint16_t valid = 0, errs = 0;
        if (verify_kxb_file(s_pending_paths[i], &hdr, &valid, &errs)) {
            verified_epochs += valid;
            done.session_id = hdr.session_id;
        }
    }
    ESP_LOGI(TAG, "SYNC_BATCH [OFFLINE_DRYRUN] | Verified %u epoch(s) across %d .kxb file(s)",
             (unsigned)verified_epochs, n_files);
    done.success = true;
    done.accepted_epochs = verified_epochs;
#endif

    release_flash_wifi_locks();
    esp_event_post_to(kx_events_get_loop(), KX_EVENTS, KX_EVT_SYNC_DONE,
                      &done, sizeof(done), pdMS_TO_TICKS(100));
}

static void handle_alert_packet(const kx_alert_packet_t *pkt) {
    bool crc_ok = kx_alert_packet_verify(pkt);
    ESP_LOGW(TAG,
             "ALERT_SOS (24B, CRC=%s) | topic=kxwatch/%08" PRIX32 "/alert | type=%u | sev=%u | "
             "HR=%.1f | SpO2=%.1f%% | T=%.2fC | Bat=%u%%",
             crc_ok ? "OK" : "BAD", pkt->device_id, (unsigned)pkt->alert_type, (unsigned)pkt->severity,
             (pkt->hr_x10 != KX_INVALID_U16) ? (pkt->hr_x10 / 10.0f) : -1.0f,
             (pkt->spo2_x10 != KX_INVALID_U16) ? (pkt->spo2_x10 / 10.0f) : -1.0f,
             (pkt->temp_c_x100 != KX_INVALID_I16) ? (pkt->temp_c_x100 / 100.0f) : -1.0f,
             (unsigned)pkt->battery_pct);

#if CONFIG_KX_WIFI_ENABLE_SYNC
    if (!crc_ok) return;
    if (kx_net_portal_is_active()) {
        handle_portal_stop(false);
    }
    acquire_flash_wifi_locks();
    char topic[64];
    snprintf(topic, sizeof(topic), "kxwatch/%08" PRIX32 "/alert", pkt->device_id);
    if (s_live_mqtt != NULL && s_live_mqtt_connected) {
        /* Instant alert publish (<50ms) over live ACTIVE_UI MQTT connection */
        xEventGroupClearBits(s_mqtt_eg, MQTT_PUBLISHED_BIT);
        s_mqtt_expected_msg_id = esp_mqtt_client_publish(
            s_live_mqtt, topic, (const char *)pkt, (int)sizeof(*pkt), 1, 0);
        EventBits_t pub = xEventGroupWaitBits(
            s_mqtt_eg, MQTT_PUBLISHED_BIT, pdTRUE, pdFALSE, pdMS_TO_TICKS(3000));
        ESP_LOGI(TAG, "MQTT QoS 1 ALERT publish [LIVE] (%s) -> %s",
                 (pub & MQTT_PUBLISHED_BIT) ? "PUBACK OK" : "TIMEOUT", topic);
    } else if (wifi_fast_connect()) {
        esp_mqtt_client_handle_t client = mqtt_connect_transient(4000);
        if (client != NULL) {
            xEventGroupClearBits(s_mqtt_eg, MQTT_PUBLISHED_BIT);
            s_mqtt_expected_msg_id = esp_mqtt_client_publish(
                client, topic, (const char *)pkt, (int)sizeof(*pkt), 1, 0);
            EventBits_t pub = xEventGroupWaitBits(
                s_mqtt_eg, MQTT_PUBLISHED_BIT, pdTRUE, pdFALSE, pdMS_TO_TICKS(3000));
            ESP_LOGI(TAG, "MQTT QoS 1 ALERT publish (%s) -> %s",
                     (pub & MQTT_PUBLISHED_BIT) ? "PUBACK OK" : "TIMEOUT", topic);
            mqtt_disconnect_transient(client);
        }
        esp_wifi_stop();
    } else {
        ESP_LOGE(TAG, "ALERT_SOS Wi-Fi connect failed — alert could not be pushed over MQTT");
    }
    release_flash_wifi_locks();
#endif
}

/* --- Downstream epoch sink & event bridge --- */
static void on_epoch_from_pipeline(const kx_epoch_record_t *rec) {
    if (s_queue == NULL || rec == NULL) return;
    storage_msg_t msg = {.type = SYNC_MSG_EPOCH_REC, .u.epoch = *rec};
    xQueueSend(s_queue, &msg, pdMS_TO_TICKS(50));
}

static void on_kx_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    (void)base;
    if (s_queue == NULL) return;
    storage_msg_t msg = {0};
    switch (id) {
    case KX_EVT_SESSION_START:
        msg.type = SYNC_MSG_SESSION_START;
        msg.u.start = *(const kx_session_start_evt_t *)data;
        break;
    case KX_EVT_SESSION_END:
        msg.type = SYNC_MSG_SESSION_END;
        msg.u.end = *(const kx_session_end_evt_t *)data;
        break;
    case KX_EVT_SYNC_REQUEST:
        msg.type = SYNC_MSG_SYNC_BATCH;
        break;
    case KX_EVT_ALERT_TRIGGER:
        msg.type = SYNC_MSG_ALERT_PKT;
        msg.u.alert = *(const kx_alert_packet_t *)data;
        break;
    case KX_EVT_HR_LOG_READY:
        if (data == NULL) return;
        msg.type = SYNC_MSG_HR_LOG;
        msg.u.hr_log = *(const kx_hr_log_record_t *)data;
        break;
    case KX_EVT_LIST_SESSIONS:
        msg.type = SYNC_MSG_LIST_FILES;
        break;
    case KX_EVT_WIFI_PORTAL_START:
        msg.type = SYNC_MSG_PORTAL_START;
        break;
    case KX_EVT_WIFI_PORTAL_STOP:
        /* Ignore self-emitted stop notifications; only stop if portal is still running */
        if (!kx_net_portal_is_active()) return;
        msg.type = SYNC_MSG_PORTAL_STOP;
        msg.u.portal_saved = false;
        break;
    case KX_EVT_STATE_CHANGED:
        if (data != NULL) {
            const kx_state_change_evt_t *se = (const kx_state_change_evt_t *)data;
            if (se->new_state == KX_STATE_OFF_WRIST_DEEP_SLEEP) {
                msg.type = SYNC_MSG_LIVE_DISCONNECT;
                break;
            } else if (se->new_state == KX_STATE_SLEEP_MONITORING) {
#if CONFIG_KX_WIFI_ENABLE_SYNC && CONFIG_KX_SLEEP_KEEP_MQTT_ALIVE
                msg.type = SYNC_MSG_LIVE_SLEEP_MODE;
#else
                msg.type = SYNC_MSG_LIVE_DISCONNECT;
#endif
                break;
            } else if (se->new_state == KX_STATE_ACTIVE_UI) {
                msg.type = SYNC_MSG_LIVE_CONNECT;
                break;
            } else if (se->new_state == KX_STATE_SYNC_BATCH ||
                       se->new_state == KX_STATE_ALERT_SOS) {
                msg.type = SYNC_MSG_LIVE_STATUS;
                break;
            }
        }
        return;
    default:
        return;
    }
    xQueueSend(s_queue, &msg, pdMS_TO_TICKS(100));
}

static void storage_sync_task(void *arg) {
    (void)arg;
    ESP_LOGI(TAG, "storage_sync_task running on Core %d (Prio %u) | Buffer=%u epochs (256B) | WiFiSync=%s | SleepMQTT=%s",
             xPortGetCoreID(), (unsigned)uxTaskPriorityGet(NULL), (unsigned)KX_EPOCH_RAM_BUF_CAP,
#if CONFIG_KX_WIFI_ENABLE_SYNC
             "REAL_HTTP_MQTT",
#if CONFIG_KX_SLEEP_KEEP_MQTT_ALIVE
             "MAX_MODEM_ALIVE"
#else
             "RADIO_OFF"
#endif
#else
             "OFFLINE_DRYRUN",
             "RADIO_OFF"
#endif
    );

#if CONFIG_KX_WIFI_ENABLE_SYNC
    /* Cold-boot auto-connect into live ACTIVE_UI MQTT after UI/sensors settle (1.5s) */
    if (s_live_boot_tmr == NULL) {
        esp_timer_create_args_t bta = {.callback = live_boot_tmr_cb, .name = "kx_mqtt_boot"};
        if (esp_timer_create(&bta, &s_live_boot_tmr) == ESP_OK) {
            esp_timer_start_once(s_live_boot_tmr, 1500LL * 1000LL);
        }
    }
#endif

    storage_msg_t msg;
    while (1) {
        /* Tickless-Safe: blocks indefinitely until epoch or control message arrives */
        if (xQueueReceive(s_queue, &msg, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        switch (msg.type) {
        case SYNC_MSG_SESSION_START: handle_session_start(&msg.u.start); break;
        case SYNC_MSG_EPOCH_REC:     handle_epoch_record(&msg.u.epoch);  break;
        case SYNC_MSG_SESSION_END:   handle_session_end(&msg.u.end);     break;
        case SYNC_MSG_SYNC_BATCH:    handle_sync_batch();                break;
        case SYNC_MSG_ALERT_PKT:     handle_alert_packet(&msg.u.alert);  break;
        case SYNC_MSG_LIST_FILES:    list_littlefs_sessions();           break;
        case SYNC_MSG_PORTAL_START:    handle_portal_start();              break;
        case SYNC_MSG_PORTAL_STOP:     handle_portal_stop(msg.u.portal_saved); break;
        case SYNC_MSG_LIVE_CONNECT:
#if CONFIG_KX_WIFI_ENABLE_SYNC
            live_mqtt_start_if_active_ui();
#endif
            break;
        case SYNC_MSG_LIVE_SLEEP_MODE:
#if CONFIG_KX_WIFI_ENABLE_SYNC && CONFIG_KX_SLEEP_KEEP_MQTT_ALIVE
            live_mqtt_enter_sleep_mode();
#endif
            break;
        case SYNC_MSG_LIVE_DISCONNECT:
#if CONFIG_KX_WIFI_ENABLE_SYNC
            live_mqtt_stop(true);
#endif
            break;
        case SYNC_MSG_LIVE_STATUS:
#if CONFIG_KX_WIFI_ENABLE_SYNC
            handle_live_status_publish();
#endif
            break;
        case SYNC_MSG_MEASURE_REPLY:
#if CONFIG_KX_WIFI_ENABLE_SYNC
            handle_measure_vitals_reply();
#endif
            break;
        case SYNC_MSG_HR_LOG:
#if CONFIG_KX_WIFI_ENABLE_SYNC
            handle_hr_log_record(&msg.u.hr_log);
#else
            spool_append_hr_log(&msg.u.hr_log);
#endif
            break;
        }
    }
}

esp_err_t kx_storage_sync_init(void) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) return err;

    /* Load persisted Wi-Fi / Backend / MQTT settings from NVS ("kx_net") */
    kx_net_config_init();

    err = mount_littlefs();
    if (err != ESP_OK) return err;

    run_boot_crash_recovery();

    s_queue = xQueueCreate(16, sizeof(storage_msg_t));
    if (s_queue == NULL) return ESP_ERR_NO_MEM;

#if CONFIG_PM_ENABLE
    esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "kx_sync_cpu", &s_pm_cpu_lock);
    esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "kx_sync_nols", &s_pm_nols_lock);
#endif

    kx_pipeline_set_epoch_sink(on_epoch_from_pipeline);

    esp_event_loop_handle_t loop = kx_events_get_loop();
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_SESSION_START, on_kx_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_SESSION_END, on_kx_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_SYNC_REQUEST, on_kx_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_ALERT_TRIGGER, on_kx_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_HR_LOG_READY, on_kx_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_LIST_SESSIONS, on_kx_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_WIFI_PORTAL_START, on_kx_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_WIFI_PORTAL_STOP, on_kx_event, NULL);
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_STATE_CHANGED, on_kx_event, NULL);
    return ESP_OK;
}

esp_err_t kx_storage_sync_start(void) {
    /* Core 0, Priority 4, Stack 8 KB in INTERNAL RAM (required for Flash/LittleFS + HTTP/MQTT) */
    BaseType_t ok = xTaskCreatePinnedToCore(storage_sync_task, "storage_sync_task", 8192, NULL, 4, NULL, 0);
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}
