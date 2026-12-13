#include "kx_mock_source.h"

#include <math.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "kx_mock_src";

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static kx_mock_scenario_t s_scenario = KX_MOCK_SCENARIO_AUTO_CYCLE;
static uint32_t s_acc_sample_idx = 0;
static uint32_t s_ppg_sample_idx = 0;
static double s_ppg_phase = 0.0;
static uint32_t s_rng_state = 0x13579BDFUL;

/* Deterministic fast LCG noise in [-1.0, +1.0] */
static float next_noise(void) {
    s_rng_state = s_rng_state * 1664525UL + 1013904223UL;
    int32_t signed_val = (int32_t)(s_rng_state >> 16) - 32768;
    return (float)signed_val / 32768.0f;
}

typedef struct {
    const char *name;
    bool wearing;
    float hr_bpm;
    float rsa_amp_bpm;  /* Respiratory sinus arrhythmia amplitude -> realistic RMSSD */
    float spo2_pct;
    float temp_c;
    float acc_motion_g; /* Dynamic wrist movement amplitude */
    float tilt_deg;     /* Wrist Z-angle baseline */
} mock_phys_profile_t;

static mock_phys_profile_t current_profile(void) {
    /* Elapsed time in seconds based on 25 Hz ACC counter */
    uint32_t sec = s_acc_sample_idx / KX_ACC_SAMPLE_RATE_HZ;

    kx_mock_scenario_t mode = s_scenario;
    if (mode == KX_MOCK_SCENARIO_AUTO_CYCLE) {
        /* Realistic compressed sleep cycle for bench demo:
         * 0..60s   : Wake (lying in bed before sleep onset)
         * 60..240s : Sleep (deep/quiet sleep)
         * 240..270s: Brief awakening (WASO)
         * 270..420s: Sleep again -> loops
         */
        uint32_t mod = sec % 420U;
        if (mod < 60U) {
            return (mock_phys_profile_t){
                .name = "WAKE_PRE_SLEEP",
                .wearing = true,
                .hr_bpm = 74.0f,
                .rsa_amp_bpm = 3.0f,
                .spo2_pct = 98.0f,
                .temp_c = 33.15f,
                .acc_motion_g = 0.14f,
                .tilt_deg = 25.0f,
            };
        } else if (mod < 240U) {
            return (mock_phys_profile_t){
                .name = "DEEP_SLEEP",
                .wearing = true,
                .hr_bpm = 57.5f,
                .rsa_amp_bpm = 5.5f,
                .spo2_pct = 97.6f,
                .temp_c = 34.28f,
                .acc_motion_g = 0.008f,
                .tilt_deg = -12.0f,
            };
        } else if (mod < 270U) {
            return (mock_phys_profile_t){
                .name = "BRIEF_WASO",
                .wearing = true,
                .hr_bpm = 71.0f,
                .rsa_amp_bpm = 3.5f,
                .spo2_pct = 98.1f,
                .temp_c = 33.90f,
                .acc_motion_g = 0.22f,
                .tilt_deg = 42.0f,
            };
        } else {
            return (mock_phys_profile_t){
                .name = "LIGHT_REM_SLEEP",
                .wearing = true,
                .hr_bpm = 61.0f,
                .rsa_amp_bpm = 4.8f,
                .spo2_pct = 97.4f,
                .temp_c = 34.15f,
                .acc_motion_g = 0.015f,
                .tilt_deg = -20.0f,
            };
        }
    }

    switch (mode) {
    case KX_MOCK_SCENARIO_FORCE_WAKE:
        return (mock_phys_profile_t){"FORCE_WAKE", true, 78.0f, 2.5f, 98.2f, 33.05f, 0.20f, 30.0f};
    case KX_MOCK_SCENARIO_FORCE_SLEEP:
        return (mock_phys_profile_t){"FORCE_SLEEP", true, 56.0f, 6.0f, 97.5f, 34.35f, 0.006f, -15.0f};
    case KX_MOCK_SCENARIO_OFF_WRIST:
        return (mock_phys_profile_t){"OFF_WRIST", false, 0.0f, 0.0f, 0.0f, 26.50f, 0.002f, 88.0f};
    case KX_MOCK_SCENARIO_CRITICAL_SPO2:
        return (mock_phys_profile_t){"CRITICAL_SPO2", true, 118.0f, 2.0f, 86.0f, 34.10f, 0.012f, 0.0f};
    default:
        return (mock_phys_profile_t){"SLEEP", true, 60.0f, 5.0f, 97.5f, 34.00f, 0.010f, 0.0f};
    }
}

esp_err_t kx_mock_source_init(void) {
    kx_mock_source_reset_session();
    ESP_LOGI(TAG, "Mock/Replay Sensor Source ready (25Hz ACC, 50Hz PPG, 1/30s TMP117)");
    return ESP_OK;
}

void kx_mock_source_reset_session(void) {
    s_acc_sample_idx = 0;
    s_ppg_sample_idx = 0;
    s_ppg_phase = 0.0;
}

void kx_mock_source_set_scenario(kx_mock_scenario_t scenario) {
    s_scenario = scenario;
    ESP_LOGI(TAG, "Mock scenario set to %d (%s)", (int)scenario, kx_mock_source_get_phase_name());
}

kx_mock_scenario_t kx_mock_source_get_scenario(void) {
    return s_scenario;
}

const char *kx_mock_source_get_phase_name(void) {
    return current_profile().name;
}

