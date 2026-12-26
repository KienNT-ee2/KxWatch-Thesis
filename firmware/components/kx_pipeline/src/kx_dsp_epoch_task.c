#include "kx_pipeline.h"

#include <inttypes.h>
#include <stdatomic.h>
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
#define HR_LIVE_LOG_PERIOD_US  60000000LL /* Record & push 1-minute HR log while in Tab 2 Live HR mode */
#define SPO2_SPOT_TARGET_MS    15000U    /* 15 seconds of clean still measurement per on-demand SpO2 check */
#define SPO2_SPOT_TIMEOUT_MS   30000U    /* 30 seconds max wall timeout if user moves continuously */
#define SPO2_SPOT_MAX_SAMPLES  40U

static kx_epoch_sink_cb_t s_epoch_sink = NULL;
static kx_dsp_epoch_ctx_t s_dsp_ctx;
static kx_sleep_algo_ctx_t s_algo_ctx;
static _Atomic bool s_spo2_spot_start_req = false;
static _Atomic bool s_spo2_spot_cancel_req = false;
static _Atomic bool s_raw_ppg_dump_active = false;
static _Atomic int64_t s_raw_ppg_dump_t0_us = 0;

static void on_raw_ppg_dump_ctrl(void *handler_arg, esp_event_base_t base,
                                 int32_t id, void *event_data) {
    (void)handler_arg;
    (void)base;
    (void)id;
    uint8_t mode = (event_data != NULL) ? (*(const uint8_t *)event_data) : 2U;
    bool cur = atomic_load(&s_raw_ppg_dump_active);
    bool next = (mode == 0U) ? false : ((mode == 1U) ? true : !cur);
    if (next == cur) return;
    if (next) {
        atomic_store(&s_raw_ppg_dump_t0_us, esp_timer_get_time());
        printf("PPG_HDR,t_ms,red,ir,ax,ay,az,led_r,led_ir,alc,opt,hr_dsp,sqi,coh\n");
        atomic_store(&s_raw_ppg_dump_active, true);
    } else {
        atomic_store(&s_raw_ppg_dump_active, false);
        printf("# PPG_END\n");
    }
}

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

void kx_pipeline_start_spo2_spot(void) {
    portENTER_CRITICAL(&s_vitals_mux);
    s_latest_vitals.spo2_spot_state = KX_SPO2_SPOT_MEASURING;
    s_latest_vitals.spo2_spot_progress_pct = 0;
    s_latest_vitals.spo2_spot_rem_sec = (uint8_t)(SPO2_SPOT_TARGET_MS / 1000U);
    s_latest_vitals.spo2_spot_samples = 0;
    portEXIT_CRITICAL(&s_vitals_mux);

    atomic_store(&s_spo2_spot_cancel_req, false);
    atomic_store(&s_spo2_spot_start_req, true);
    kx_pipeline_set_meas_mode(KX_MEAS_MODE_SPO2);
}

void kx_pipeline_cancel_spo2_spot(void) {
    atomic_store(&s_spo2_spot_start_req, false);
    atomic_store(&s_spo2_spot_cancel_req, true);
    portENTER_CRITICAL(&s_vitals_mux);
    if (s_latest_vitals.spo2_spot_state == KX_SPO2_SPOT_MEASURING ||
        s_latest_vitals.spo2_spot_state == KX_SPO2_SPOT_HOLD_STILL) {
        s_latest_vitals.spo2_spot_state = KX_SPO2_SPOT_IDLE;
        s_latest_vitals.spo2_spot_progress_pct = 0;
        s_latest_vitals.spo2_spot_rem_sec = 0;
    }
    portEXIT_CRITICAL(&s_vitals_mux);
    if (kx_pipeline_get_meas_mode() == KX_MEAS_MODE_SPO2) {
        kx_pipeline_set_meas_mode(KX_MEAS_MODE_NORMAL);
    }
}

