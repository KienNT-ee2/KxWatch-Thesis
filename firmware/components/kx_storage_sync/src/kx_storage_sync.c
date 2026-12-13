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
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "kx_board.h"
#include "kx_events.h"
#include "kx_pipeline.h"
#include "kx_protocol.h"
#include "kx_sleep_algo.h"
#include "kx_time.h"
#include "mqtt_client.h"
#include "nvs_flash.h"

static const char *TAG = "kx_storage";

#define KX_FS_MOUNT_PATH        "/littlefs"
#define KX_FS_PARTITION_LABEL   "littlefs"
#define KX_EPOCH_RAM_BUF_CAP    8U /* 8 epochs * 32B = 256B = 4 minutes per flash append */

/* Wi-Fi Fast-Reconnect cache surviving Deep Sleep (RTC Slow Memory) */
static RTC_DATA_ATTR bool    s_wifi_cache_valid = false;
static RTC_DATA_ATTR uint8_t s_wifi_cached_bssid[6] = {0};
static RTC_DATA_ATTR uint8_t s_wifi_cached_channel = 0;

typedef enum {
    SYNC_MSG_SESSION_START = 0,
    SYNC_MSG_EPOCH_REC,
    SYNC_MSG_SESSION_END,
    SYNC_MSG_SYNC_BATCH,
    SYNC_MSG_ALERT_PKT,
    SYNC_MSG_LIST_FILES,
} storage_msg_type_t;

typedef struct {
    storage_msg_type_t type;
    union {
        kx_session_start_evt_t start;
        kx_epoch_record_t      epoch;
        kx_session_end_evt_t   end;
        kx_alert_packet_t      alert;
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
        if (strncmp(ent->d_name, "sess_", 5) != 0) continue;
        size_t len = strlen(ent->d_name);
        if (len < 9 || strcmp(ent->d_name + len - 4, ".kxb") != 0) continue;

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
    build_session_path(evt->session_id, s_active_path, sizeof(s_active_path));
    kx_session_header_init(&s_active_hdr,
                           kx_board_get_device_id(),
                           evt->session_id,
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
        if (strncmp(ent->d_name, "sess_", 5) != 0) continue;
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
        ESP_LOGI(TAG, "  (empty — press 's' to start/stop a mock sleep session)");
    }
}

/* ============================================================================
 * Wi-Fi Fast-Reconnect & HTTP Binary Sync (with Offline Mock Dry-Run)
 * ============================================================================ */
#if CONFIG_KX_WIFI_ENABLE_SYNC
static EventGroupHandle_t s_wifi_eg = NULL;
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1
static bool s_wifi_inited = false;
static char s_http_resp[256];
static int  s_http_resp_len = 0;

static void wifi_evt_handler(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupSetBits(s_wifi_eg, WIFI_FAIL_BIT);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            memcpy(s_wifi_cached_bssid, ap.bssid, 6);
            s_wifi_cached_channel = ap.primary;
            s_wifi_cache_valid = true;
        }
        xEventGroupSetBits(s_wifi_eg, WIFI_CONNECTED_BIT);
    }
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

static bool wifi_fast_connect(void) {
    if (!s_wifi_inited) {
        esp_netif_init();
        esp_event_loop_create_default();
        esp_netif_create_default_wifi_sta();
        wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
        esp_wifi_init(&cfg);
        s_wifi_eg = xEventGroupCreate();
        esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_evt_handler, NULL);
        esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_evt_handler, NULL);
        s_wifi_inited = true;
    }

    wifi_config_t wcfg = {0};
    strncpy((char *)wcfg.sta.ssid, CONFIG_KX_WIFI_SSID, sizeof(wcfg.sta.ssid) - 1);
    strncpy((char *)wcfg.sta.password, CONFIG_KX_WIFI_PASSWORD, sizeof(wcfg.sta.password) - 1);
    if (s_wifi_cache_valid) {
        memcpy(wcfg.sta.bssid, s_wifi_cached_bssid, 6);
        wcfg.sta.bssid_set = true;
        wcfg.sta.channel = s_wifi_cached_channel;
        ESP_LOGI(TAG, "Wi-Fi Fast-Reconnect using cached BSSID ch=%u", s_wifi_cached_channel);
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
    s_wifi_cache_valid = false;
    esp_wifi_stop();
    return false;
}
#endif

