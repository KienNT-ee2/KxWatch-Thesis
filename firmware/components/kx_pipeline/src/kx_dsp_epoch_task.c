#include "kx_pipeline.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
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

#define EPOCH_PERIOD_US        ((int64_t)EPOCH_PERIOD_SEC * 1000000LL)
#define TEMP_TRIG_OFFSET_US    (((int64_t)EPOCH_PERIOD_SEC - 2LL) * 1000000LL)
#define TEMP_READ_OFFSET_US    (((int64_t)EPOCH_PERIOD_SEC - 1LL) * 1000000LL)
#define LIVE_VITALS_PERIOD_US  500000LL  /* Refresh UI vitals snapshot every 0.5s for fast lock feedback */
#define LIVE_LOG_PERIOD_US     2000000LL /* Print live HR/SpO2 console log every 2s in ACTIVE_UI */

static kx_epoch_sink_cb_t s_epoch_sink = NULL;
static kx_dsp_epoch_ctx_t s_dsp_ctx;
static kx_sleep_algo_ctx_t s_algo_ctx;

/* Session state updated via esp_event — protected by spinlock against Prio 6/5 preemption & 64-bit tearing */
static portMUX_TYPE s_sess_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_in_sleep_session = false;
static uint32_t s_session_start_wall_s = 0;
static int64_t s_session_start_mono_us = 0;
static uint16_t s_epoch_idx = 0;
static bool s_reset_requested = false;

/* Thread-safe latest vitals snapshot (published on MQTT status / remote trigger_sos) */
static portMUX_TYPE s_vitals_mux = portMUX_INITIALIZER_UNLOCKED;
static kx_latest_vitals_t s_latest_vitals = {
    .wearing = false,
    .hr_valid = false,
    .spo2_valid = false,
    .temp_valid = false,
    .hr_x10 = KX_INVALID_U16,
    .spo2_x10 = KX_INVALID_U16,
    .temp_c_x100 = KX_INVALID_I16,
};

void kx_pipeline_get_latest_vitals(kx_latest_vitals_t *out) {
    if (out == NULL) return;
    portENTER_CRITICAL(&s_vitals_mux);
    *out = s_latest_vitals;
    portEXIT_CRITICAL(&s_vitals_mux);
}

static void update_vitals_from_live(const kx_dsp_live_vitals_t *v) {
    portENTER_CRITICAL(&s_vitals_mux);
    s_latest_vitals.wearing = v->wearing;
    s_latest_vitals.hr_valid = v->hr_valid;
    s_latest_vitals.spo2_valid = v->spo2_valid;
    s_latest_vitals.hr_x10 = v->hr_valid ? (uint16_t)(v->hr_bpm * 10.0f + 0.5f) : KX_INVALID_U16;
    s_latest_vitals.spo2_x10 = v->spo2_valid ? (uint16_t)(v->spo2_pct * 10.0f + 0.5f) : KX_INVALID_U16;
    s_latest_vitals.sqi = v->sqi;
    portEXIT_CRITICAL(&s_vitals_mux);
}

static void update_vitals_temp(float temp_c) {
    if (temp_c < 15.0f || temp_c > 50.0f) return;
    portENTER_CRITICAL(&s_vitals_mux);
    s_latest_vitals.temp_valid = true;
    s_latest_vitals.temp_c_x100 = (int16_t)(temp_c * 100.0f);
    portEXIT_CRITICAL(&s_vitals_mux);
}

static void update_vitals_from_epoch(const kx_epoch_record_t *rec) {
    portENTER_CRITICAL(&s_vitals_mux);
    s_latest_vitals.wearing = (rec->flags & KX_FLAG_WEARING) != 0;
    if ((rec->flags & KX_FLAG_HR_VALID) && rec->hr_mean_x10 != KX_INVALID_U16) {
        s_latest_vitals.hr_valid = true;
        s_latest_vitals.hr_x10 = rec->hr_mean_x10;
    }
    if ((rec->flags & KX_FLAG_SPO2_VALID) && rec->spo2_mean_x10 != KX_INVALID_U16) {
        s_latest_vitals.spo2_valid = true;
        s_latest_vitals.spo2_x10 = rec->spo2_mean_x10;
    }
    if ((rec->flags & KX_FLAG_TEMP_VALID) && rec->temp_c_x100 != KX_INVALID_I16) {
        s_latest_vitals.temp_valid = true;
        s_latest_vitals.temp_c_x100 = rec->temp_c_x100;
    }
    s_latest_vitals.sqi = rec->ppg_sqi;
    portEXIT_CRITICAL(&s_vitals_mux);
}

void kx_pipeline_set_epoch_sink(kx_epoch_sink_cb_t sink_cb) {
    s_epoch_sink = sink_cb;
}