static float compute_median_float(float *arr, uint8_t n) {
    if (n == 0U) return 0.0f;
    for (uint8_t i = 1U; i < n; i++) {
        float key = arr[i];
        int j = (int)i - 1;
        while (j >= 0 && arr[j] > key) {
            arr[j + 1] = arr[j];
            j--;
        }
        arr[j + 1] = key;
    }
    if ((n & 1U) != 0U) {
        return arr[n / 2U];
    }
    return 0.5f * (arr[(n / 2U) - 1U] + arr[n / 2U]);
}

typedef struct {
    bool     active;
    int64_t  win_start_us;
    float    clean_sum;
    float    clean_min;
    float    clean_max;
    uint32_t clean_sqi_sum;
    uint16_t clean_cnt;
    float    all_sum;
    float    all_min;
    float    all_max;
    uint32_t all_sqi_sum;
    uint16_t all_cnt;
} hr_live_log_accum_t;

static void hr_live_log_clear_samples(hr_live_log_accum_t *a) {
    a->clean_sum = 0.0f;
    a->clean_min = 999.0f;
    a->clean_max = 0.0f;
    a->clean_sqi_sum = 0U;
    a->clean_cnt = 0U;
    a->all_sum = 0.0f;
    a->all_min = 999.0f;
    a->all_max = 0.0f;
    a->all_sqi_sum = 0U;
    a->all_cnt = 0U;
}

static void hr_live_log_feed(hr_live_log_accum_t *a, const kx_dsp_live_vitals_t *v) {
    if (!a->active || v == NULL) return;
    if (!v->wearing || !v->hr_valid || v->saturated) return;
    if (v->hr_bpm < 30.0f || v->hr_bpm > 240.0f) return;

    a->all_sum += v->hr_bpm;
    if (v->hr_bpm < a->all_min) a->all_min = v->hr_bpm;
    if (v->hr_bpm > a->all_max) a->all_max = v->hr_bpm;
    a->all_sqi_sum += v->sqi;
    a->all_cnt++;

    if (v->acc_dyn_mg < 140U && !v->optical_unstable && v->sqi >= 40U) {
        a->clean_sum += v->hr_bpm;
        if (v->hr_bpm < a->clean_min) a->clean_min = v->hr_bpm;
        if (v->hr_bpm > a->clean_max) a->clean_max = v->hr_bpm;
        a->clean_sqi_sum += v->sqi;
        a->clean_cnt++;
    }
}

static void hr_live_log_emit_and_reset(hr_live_log_accum_t *a) {
    bool use_clean = (a->clean_cnt > 0U);
    uint16_t cnt = use_clean ? a->clean_cnt : a->all_cnt;
    if (cnt > 0U) {
        float mean_hr = (use_clean ? a->clean_sum : a->all_sum) / (float)cnt;
        float min_hr  = use_clean ? a->clean_min : a->all_min;
        float max_hr  = use_clean ? a->clean_max : a->all_max;
        uint32_t sqi_sum = use_clean ? a->clean_sqi_sum : a->all_sqi_sum;
        uint8_t sqi_avg = (uint8_t)(sqi_sum / cnt);
        bool synced = kx_time_is_synced();

        kx_hr_log_record_t rec = {
            .recorded_at_utc = kx_time_now_utc(),
            .hr_bpm_x10 = (uint16_t)(mean_hr * 10.0f + 0.5f),
            .hr_min_x10 = (uint16_t)(min_hr * 10.0f + 0.5f),
            .hr_max_x10 = (uint16_t)(max_hr * 10.0f + 0.5f),
            .sample_count = cnt,
            .sqi_avg = sqi_avg,
            .flags = (uint8_t)(KX_HR_LOG_FLAG_WEARING | (synced ? KX_HR_LOG_FLAG_TIME_SYNCED : 0U)),
            .reserved = 0U,
        };

        ESP_LOGI(TAG,
                 "HR_LOG_1M | ts=%" PRIu32 " | HR=%.1f bpm (min=%.1f, max=%.1f, n=%u, SQI=%u, synced=%d)",
                 rec.recorded_at_utc,
                 rec.hr_bpm_x10 / 10.0f,
                 rec.hr_min_x10 / 10.0f,
                 rec.hr_max_x10 / 10.0f,
                 (unsigned)rec.sample_count,
                 (unsigned)rec.sqi_avg,
                 synced ? 1 : 0);

        esp_event_post_to(kx_events_get_loop(), KX_EVENTS, KX_EVT_HR_LOG_READY,
                          &rec, sizeof(rec), pdMS_TO_TICKS(50));
    } else {
        ESP_LOGD(TAG, "HR_LOG_1M | skipped (no valid HR samples in 60s window)");
    }
    hr_live_log_clear_samples(a);
}

