#include "kx_pipeline.h"

#include <inttypes.h>
#include <stdbool.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "kx_dsp.h"
#include "kx_events.h"
#include "kx_mock_source.h"
#include "kx_protocol.h"
#include "kx_sleep_algo.h"
#include "kx_sys_fsm.h"
#include "kx_time.h"

static const char *TAG = "kx_dsp_task";

#if CONFIG_KX_MOCK_MODE
#define EPOCH_PERIOD_SEC  CONFIG_KX_MOCK_FAST_EPOCH_SEC
#else
#define EPOCH_PERIOD_SEC  30
#endif

#define EPOCH_PERIOD_US      ((int64_t)EPOCH_PERIOD_SEC * 1000000LL)
#define TEMP_TRIG_OFFSET_US  (((int64_t)EPOCH_PERIOD_SEC - 2LL) * 1000000LL)
#define TEMP_READ_OFFSET_US  (((int64_t)EPOCH_PERIOD_SEC - 1LL) * 1000000LL)

static kx_epoch_sink_cb_t s_epoch_sink = NULL;
static kx_dsp_epoch_ctx_t s_dsp_ctx;
static kx_sleep_algo_ctx_t s_algo_ctx;

/* Session state updated via esp_event */
static volatile bool s_in_sleep_session = false;
static volatile uint32_t s_session_start_wall_s = 0;
static volatile int64_t s_session_start_mono_us = 0;
static volatile uint16_t s_epoch_idx = 0;
static volatile bool s_reset_requested = false;

void kx_pipeline_set_epoch_sink(kx_epoch_sink_cb_t sink_cb) {
    s_epoch_sink = sink_cb;
}

static void on_session_event(void *handler_arg, esp_event_base_t base,
                             int32_t id, void *event_data) {
    (void)handler_arg;
    (void)base;
    if (id == KX_EVT_SESSION_START && event_data != NULL) {
        const kx_session_start_evt_t *evt = (const kx_session_start_evt_t *)event_data;
        s_session_start_wall_s = evt->tib_start_ts;
        s_session_start_mono_us = evt->start_mono_us;
        s_epoch_idx = 0;
        s_in_sleep_session = true;
        s_reset_requested = true;
    } else if (id == KX_EVT_SESSION_END) {
        s_in_sleep_session = false;
    }
}

static void log_epoch_record(const kx_epoch_record_t *r, uint16_t idx) {
    char hr_str[16], rmssd_str[16], spo2_str[16], temp_str[16];

    if (r->hr_mean_x10 != KX_INVALID_U16) snprintf(hr_str, sizeof(hr_str), "%.1f", r->hr_mean_x10 / 10.0f);
    else snprintf(hr_str, sizeof(hr_str), "NaN");

    if (r->rmssd_ms_x10 != KX_INVALID_U16) snprintf(rmssd_str, sizeof(rmssd_str), "%.1f", r->rmssd_ms_x10 / 10.0f);
    else snprintf(rmssd_str, sizeof(rmssd_str), "NaN");

    if (r->spo2_mean_x10 != KX_INVALID_U16) snprintf(spo2_str, sizeof(spo2_str), "%.1f%%", r->spo2_mean_x10 / 10.0f);
    else snprintf(spo2_str, sizeof(spo2_str), "NaN");

    if (r->temp_c_x100 != KX_INVALID_I16) snprintf(temp_str, sizeof(temp_str), "%.2fC", r->temp_c_x100 / 100.0f);
    else snprintf(temp_str, sizeof(temp_str), "NaN");

    ESP_LOGI(TAG,
             "EPOCH #%03u | ts=%" PRIu32 " | HR=%s (std=%.1f, ibi=%u, RMSSD=%s) | SpO2=%s | T=%s | "
             "ENMO=%umg MAD=%umg Z=%.1fd | SQI=%u | flags=0x%02X | P(Sleep)=%u/255 [%s]",
             (unsigned)idx, r->epoch_ts, hr_str,
             (r->hr_std_x10 != KX_INVALID_U16) ? (r->hr_std_x10 / 10.0f) : 0.0f,
             (unsigned)r->ibi_count, rmssd_str, spo2_str, temp_str,
             (unsigned)r->acc_enmo_mg, (unsigned)r->acc_mad_mg, r->acc_z_angle_x10 / 10.0f,
             (unsigned)r->ppg_sqi, (unsigned)r->flags, (unsigned)r->edge_sleep_prob,
#if CONFIG_KX_MOCK_MODE
             kx_mock_source_get_phase_name()
#else
             (r->edge_sleep_prob >= 128) ? "SLEEP" : "WAKE"
#endif
    );
}