esp_err_t kx_mock_source_read_acc_batch(kx_sensor_batch_t *out_batch, uint16_t count) {
    if (out_batch == NULL) return ESP_ERR_INVALID_ARG;
    if (count > KX_MAX_BATCH_SAMPLES) count = KX_MAX_BATCH_SAMPLES;

    mock_phys_profile_t p = current_profile();
    memset(out_batch, 0, sizeof(*out_batch));
    out_batch->type = KX_BATCH_ACC;
    out_batch->timestamp_us = esp_timer_get_time();
    out_batch->count = count;

    for (uint16_t i = 0; i < count; i++) {
        double t = (double)s_acc_sample_idx / (double)KX_ACC_SAMPLE_RATE_HZ;
        /* Slowly varying posture + dynamic wrist motion in 0.5..1.8 Hz band */
        double tilt_rad = (p.tilt_deg + 8.0 * sin(2.0 * M_PI * 0.08 * t) * (p.acc_motion_g > 0.05f ? 1.0 : 0.1)) * (M_PI / 180.0);
        float gx = (float)cos(tilt_rad) * 0.85f;
        float gy = (float)cos(tilt_rad) * 0.5268f;
        float gz = (float)sin(tilt_rad);

        /* Add dynamic motion burst (actigraphy 0.25-2.5 Hz) */
        float dyn = p.acc_motion_g * (0.65f * sinf((float)(2.0 * M_PI * 1.15 * t)) +
                                      0.35f * sinf((float)(2.0 * M_PI * 0.45 * t)));
        out_batch->data.acc[i].ax_g = gx + dyn + 0.004f * next_noise();
        out_batch->data.acc[i].ay_g = gy + 0.7f * dyn + 0.004f * next_noise();
        out_batch->data.acc[i].az_g = gz + 0.5f * dyn + 0.004f * next_noise();
        s_acc_sample_idx++;
    }
    return ESP_OK;
}

esp_err_t kx_mock_source_read_ppg_batch(kx_sensor_batch_t *out_batch, uint16_t count) {
    if (out_batch == NULL) return ESP_ERR_INVALID_ARG;
    if (count > KX_MAX_BATCH_SAMPLES) count = KX_MAX_BATCH_SAMPLES;

    mock_phys_profile_t p = current_profile();
    memset(out_batch, 0, sizeof(*out_batch));
    out_batch->type = KX_BATCH_PPG;
    out_batch->timestamp_us = esp_timer_get_time();
    out_batch->count = count;

    for (uint16_t i = 0; i < count; i++) {
        if (!p.wearing) {
            /* Off-wrist: very low IR ambient reflection (< 10,000 counts) */
            out_batch->data.ppg[i].ir  = (uint32_t)(2200.0f + 80.0f * next_noise());
            out_batch->data.ppg[i].red = (uint32_t)(1800.0f + 80.0f * next_noise());
        } else {
            double t = (double)s_ppg_sample_idx / (double)KX_PPG_SAMPLE_RATE_HZ;
            /* Respiratory modulation (~0.22 Hz = 13 breaths/min) creates realistic HRV / RMSSD */
            double inst_hr = p.hr_bpm + p.rsa_amp_bpm * sin(2.0 * M_PI * 0.22 * t);
            double freq_hz = inst_hr / 60.0;
            s_ppg_phase += 2.0 * M_PI * freq_hz / (double)KX_PPG_SAMPLE_RATE_HZ;
            if (s_ppg_phase > 2.0 * M_PI) {
                s_ppg_phase -= 2.0 * M_PI;
            }

            /* Realistic asymmetric PPG systolic + dicrotic notch pulse */
            double pulse = pow(0.5 * (1.0 + sin(s_ppg_phase)), 3.0) +
                           0.28 * pow(0.5 * (1.0 + sin(s_ppg_phase - 1.35)), 4.0);
            double centered = pulse - 0.35;

            /* Ratio-of-ratios R from SpO2: SpO2 = 110 - 25*R => R = (110 - SpO2) / 25 */
            double r_ratio = (110.0 - p.spo2_pct) / 25.0;
            double dc_ir = 96000.0;
            double dc_red = 84000.0;
            double ac_ir = 1400.0;
            double ac_red = ac_ir * (dc_red / dc_ir) * r_ratio;

            /* Motion artifact contamination when moving strongly */
            double motion_noise = (p.acc_motion_g > 0.10f)
                                      ? (550.0 * p.acc_motion_g * sin(2.0 * M_PI * 1.15 * t))
                                      : 0.0;

            double ir_val  = dc_ir  + ac_ir  * centered + motion_noise + 25.0 * next_noise();
            double red_val = dc_red + ac_red * centered + motion_noise + 25.0 * next_noise();

            if (ir_val < 0.0) ir_val = 0.0;
            if (red_val < 0.0) red_val = 0.0;
            out_batch->data.ppg[i].ir  = (uint32_t)ir_val & 0x3FFFFUL;
            out_batch->data.ppg[i].red = (uint32_t)red_val & 0x3FFFFUL;
        }
        s_ppg_sample_idx++;
    }
    return ESP_OK;
}

esp_err_t kx_mock_source_read_temp_batch(kx_sensor_batch_t *out_batch) {
    if (out_batch == NULL) return ESP_ERR_INVALID_ARG;
    mock_phys_profile_t p = current_profile();
    memset(out_batch, 0, sizeof(*out_batch));
    out_batch->type = KX_BATCH_TEMP;
    out_batch->timestamp_us = esp_timer_get_time();
    out_batch->count = 1;
    out_batch->data.temp_c = p.temp_c + 0.03f * next_noise();
    return ESP_OK;
}