static void update_vitals_from_live(const kx_dsp_live_vitals_t *v) {
    portENTER_CRITICAL(&s_vitals_mux);
    s_latest_vitals.wearing = v->wearing;
    s_latest_vitals.hr_valid = v->hr_valid;
    s_latest_vitals.saturated = v->saturated;
    s_latest_vitals.motion_masked = v->motion_masked;
    s_latest_vitals.hr_x10 = v->hr_valid ? (uint16_t)(v->hr_bpm * 10.0f + 0.5f) : KX_INVALID_U16;
    /* Hide skin temperature immediately when watch is off-wrist (no copper pad contact) */
    if (!v->wearing) {
        s_latest_vitals.temp_valid = false;
        s_latest_vitals.temp_c_x100 = KX_INVALID_I16;
    }
    /* NOTE: SpO2 is strictly on-demand in ACTIVE_UI (updated ONLY when a Tab 2 spot-check completes) */
    s_latest_vitals.acc_dyn_mg = v->acc_dyn_mg;
    float pi_c = (v->pi_pct < 0.0f) ? 0.0f : ((v->pi_pct > 99.99f) ? 99.99f : v->pi_pct);
    s_latest_vitals.pi_x100 = (uint16_t)(pi_c * 100.0f + 0.5f);
    if (v->last_r_val > 0.0f) {
        float r_c = (v->last_r_val > 9.999f) ? 9.999f : v->last_r_val;
        s_latest_vitals.r_x1000 = (uint16_t)(r_c * 1000.0f + 0.5f);
    }
    float coh_c = (v->red_ir_coh < 0.0f) ? 0.0f : ((v->red_ir_coh > 1.0f) ? 1.0f : v->red_ir_coh);
    s_latest_vitals.coh_pct = (uint8_t)(coh_c * 100.0f + 0.5f);
    s_latest_vitals.sqi = v->sqi;
    portEXIT_CRITICAL(&s_vitals_mux);
}

static void update_vitals_temp(float temp_c) {
    if (temp_c < 15.0f || temp_c > 50.0f) return;
    portENTER_CRITICAL(&s_vitals_mux);
    if (s_latest_vitals.wearing) {
        s_latest_vitals.temp_valid = true;
        s_latest_vitals.temp_c_x100 = (int16_t)(temp_c * 100.0f + 0.5f);
    } else {
        s_latest_vitals.temp_valid = false;
        s_latest_vitals.temp_c_x100 = KX_INVALID_I16;
    }
    portEXIT_CRITICAL(&s_vitals_mux);
}