static void on_session_event(void *handler_arg, esp_event_base_t base,
                             int32_t id, void *event_data) {
    (void)handler_arg;
    (void)base;
    if (id == KX_EVT_SESSION_START && event_data != NULL) {
        const kx_session_start_evt_t *evt = (const kx_session_start_evt_t *)event_data;
        portENTER_CRITICAL(&s_sess_mux);
        s_session_start_wall_s = evt->tib_start_ts;
        s_session_start_mono_us = evt->start_mono_us;
        s_epoch_idx = 0;
        s_in_sleep_session = true;
        s_reset_requested = true;
        portEXIT_CRITICAL(&s_sess_mux);
    } else if (id == KX_EVT_SESSION_END) {
        portENTER_CRITICAL(&s_sess_mux);
        s_in_sleep_session = false;
        portEXIT_CRITICAL(&s_sess_mux);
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
    int64_t last_live_vitals_us = window_start_us;
    int64_t last_live_log_us = window_start_us;
    bool temp_trig_sent = false;
    bool temp_read_sent = false;
    int64_t off_wrist_since_us = 0;
    bool off_wrist_notified = false;
    uint8_t crit_spo2_consec = 0;
    uint8_t crit_hr_consec = 0;
    uint8_t crit_temp_consec = 0;

    while (1) {
        if (xQueueReceive(q, &batch, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        /* Atomic snapshot of session state to prevent pre-sleep ACTIVE_UI data from closing as EPOCH #0 */
        bool do_reset = false;
        bool in_sleep = false;
        uint32_t sess_start_wall = 0;
        int64_t sess_start_mono = 0;
        portENTER_CRITICAL(&s_sess_mux);
        do_reset = s_reset_requested;
        if (do_reset) {
            s_reset_requested = false;
        }
        in_sleep = s_in_sleep_session;
        sess_start_wall = s_session_start_wall_s;
        sess_start_mono = s_session_start_mono_us;
        portEXIT_CRITICAL(&s_sess_mux);

        if (do_reset) {
            kx_dsp_epoch_init(&s_dsp_ctx);
            kx_sleep_algo_init(&s_algo_ctx);
            window_start_us = sess_start_mono;
            temp_trig_sent = false;
            temp_read_sent = false;
            crit_spo2_consec = 0;
            crit_hr_consec = 0;
            crit_temp_consec = 0;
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
            /* Track continuous off-wrist > 60s, refresh UI vitals every 0.5s, log every 2s in ACTIVE_UI */
            if (!in_sleep && kx_sys_fsm_get_state() == KX_STATE_ACTIVE_UI) {
                bool due_vitals = (batch.timestamp_us - last_live_vitals_us) >= LIVE_VITALS_PERIOD_US;
                bool due_log    = (batch.timestamp_us - last_live_log_us) >= LIVE_LOG_PERIOD_US;
                if (due_vitals || due_log) {
                    last_live_vitals_us = batch.timestamp_us;
                    kx_dsp_live_vitals_t v;
                    kx_dsp_get_live_vitals(&s_dsp_ctx, &v);
                    update_vitals_from_live(&v);
                    if (due_log) {
                        last_live_log_us = batch.timestamp_us;
                        char hr_buf[16], spo2_buf[16];
                        if (v.hr_valid) snprintf(hr_buf, sizeof(hr_buf), "%.1f bpm", v.hr_bpm);
                        else snprintf(hr_buf, sizeof(hr_buf), "--");
                        if (v.spo2_valid) snprintf(spo2_buf, sizeof(spo2_buf), "%.1f%%", v.spo2_pct);
                        else snprintf(spo2_buf, sizeof(spo2_buf), "--");
                        const char *contact = v.saturated ? "SATURATED"
                                            : (v.wearing ? (v.hr_valid ? "LOCKED" : "ACQUIRING") : "NO-FINGER");
                        ESP_LOGI(TAG,
                                 "LIVE | HR=%s (IBI=%ums, n=%u, CONF=%.2f, COH=%.2f) | SpO2=%s | PI=%.2f%% | "
                                 "SQI=%u | ACC=%umg%s | IR=%.0f R=%.0f | [%s]",
                                 hr_buf, (unsigned)v.last_ibi_ms, (unsigned)v.valid_ibi_count,
                                 v.acf_corr, v.red_ir_coh,
                                 spo2_buf, v.pi_pct, (unsigned)v.sqi,
                                 (unsigned)v.acc_dyn_mg, v.motion_masked ? "(M)" : "",
                                 v.ir_dc, v.red_dc, contact);
                    }
                }

                if (!kx_dsp_is_wearing_instant(&s_dsp_ctx)) {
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
            update_vitals_temp(batch.data.temp_c);
            break;
        }

        /* Thermal Isolation: Trigger TMP117 One-Shot at sec 28, fallback read at sec 29 if ISR missed */
        int64_t now_us = esp_timer_get_time();
        int64_t elapsed_us = now_us - window_start_us;

        if (!temp_trig_sent && elapsed_us >= TEMP_TRIG_OFFSET_US) {
            temp_trig_sent = true;
            kx_pipeline_request_temp_trigger();
        }
        if (!temp_read_sent && elapsed_us >= TEMP_READ_OFFSET_US) {
            temp_read_sent = true;
            if (!s_dsp_ctx.temp_valid) {
                kx_pipeline_request_temp_read();
            }
        }

        /* Monotonic epoch cut (strict 30.000.000 us grid in production) */
        if (elapsed_us >= EPOCH_PERIOD_US) {
            uint16_t cur_idx = 0;
            bool emit_sleep = false;
            portENTER_CRITICAL(&s_sess_mux);
            /* Only emit sleep epoch if session is still active and no fresh reset superseded us */
            if (in_sleep && s_in_sleep_session && !s_reset_requested) {
                emit_sleep = true;
                cur_idx = s_epoch_idx++;
            }
            portEXIT_CRITICAL(&s_sess_mux);

            uint32_t ep_ts = emit_sleep
                                 ? kx_time_epoch_ts(sess_start_wall, cur_idx)
                                 : kx_time_now_utc();

            kx_epoch_record_t rec;
            kx_dsp_finalize_epoch(&s_dsp_ctx, ep_ts, emit_sleep, &rec);
            update_vitals_from_epoch(&rec);

#if CONFIG_KX_ENABLE_A3_ML
            kx_sleep_algo_predict_epoch(&s_algo_ctx, &rec);
#endif

            /* Dynamic physiological anomaly checks (thresholds configurable via MQTT set_thresholds) */
            kx_alert_thresholds_t th;
            kx_sys_fsm_get_thresholds(&th);

            if ((rec.flags & KX_FLAG_WEARING) && (rec.flags & KX_FLAG_SPO2_VALID) &&
                rec.ppg_sqi >= 70U && rec.spo2_mean_x10 < th.spo2_low_x10) {
                crit_spo2_consec++;
                if (crit_spo2_consec >= 2U) {
                    ESP_LOGW(TAG, "CRITICAL SpO2 detected 2 consecutive epochs (%.1f%% < %.1f%%) -> triggering ALERT_SOS",
                             rec.spo2_mean_x10 / 10.0f, th.spo2_low_x10 / 10.0f);
                    kx_sys_fsm_trigger_sos(KX_ALERT_SPO2_LOW, 2,
                                           rec.hr_mean_x10, rec.spo2_mean_x10, rec.temp_c_x100);
                    crit_spo2_consec = 0;
                }
            } else {
                crit_spo2_consec = 0;
            }

            if ((rec.flags & KX_FLAG_WEARING) && (rec.flags & KX_FLAG_HR_VALID) &&
                rec.ppg_sqi >= KX_DSP_SQI_VALID_THRESHOLD &&
                (rec.hr_mean_x10 > th.hr_high_x10 || rec.hr_mean_x10 < th.hr_low_x10)) {
                crit_hr_consec++;
                if (crit_hr_consec >= 2U) {
                    kx_alert_type_t hr_type = (rec.hr_mean_x10 > th.hr_high_x10)
                                                  ? KX_ALERT_HR_HIGH
                                                  : KX_ALERT_HR_LOW;
                    ESP_LOGW(TAG, "HR threshold breach (%.1f bpm) -> triggering ALERT_SOS",
                             rec.hr_mean_x10 / 10.0f);
                    kx_sys_fsm_trigger_sos(hr_type, 1,
                                           rec.hr_mean_x10, rec.spo2_mean_x10, rec.temp_c_x100);
                    crit_hr_consec = 0;
                }
            } else {
                crit_hr_consec = 0;
            }

            if ((rec.flags & KX_FLAG_WEARING) && (rec.flags & KX_FLAG_TEMP_VALID) &&
                rec.temp_c_x100 > th.temp_high_x100) {
                crit_temp_consec++;
                if (crit_temp_consec >= 2U) {
                    ESP_LOGW(TAG, "Skin temp threshold breach (%.2fC > %.2fC) -> triggering ALERT_SOS",
                             rec.temp_c_x100 / 100.0f, th.temp_high_x100 / 100.0f);
                    kx_sys_fsm_trigger_sos(KX_ALERT_TEMP_HIGH, 1,
                                           rec.hr_mean_x10, rec.spo2_mean_x10, rec.temp_c_x100);
                    crit_temp_consec = 0;
                }
            } else {
                crit_temp_consec = 0;
            }

            if (emit_sleep) {
                log_epoch_record(&rec, cur_idx);
                if (s_epoch_sink != NULL) {
                    s_epoch_sink(&rec);
                }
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