static void handle_sync_batch(void) {
    acquire_flash_wifi_locks();

    kx_sync_done_evt_t done = {
        .success = false,
        .session_id = s_active_hdr.session_id,
        .accepted_epochs = 0,
        .server_utc = 0,
    };

    if (s_active_path[0] == '\0') {
        release_flash_wifi_locks();
        esp_event_post_to(kx_events_get_loop(), KX_EVENTS, KX_EVT_SYNC_DONE,
                          &done, sizeof(done), pdMS_TO_TICKS(100));
        return;
    }

    kx_session_header_t hdr;
    uint16_t valid_epochs = 0, crc_errs = 0;
    bool file_ok = verify_kxb_file(s_active_path, &hdr, &valid_epochs, &crc_errs);
    uint32_t dev_now_utc = kx_time_now_utc();
    struct stat st = {0};
    stat(s_active_path, &st);

    ESP_LOGI(TAG, "SYNC_BATCH | File=%s (%ld B) | Epochs=%u | CRC_Err=%u | X-Device-Now-UTC=%" PRIu32,
             s_active_path, (long)st.st_size, (unsigned)valid_epochs, (unsigned)crc_errs, dev_now_utc);

#if CONFIG_KX_WIFI_ENABLE_SYNC
    if (file_ok && wifi_fast_connect()) {
        uint8_t *payload = (uint8_t *)heap_caps_malloc(st.st_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!payload) payload = (uint8_t *)malloc(st.st_size);
        FILE *f = fopen(s_active_path, "rb");
        if (payload && f && fread(payload, 1, st.st_size, f) == (size_t)st.st_size) {
            char hdr_dev[16], hdr_sess[16], hdr_utc[16];
            snprintf(hdr_dev, sizeof(hdr_dev), "%08" PRIX32, hdr.device_id);
            snprintf(hdr_sess, sizeof(hdr_sess), "%" PRIu32, hdr.session_id);
            snprintf(hdr_utc, sizeof(hdr_utc), "%" PRIu32, dev_now_utc);

            s_http_resp_len = 0;
            s_http_resp[0] = '\0';
            esp_http_client_config_t hcfg = {
                .url = CONFIG_KX_BACKEND_SYNC_URL,
                .method = HTTP_METHOD_POST,
                .timeout_ms = 8000,
                .event_handler = http_evt_handler,
            };
            esp_http_client_handle_t client = esp_http_client_init(&hcfg);
            esp_http_client_set_header(client, "Content-Type", "application/octet-stream");
            esp_http_client_set_header(client, "X-Device-ID", hdr_dev);
            esp_http_client_set_header(client, "X-Session-ID", hdr_sess);
            esp_http_client_set_header(client, "X-Device-Now-UTC", hdr_utc);
            esp_http_client_set_post_field(client, (const char *)payload, st.st_size);

            if (esp_http_client_perform(client) == ESP_OK &&
                esp_http_client_get_status_code(client) == 200) {
                cJSON *root = cJSON_Parse(s_http_resp);
                if (root) {
                    cJSON *acc = cJSON_GetObjectItem(root, "accepted_epochs");
                    cJSON *sutc = cJSON_GetObjectItem(root, "server_utc");
                    if (cJSON_IsNumber(acc) && acc->valueint == hdr.epoch_count) {
                        done.success = true;
                        done.accepted_epochs = (uint16_t)acc->valueint;
                    }
                    if (cJSON_IsNumber(sutc)) {
                        done.server_utc = (uint32_t)sutc->valuedouble;
                    }
                    cJSON_Delete(root);
                }
            }
            esp_http_client_cleanup(client);
        }
        if (f) fclose(f);
        if (payload) free(payload);
        esp_wifi_stop();
    }
#else
    /* Offline Mock Dry-Run: verify binary file + simulate Backend JSON ACK with server_utc */
    if (file_ok) {
        done.success = true;
        done.accepted_epochs = valid_epochs;
        done.server_utc = kx_time_is_synced() ? dev_now_utc : 1795850412UL;
        ESP_LOGI(TAG,
                 "[MOCK SYNC ACK] POST %s | X-Device-ID=%08" PRIX32 " | X-Session-ID=%" PRIu32
                 " | X-Device-Now-UTC=%" PRIu32 " -> {\"status\":\"ok\",\"accepted_epochs\":%u,\"crc_errors\":0,\"server_utc\":%" PRIu32 "}",
                 CONFIG_KX_BACKEND_SYNC_URL, hdr.device_id, hdr.session_id,
                 dev_now_utc, (unsigned)done.accepted_epochs, done.server_utc);
    }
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
    case KX_EVT_LIST_SESSIONS:
        msg.type = SYNC_MSG_LIST_FILES;
        break;
    default:
        return;
    }
    xQueueSend(s_queue, &msg, pdMS_TO_TICKS(100));
}

static void storage_sync_task(void *arg) {
    (void)arg;
    ESP_LOGI(TAG, "storage_sync_task running on Core %d (Prio %u) | Buffer=%u epochs (256B)",
             xPortGetCoreID(), (unsigned)uxTaskPriorityGet(NULL), (unsigned)KX_EPOCH_RAM_BUF_CAP);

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
    esp_event_handler_register_with(loop, KX_EVENTS, KX_EVT_LIST_SESSIONS, on_kx_event, NULL);
    return ESP_OK;
}

esp_err_t kx_storage_sync_start(void) {
    /* Core 0, Priority 4, Stack 6 KB in INTERNAL RAM (required for Flash/LittleFS!) */
    BaseType_t ok = xTaskCreatePinnedToCore(storage_sync_task, "storage_sync_task", 6144, NULL, 4, NULL, 0);
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}