static void update_vitals_from_epoch(const kx_epoch_record_t *rec, bool emit_sleep) {
    portENTER_CRITICAL(&s_vitals_mux);
    bool wearing = (rec->flags & KX_FLAG_WEARING) != 0;
    s_latest_vitals.wearing = wearing;
    if ((rec->flags & KX_FLAG_HR_VALID) && rec->hr_mean_x10 != KX_INVALID_U16) {
        s_latest_vitals.hr_valid = true;
        s_latest_vitals.hr_x10 = rec->hr_mean_x10;
    }
    /* Update SpO2 from 30s epoch ONLY during overnight SLEEP_MONITORING (not continuous in ACTIVE_UI) */
    if (emit_sleep && (rec->flags & KX_FLAG_SPO2_VALID) && rec->spo2_mean_x10 != KX_INVALID_U16) {
        s_latest_vitals.spo2_valid = true;
        s_latest_vitals.spo2_x10 = rec->spo2_mean_x10;
    }
    if (wearing && (rec->flags & KX_FLAG_TEMP_VALID) && rec->temp_c_x100 != KX_INVALID_I16) {
        s_latest_vitals.temp_valid = true;
        s_latest_vitals.temp_c_x100 = rec->temp_c_x100;
    } else if (!wearing) {
        s_latest_vitals.temp_valid = false;
        s_latest_vitals.temp_c_x100 = KX_INVALID_I16;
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
    kx_meas_mode_t prev_meas_mode = KX_MEAS_MODE_NORMAL;

    /* On-Demand 15s SpO2 Spot-Check state (owned by dsp_epoch_task) */
    bool spot_active = false;
    uint32_t spot_clean_ms = 0;
    uint32_t spot_total_ms = 0;
    uint8_t spot_sample_cnt = 0;
    float spot_spo2_buf[SPO2_SPOT_MAX_SAMPLES];
    float spot_r_buf[SPO2_SPOT_MAX_SAMPLES];

    /* 1-Minute Live HR Logger state (runs ONLY in Tab 2 Dedicated HR mode) */
    hr_live_log_accum_t hr_log = {0};
    hr_live_log_clear_samples(&hr_log);

    /* Fast On-Wrist TMP117 burst state (triggers immediate reading when watch is put on in ACTIVE_UI) */
    bool prev_wearing_active = false;
    int64_t quick_temp_read_at_us = 0;
    int64_t quick_temp_next_trig_us = 0;
    uint8_t quick_temp_rem = 0;
    int64_t last_temp_live_log_us = 0;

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
            spot_active = false;
            hr_log.active = false;
            hr_live_log_clear_samples(&hr_log);
        }

        if (atomic_exchange(&s_spo2_spot_cancel_req, false)) {
            spot_active = false;
        }
        if (atomic_exchange(&s_spo2_spot_start_req, false) && !in_sleep) {
            kx_dsp_reset_live_spo2(&s_dsp_ctx);
            spot_active = true;
            spot_clean_ms = 0;
            spot_total_ms = 0;
            spot_sample_cnt = 0;
            ESP_LOGI(TAG, "SPO2_SPOT START | Measuring for %us (hold wrist still)...",
                     (unsigned)(SPO2_SPOT_TARGET_MS / 1000U));
        }

        kx_meas_mode_t cur_meas_mode = in_sleep ? KX_MEAS_MODE_NORMAL : kx_pipeline_get_meas_mode();
        if (cur_meas_mode != prev_meas_mode) {
            if (cur_meas_mode == KX_MEAS_MODE_TEMP) {
                off_wrist_since_us = 0;
                off_wrist_notified = false;
            }
            if (cur_meas_mode == KX_MEAS_MODE_HR && !in_sleep) {
                hr_log.active = true;
                hr_log.win_start_us = esp_timer_get_time();
                hr_live_log_clear_samples(&hr_log);
                ESP_LOGI(TAG, "HR_LOG_1M START | Recording 1-minute heart rate logs (Tab 2 Live HR)");
            } else if (hr_log.active) {
                hr_log.active = false;
                hr_live_log_clear_samples(&hr_log);
                ESP_LOGI(TAG, "HR_LOG_1M STOP | Exited Tab 2 Live HR mode");
            }
            prev_meas_mode = cur_meas_mode;
        }

        bool blanked = kx_buzzer_is_blanked(batch.timestamp_us);
        static kx_acc_sample_t s_last_raw_acc = {0.0f, 0.0f, 1.0f};

        switch (batch.type) {
        case KX_BATCH_ACC:
            for (uint16_t i = 0; i < batch.count; i++) {
                kx_dsp_feed_acc(&s_dsp_ctx,
                                batch.data.acc[i].ax_g,
                                batch.data.acc[i].ay_g,
                                batch.data.acc[i].az_g,
                                blanked);
            }
            if (batch.count > 0U) {
                s_last_raw_acc = batch.data.acc[batch.count - 1U];
            }
            break;

        case KX_BATCH_PPG: {
            bool alc_ovf = ((batch.flags & KX_BATCH_FLAG_ALC_OVF) != 0U);
            if (alc_ovf) {
                kx_dsp_flag_ambient_ovf(&s_dsp_ctx);
            }
            bool dump_raw = atomic_load(&s_raw_ppg_dump_active);
            int64_t batch_rel_ms = 0;
            uint8_t led_r = 0U, led_i = 0U;
            if (dump_raw) {
                batch_rel_ms = (batch.timestamp_us - atomic_load(&s_raw_ppg_dump_t0_us)) / 1000LL;
                if (batch_rel_ms < 0) batch_rel_ms = 0;
                kx_pipeline_get_led_pa(&led_r, &led_i);
            }
            for (uint16_t i = 0; i < batch.count; i++) {
                kx_dsp_feed_ppg(&s_dsp_ctx,
                                batch.data.ppg[i].red,
                                batch.data.ppg[i].ir,
                                blanked);
                if (dump_raw) {
                    kx_dsp_live_vitals_t v_raw;
                    kx_dsp_get_live_vitals(&s_dsp_ctx, &v_raw);
                    int64_t sample_ms = batch_rel_ms - (int64_t)(batch.count - 1U - i) * 20LL;
                    if (sample_ms < 0) sample_ms = 0;
                    printf("PPG_RAW,%" PRId64 ",%" PRIu32 ",%" PRIu32 ",%.3f,%.3f,%.3f,%u,%u,%d,%d,%.1f,%u,%.2f\n",
                           sample_ms,
                           batch.data.ppg[i].red, batch.data.ppg[i].ir,
                           s_last_raw_acc.ax_g, s_last_raw_acc.ay_g, s_last_raw_acc.az_g,
                           (unsigned)led_r, (unsigned)led_i,
                           alc_ovf ? 1 : 0, v_raw.optical_unstable ? 1 : 0,
                           v_raw.hr_valid ? v_raw.hr_bpm : 0.0f,
                           (unsigned)v_raw.sqi, v_raw.red_ir_coh);
                }
            }
            /* Track continuous off-wrist > 60s, refresh UI vitals every 0.5s, log every 2s in ACTIVE_UI */
            if (!in_sleep && kx_sys_fsm_get_state() == KX_STATE_ACTIVE_UI) {
                bool due_vitals = (batch.timestamp_us - last_live_vitals_us) >= LIVE_VITALS_PERIOD_US;
                bool due_log    = (batch.timestamp_us - last_live_log_us) >= LIVE_LOG_PERIOD_US;
                if (due_vitals || due_log) {
                    int64_t dt_ms_i64 = (batch.timestamp_us - last_live_vitals_us) / 1000LL;
                    uint32_t dt_ms = (dt_ms_i64 > 0 && dt_ms_i64 < 3000) ? (uint32_t)dt_ms_i64 : 500U;
                    last_live_vitals_us = batch.timestamp_us;
                    kx_dsp_live_vitals_t v;
                    kx_dsp_get_live_vitals(&s_dsp_ctx, &v);
                    update_vitals_from_live(&v);
                    if (!v.wearing) {
                        s_dsp_ctx.temp_valid = false;
                    }
                    if (cur_meas_mode == KX_MEAS_MODE_NORMAL) {
                        if (v.wearing && !prev_wearing_active) {
                            /* Just put on wrist -> trigger immediate TMP117 One-Shot (~125ms) + 3 fast follow-ups */
                            kx_pipeline_request_temp_trigger();
                            quick_temp_read_at_us = batch.timestamp_us + 160000LL;
                            quick_temp_rem = 3U;
                            quick_temp_next_trig_us = batch.timestamp_us + 2000000LL;
                            ESP_LOGI(TAG, "ON-WRIST detected -> triggering immediate TMP117 reading");
                        } else if (!v.wearing && prev_wearing_active) {
                            quick_temp_read_at_us = 0;
                            quick_temp_next_trig_us = 0;
                            quick_temp_rem = 0U;
                            ESP_LOGI(TAG, "OFF-WRIST detected -> hiding skin temperature");
                        }
                        prev_wearing_active = v.wearing;
                    }
                    if (hr_log.active && cur_meas_mode == KX_MEAS_MODE_HR) {
                        hr_live_log_feed(&hr_log, &v);
                    }

                    /* On-Demand 15s SpO2 Spot-Check Engine (runs ONLY when user taps Tab 2 -> Blood Oxygen) */
                    if (spot_active) {
                        spot_total_ms += dt_ms;
                        bool still_ok = v.wearing && !v.saturated && !v.optical_unstable && (v.acc_dyn_mg < 40U);
                        kx_spo2_spot_state_t next_st = KX_SPO2_SPOT_MEASURING;

                        if (still_ok) {
                            spot_clean_ms += dt_ms;
                            if (v.spo2_valid && v.last_r_val > 0.0f && v.red_ir_coh >= 0.55f &&
                                spot_sample_cnt < SPO2_SPOT_MAX_SAMPLES) {
                                spot_spo2_buf[spot_sample_cnt] = v.spo2_pct;
                                spot_r_buf[spot_sample_cnt] = v.last_r_val;
                                spot_sample_cnt++;
                            }
                        } else {
                            next_st = KX_SPO2_SPOT_HOLD_STILL;
                        }

                        uint32_t pct = (spot_clean_ms * 100U) / SPO2_SPOT_TARGET_MS;
                        if (pct > 100U) pct = 100U;
                        uint32_t rem_ms = (spot_clean_ms < SPO2_SPOT_TARGET_MS)
                                              ? (SPO2_SPOT_TARGET_MS - spot_clean_ms)
                                              : 0U;
                        uint8_t rem_s = (uint8_t)((rem_ms + 999U) / 1000U);

                        if (spot_clean_ms >= SPO2_SPOT_TARGET_MS || spot_total_ms >= SPO2_SPOT_TIMEOUT_MS) {
                            spot_active = false;
                            if (spot_sample_cnt >= 2U) {
                                float final_spo2 = compute_median_float(spot_spo2_buf, spot_sample_cnt);
                                float final_r = compute_median_float(spot_r_buf, spot_sample_cnt);
                                portENTER_CRITICAL(&s_vitals_mux);
                                s_latest_vitals.spo2_valid = true;
                                s_latest_vitals.spo2_x10 = (uint16_t)(final_spo2 * 10.0f + 0.5f);
                                s_latest_vitals.r_x1000 = (uint16_t)(final_r * 1000.0f + 0.5f);
                                s_latest_vitals.spo2_spot_state = KX_SPO2_SPOT_DONE;
                                s_latest_vitals.spo2_spot_progress_pct = 100U;
                                s_latest_vitals.spo2_spot_rem_sec = 0U;
                                s_latest_vitals.spo2_spot_samples = spot_sample_cnt;
                                portEXIT_CRITICAL(&s_vitals_mux);
                                ESP_LOGI(TAG, "SPO2_SPOT DONE | Final SpO2=%.1f%% (median of %u samples, R=%.3f)",
                                         final_spo2, (unsigned)spot_sample_cnt, final_r);
                            } else {
                                portENTER_CRITICAL(&s_vitals_mux);
                                s_latest_vitals.spo2_spot_state = KX_SPO2_SPOT_FAILED;
                                s_latest_vitals.spo2_spot_progress_pct = 0U;
                                s_latest_vitals.spo2_spot_rem_sec = 0U;
                                s_latest_vitals.spo2_spot_samples = spot_sample_cnt;
                                portEXIT_CRITICAL(&s_vitals_mux);
                                ESP_LOGW(TAG, "SPO2_SPOT FAILED | Only %u clean samples in %.1fs (tighten strap / hold still)",
                                         (unsigned)spot_sample_cnt, spot_total_ms / 1000.0f);
                            }
                            /* Measurement complete -> drop out of high-LED SpO2 mode back to normal */
                            kx_pipeline_set_meas_mode(KX_MEAS_MODE_NORMAL);
                        } else {
                            portENTER_CRITICAL(&s_vitals_mux);
                            s_latest_vitals.spo2_spot_state = next_st;
                            s_latest_vitals.spo2_spot_progress_pct = (uint8_t)pct;
                            s_latest_vitals.spo2_spot_rem_sec = rem_s;
                            s_latest_vitals.spo2_spot_samples = spot_sample_cnt;
                            portEXIT_CRITICAL(&s_vitals_mux);
                        }
                    }

                    if (due_log) {
                        last_live_log_us = batch.timestamp_us;
                        char hr_buf[16], spo2_buf[16];
                        if (v.hr_valid) snprintf(hr_buf, sizeof(hr_buf), "%.1f bpm", v.hr_bpm);
                        else snprintf(hr_buf, sizeof(hr_buf), "--");
                        if (spot_active) {
                            snprintf(spo2_buf, sizeof(spo2_buf), "SPOT(%u)", (unsigned)spot_sample_cnt);
                        } else {
                            kx_latest_vitals_t lv_snap;
                            kx_pipeline_get_latest_vitals(&lv_snap);
                            if (lv_snap.spo2_valid && lv_snap.spo2_x10 != KX_INVALID_U16) {
                                snprintf(spo2_buf, sizeof(spo2_buf), "%.1f%%*", lv_snap.spo2_x10 / 10.0f);
                            } else {
                                snprintf(spo2_buf, sizeof(spo2_buf), "ON-DEMAND");
                            }
                        }
                        const char *contact = v.saturated ? "SATURATED"
                                            : (v.wearing ? (v.hr_valid ? "LOCKED" : "ACQUIRING") : "NO-FINGER");
                        ESP_LOGI(TAG,
                                 "LIVE | HR=%s (IBI=%ums, n=%u, CONF=%.2f, COH=%.2f) | SpO2=%s (R=%.3f) | PI=%.2f%% | "
                                 "SQI=%u | ACC=%umg%s | IR=%.0f R=%.0f | [%s]",
                                 hr_buf, (unsigned)v.last_ibi_ms, (unsigned)v.valid_ibi_count,
                                 v.acf_corr, v.red_ir_coh,
                                 spo2_buf, v.last_r_val, v.pi_pct, (unsigned)v.sqi,
                                 (unsigned)v.acc_dyn_mg, v.motion_masked ? "(M)" : "",
                                 v.ir_dc, v.red_dc, contact);
                    }
                }

                if (cur_meas_mode != KX_MEAS_MODE_TEMP && !kx_dsp_is_wearing_instant(&s_dsp_ctx)) {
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
        }

        case KX_BATCH_TEMP: {
            bool cur_wear = false;
            portENTER_CRITICAL(&s_vitals_mux);
            cur_wear = s_latest_vitals.wearing;
            portEXIT_CRITICAL(&s_vitals_mux);

            if (cur_wear || in_sleep) {
                kx_dsp_feed_temp(&s_dsp_ctx, batch.data.temp_c);
                update_vitals_temp(batch.data.temp_c);
            } else {
                s_dsp_ctx.temp_valid = false;
                update_vitals_temp(batch.data.temp_c); /* Clears temp_valid while off-wrist */
            }
            if (cur_meas_mode == KX_MEAS_MODE_TEMP) {
                off_wrist_since_us = 0;
                off_wrist_notified = false;
                if ((batch.timestamp_us - last_temp_live_log_us) >= 1000000LL) {
                    last_temp_live_log_us = batch.timestamp_us;
                    ESP_LOGI(TAG, "TEMP_LIVE (4Hz) | TMP117 = %.2f C | %s",
                             batch.data.temp_c,
                             cur_wear ? "ON-WRIST (shown)" : "OFF-WRIST (hidden)");
                }
            }
            break;
        }

        case KX_BATCH_WEAR_PROBE: {
            uint32_t ir_raw = batch.data.wear_ir_raw;
            bool prev_w = false;
            portENTER_CRITICAL(&s_vitals_mux);
            prev_w = s_latest_vitals.wearing;
            /* Hysteresis matching MAX30102 normal threshold: ON >= 20000, OFF < 15000 */
            bool next_w = prev_w ? (ir_raw >= 15000UL) : (ir_raw >= 20000UL);
            s_latest_vitals.wearing = next_w;
            if (!next_w) {
                s_latest_vitals.temp_valid = false;
                s_latest_vitals.temp_c_x100 = KX_INVALID_I16;
            }
            portEXIT_CRITICAL(&s_vitals_mux);

            if (!next_w) {
                s_dsp_ctx.temp_valid = false;
            }
            if (next_w != prev_w) {
                ESP_LOGI(TAG, "TEMP_WEAR_PROBE | IR=%" PRIu32 " -> %s",
                         ir_raw, next_w ? "ON-WRIST" : "OFF-WRIST");
            }
            break;
        }
        }

        /* Thermal Isolation: Trigger TMP117 One-Shot at sec 28 only in SLEEP or NORMAL mode
         * (skipped in dedicated HR/SpO2 modes to keep I2C0 focused, and in TEMP mode where 4Hz continuous runs) */
        int64_t now_us = esp_timer_get_time();
        int64_t elapsed_us = now_us - window_start_us;

        /* Service fast on-wrist TMP117 burst reads in ACTIVE_UI NORMAL mode */
        if (!in_sleep && cur_meas_mode == KX_MEAS_MODE_NORMAL) {
            if (quick_temp_read_at_us > 0 && now_us >= quick_temp_read_at_us) {
                quick_temp_read_at_us = 0;
                kx_pipeline_request_temp_read();
            }
            if (quick_temp_rem > 0U && quick_temp_next_trig_us > 0 && now_us >= quick_temp_next_trig_us) {
                if (kx_dsp_is_wearing_instant(&s_dsp_ctx)) {
                    kx_pipeline_request_temp_trigger();
                    quick_temp_read_at_us = now_us + 160000LL;
                    quick_temp_rem--;
                    quick_temp_next_trig_us = (quick_temp_rem > 0U) ? (now_us + 3000000LL) : 0;
                } else {
                    quick_temp_rem = 0U;
                    quick_temp_next_trig_us = 0;
                }
            }
        } else {
            quick_temp_read_at_us = 0;
            quick_temp_next_trig_us = 0;
            quick_temp_rem = 0U;
        }

        /* 1-Minute Live HR log cadence (strictly monotonic 60.000s while in Tab 2 Live HR) */
        if (hr_log.active && !in_sleep && cur_meas_mode == KX_MEAS_MODE_HR &&
            (now_us - hr_log.win_start_us) >= HR_LIVE_LOG_PERIOD_US) {
            hr_live_log_emit_and_reset(&hr_log);
            hr_log.win_start_us += HR_LIVE_LOG_PERIOD_US;
            if ((now_us - hr_log.win_start_us) > HR_LIVE_LOG_PERIOD_US) {
                hr_log.win_start_us = now_us;
            }
        }

        bool allow_epoch_temp = in_sleep ||
                                (cur_meas_mode == KX_MEAS_MODE_NORMAL &&
                                 kx_dsp_is_wearing_instant(&s_dsp_ctx));
        if (allow_epoch_temp && !temp_trig_sent && elapsed_us >= TEMP_TRIG_OFFSET_US) {
            temp_trig_sent = true;
            kx_pipeline_request_temp_trigger();
        }
        if (allow_epoch_temp && !temp_read_sent && elapsed_us >= TEMP_READ_OFFSET_US) {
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
            update_vitals_from_epoch(&rec, emit_sleep);

#if CONFIG_KX_ENABLE_A3_ML
            kx_sleep_algo_predict_epoch(&s_algo_ctx, &rec);
#endif

            /* Dynamic physiological anomaly checks (thresholds configurable via MQTT set_thresholds) */
            kx_alert_thresholds_t th;
            kx_sys_fsm_get_thresholds(&th);

            /* Overnight SpO2 SOS check (only active during SLEEP_MONITORING; daytime SpO2 is on-demand) */
            if (emit_sleep && (rec.flags & KX_FLAG_WEARING) && (rec.flags & KX_FLAG_SPO2_VALID) &&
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
    esp_event_handler_register_with(kx_events_get_loop(), KX_EVENTS, KX_EVT_RAW_PPG_DUMP_CTRL,
                                    on_raw_ppg_dump_ctrl, NULL);
    return ESP_OK;
}

esp_err_t kx_dsp_epoch_task_start(void) {
    /* Core 0, Priority 5, Stack 8 KB (with headroom for Phase 2 A3 ML) */
    BaseType_t ok = xTaskCreatePinnedToCore(dsp_epoch_task, "dsp_epoch_task", 8192, NULL, 5, NULL, 0);
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}