static void dsp_epoch_task(void *arg) {
    (void)arg;
    ESP_LOGI(TAG, "dsp_epoch_task running on Core %d (Prio %u) | Epoch=%ds | A3_ML=%s",
             xPortGetCoreID(), (unsigned)uxTaskPriorityGet(NULL), EPOCH_PERIOD_SEC,
#if CONFIG_KX_ENABLE_A3_ML
             "ON"
#else
             "OFF"
#endif
    );

    kx_dsp_epoch_init(&s_dsp_ctx);
    kx_sleep_algo_init(&s_algo_ctx);

    QueueHandle_t q = kx_pipeline_get_sensor_queue();
    kx_sensor_batch_t batch;

    int64_t window_start_us = esp_timer_get_time();
    bool temp_trig_sent = false;
    bool temp_read_sent = false;
    int64_t off_wrist_since_us = 0;
    bool off_wrist_notified = false;
    uint8_t crit_spo2_consec = 0;

    while (1) {
        if (xQueueReceive(q, &batch, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        if (s_reset_requested) {
            s_reset_requested = false;
            kx_dsp_epoch_init(&s_dsp_ctx);
            kx_sleep_algo_init(&s_algo_ctx);
            window_start_us = s_session_start_mono_us;
            temp_trig_sent = false;
            temp_read_sent = false;
            crit_spo2_consec = 0;
        }

        bool blanked = kx_buzzer_is_blanked(batch.timestamp_us);

        switch (batch.type) {
        case KX_BATCH_ACC:
            for (uint16_t i = 0; i < batch.count; i++) {
                kx_dsp_feed_acc(&s_dsp_ctx,
                                batch.data.acc[i].ax_g,
                                batch.data.acc[i].ay_g,
                                batch.data.acc[i].az_g,
                                blanked);
            }
            break;

        case KX_BATCH_PPG:
            for (uint16_t i = 0; i < batch.count; i++) {
                kx_dsp_feed_ppg(&s_dsp_ctx,
                                batch.data.ppg[i].red,
                                batch.data.ppg[i].ir,
                                blanked);
            }
            /* Track continuous off-wrist > 60s in ACTIVE_UI */
            if (!s_in_sleep_session && kx_sys_fsm_get_state() == KX_STATE_ACTIVE_UI) {
                if (!kx_dsp_is_wearing(&s_dsp_ctx)) {
                    if (off_wrist_since_us == 0) {
                        off_wrist_since_us = batch.timestamp_us;
                    } else if (!off_wrist_notified &&
                               (batch.timestamp_us - off_wrist_since_us) >= 60000000LL) {
                        off_wrist_notified = true;
                        esp_event_post_to(kx_events_get_loop(), KX_EVENTS,
                                          KX_EVT_OFF_WRIST_DETECTED, NULL, 0, pdMS_TO_TICKS(50));
                    }
                } else {
                    off_wrist_since_us = 0;
                    off_wrist_notified = false;
                }
            }
            break;

        case KX_BATCH_TEMP:
            kx_dsp_feed_temp(&s_dsp_ctx, batch.data.temp_c);
            break;
        }

        /* Thermal Isolation: Trigger TMP117 One-Shot at sec 28, read at sec 29 (before Flash/LCD/Wi-Fi) */
        int64_t now_us = esp_timer_get_time();
        int64_t elapsed_us = now_us - window_start_us;

        if (!temp_trig_sent && elapsed_us >= TEMP_TRIG_OFFSET_US) {
            temp_trig_sent = true;
            kx_pipeline_request_temp_trigger();
        }
        if (!temp_read_sent && elapsed_us >= TEMP_READ_OFFSET_US) {
            temp_read_sent = true;
            kx_pipeline_request_temp_read();
        }

        /* Monotonic epoch cut (strict 30.000.000 us grid in production) */
        if (elapsed_us >= EPOCH_PERIOD_US) {
            uint32_t ep_ts = s_in_sleep_session
                                 ? kx_time_epoch_ts(s_session_start_wall_s, s_epoch_idx)
                                 : kx_time_now_utc();

            kx_epoch_record_t rec;
            kx_dsp_finalize_epoch(&s_dsp_ctx, ep_ts, s_in_sleep_session, &rec);

#if CONFIG_KX_ENABLE_A3_ML
            kx_sleep_algo_predict_epoch(&s_algo_ctx, &rec);
#endif

            /* Clinical anomaly check: SpO2 < 88% when wearing & SQI >= 60 */
            if ((rec.flags & KX_FLAG_WEARING) && (rec.flags & KX_FLAG_SPO2_VALID) &&
                rec.ppg_sqi >= KX_DSP_SQI_VALID_THRESHOLD && rec.spo2_mean_x10 < 880U) {
                crit_spo2_consec++;
                if (crit_spo2_consec >= 1U) {
                    ESP_LOGW(TAG, "CRITICAL SpO2 detected (%.1f%%) -> triggering ALERT_SOS",
                             rec.spo2_mean_x10 / 10.0f);
                    kx_sys_fsm_trigger_sos(KX_ALERT_SPO2_LOW, 2,
                                           rec.hr_mean_x10, rec.spo2_mean_x10, rec.temp_c_x100);
                    crit_spo2_consec = 0;
                }
            } else {
                crit_spo2_consec = 0;
            }

            if (s_in_sleep_session) {
                log_epoch_record(&rec, s_epoch_idx);
                if (s_epoch_sink != NULL) {
                    s_epoch_sink(&rec);
                }
                s_epoch_idx++;
            }

            /* Notify UI / observers of latest vitals */
            esp_event_post_to(kx_events_get_loop(), KX_EVENTS, KX_EVT_EPOCH_READY,
                              &rec, sizeof(rec), 0);

            /* Advance window strictly without cumulative drift */
            window_start_us += EPOCH_PERIOD_US;
            if ((now_us - window_start_us) > EPOCH_PERIOD_US) {
                window_start_us = now_us;
            }
            temp_trig_sent = false;
            temp_read_sent = false;
        }
    }
}

esp_err_t kx_dsp_epoch_task_init(void) {
    esp_event_handler_register_with(kx_events_get_loop(), KX_EVENTS, KX_EVT_SESSION_START,
                                    on_session_event, NULL);
    esp_event_handler_register_with(kx_events_get_loop(), KX_EVENTS, KX_EVT_SESSION_END,
                                    on_session_event, NULL);
    return ESP_OK;
}

esp_err_t kx_dsp_epoch_task_start(void) {
    /* Core 0, Priority 5, Stack 8 KB (with headroom for Phase 2 A3 ML) */
    BaseType_t ok = xTaskCreatePinnedToCore(dsp_epoch_task, "dsp_epoch_task", 8192, NULL, 5, NULL, 0);
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}
