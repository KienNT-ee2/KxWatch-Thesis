#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "kx_dsp.h"
#include "kx_protocol.h"
#include "kx_sleep_algo.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static void test_protocol_and_crc(void) {
    /* Standard CRC-16/CCITT-FALSE check value for "123456789" is 0x29B1 */
    const uint8_t vec[] = "123456789";
    uint16_t crc = kx_crc16_ccitt_false(vec, 9);
    assert(crc == 0x29B1U);

    assert(sizeof(kx_session_header_t) == 32);
    assert(sizeof(kx_epoch_record_t) == 32);
    assert(sizeof(kx_alert_packet_t) == 24);
    assert(sizeof(kx_raw_calib_frame_t) == 20);

    kx_session_header_t hdr;
    kx_session_header_init(&hdr, 0xAABBCCDDUL, 1795820400UL, 1795820400UL,
                           KX_TRIG_HOTKEY, 92, KX_HDR_FLAG_TIME_UNSYNCED);
    assert(kx_session_header_verify(&hdr));
    hdr.battery_start_pct = 10; /* Corrupt without recomputing CRC */
    assert(!kx_session_header_verify(&hdr));

    kx_alert_packet_t pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.magic = KX_MAGIC_SESSION;
    pkt.proto_ver = KX_PROTO_VERSION;
    pkt.msg_type = KX_MSG_ALERT;
    pkt.alert_type = KX_ALERT_SOS_BUTTON;
    pkt.severity = 2;
    kx_alert_packet_finalize_crc(&pkt);
    assert(kx_alert_packet_verify(&pkt));

    printf("[PASS] test_protocol_and_crc (sizes 32/32/24/20, CRC-16=0x%04X)\n", crc);
}

static void test_dsp_and_sleep_algo(void) {
    kx_dsp_epoch_ctx_t dsp;
    kx_sleep_algo_ctx_t algo;
    kx_dsp_epoch_init(&dsp);
    kx_sleep_algo_init(&algo);

    /* Simulate 30s of quiet SLEEP: 25Hz ACC (still, tilted ~30 deg), 50Hz PPG (~60 bpm, SpO2 ~98%), Temp 34.25 C */
    double phase = 0.0;
    for (int i = 0; i < 750; i++) {
        float ax = 0.866f, ay = 0.0f, az = 0.500f; /* ||a|| = 1.0g, Z-angle = +30 deg */
        kx_dsp_feed_acc(&dsp, ax, ay, az, false);
    }
    for (int i = 0; i < 1500; i++) {
        double t = (double)i / 50.0;
        double hr = 60.0 + 4.0 * sin(2.0 * M_PI * 0.22 * t);
        phase += 2.0 * M_PI * (hr / 60.0) / 50.0;
        double pulse = pow(0.5 * (1.0 + sin(phase)), 3.0) - 0.35;
        double r_ratio = (110.0 - 98.0) / 25.0;
        uint32_t ir  = (uint32_t)(95000.0 + 1500.0 * pulse);
        uint32_t red = (uint32_t)(85000.0 + 1500.0 * (85000.0 / 95000.0) * r_ratio * pulse);
        kx_dsp_feed_ppg(&dsp, red, ir, false);
    }
    kx_dsp_feed_temp(&dsp, 34.25f);

    kx_epoch_record_t sleep_rec;
    kx_dsp_finalize_epoch(&dsp, 1795820400UL, true, &sleep_rec);
    uint8_t p_sleep = kx_sleep_algo_predict_epoch(&algo, &sleep_rec);

    assert(kx_epoch_record_verify(&sleep_rec));
    assert((sleep_rec.flags & KX_FLAG_WEARING) != 0);
    assert((sleep_rec.flags & KX_FLAG_HR_VALID) != 0);
    assert((sleep_rec.flags & KX_FLAG_SPO2_VALID) != 0);
    assert((sleep_rec.flags & KX_FLAG_TEMP_VALID) != 0);
    assert((sleep_rec.flags & KX_FLAG_EDGE_PRED_VALID) != 0);
    assert(sleep_rec.hr_mean_x10 >= 550 && sleep_rec.hr_mean_x10 <= 650);
    assert(sleep_rec.spo2_mean_x10 >= 950 && sleep_rec.spo2_mean_x10 <= 1000);
    assert(sleep_rec.temp_c_x100 == 3425);
    assert(sleep_rec.acc_z_angle_x10 >= 285 && sleep_rec.acc_z_angle_x10 <= 315);
    assert(sleep_rec.acc_enmo_mg < 10);
    assert(p_sleep > 180);

    /* Test Buzzer blanking flag */
    kx_dsp_feed_acc(&dsp, 2.5f, 2.5f, 2.5f, true);
    kx_epoch_record_t buz_rec;
    kx_dsp_finalize_epoch(&dsp, 1795820430UL, true, &buz_rec);
    assert((buz_rec.flags & KX_FLAG_BUZZER_ACTIVE) != 0);
    assert(buz_rec.acc_enmo_mg == 0); /* Contaminated sample was ignored */

    /* Test Off-Wrist temperature gating: ambient temp must NOT be flagged valid when not wearing */
    for (int i = 0; i < 100; i++) {
        kx_dsp_feed_ppg(&dsp, 800, 1200, false);
    }
    kx_dsp_feed_temp(&dsp, 28.50f);
    kx_epoch_record_t off_rec;
    kx_dsp_finalize_epoch(&dsp, 1795820460UL, true, &off_rec);
    assert((off_rec.flags & KX_FLAG_WEARING) == 0);
    assert((off_rec.flags & KX_FLAG_TEMP_VALID) == 0);
    assert(off_rec.temp_c_x100 == KX_INVALID_I16);

    /* Test Night-level clinical metrics: 2 Wake (1m SOL) + 6 Sleep + 2 Wake (1m WASO) + 4 Sleep = 14 epochs (7.0 min TIB) */
    const uint8_t probs[14] = {20, 20, 230, 230, 230, 230, 230, 230, 10, 10, 230, 230, 230, 230};
    kx_sleep_metrics_t m;
    kx_sleep_algo_compute_metrics(probs, 14, 128, &m);
    assert(fabsf(m.tib_min - 7.0f) < 0.01f);
    assert(fabsf(m.tst_min - 5.0f) < 0.01f);
    assert(fabsf(m.sol_min - 1.0f) < 0.01f);
    assert(fabsf(m.waso_min - 1.0f) < 0.01f);
    assert(m.se_pct > 70.0f && m.se_pct < 72.0f);

    printf("[PASS] test_dsp_and_sleep_algo (HR=%.1f bpm, RMSSD=%.1f ms, SpO2=%.1f%%, Z=%.1f deg, P(Sleep)=%u/255, SE=%.1f%%)\n",
           sleep_rec.hr_mean_x10 / 10.0f,
           (sleep_rec.rmssd_ms_x10 != KX_INVALID_U16) ? (sleep_rec.rmssd_ms_x10 / 10.0f) : -1.0f,
           sleep_rec.spo2_mean_x10 / 10.0f,
           sleep_rec.acc_z_angle_x10 / 10.0f,
           (unsigned)p_sleep, m.se_pct);
}

static void test_dsp_live_vitals(void) {
    kx_dsp_epoch_ctx_t dsp;
    kx_dsp_live_vitals_t v;
    kx_dsp_epoch_init(&dsp);

    /* 1. Off-wrist / no finger -> wearing=false, hr_valid=false */
    for (int i = 0; i < 100; i++) {
        kx_dsp_feed_ppg(&dsp, 800, 1200, false);
    }
    kx_dsp_get_live_vitals(&dsp, &v);
    assert(!v.wearing);
    assert(!v.hr_valid);
    assert(v.hr_bpm == 0.0f);

    /* 2. Place finger & feed 8s of 72 BPM PPG (50 Hz) + still ACC (25 Hz) */
    double phase = 0.0;
    double r_ratio = (110.0 - 97.0) / 25.0;
    for (int i = 0; i < 400; i++) {
        if ((i % 2) == 0) {
            kx_dsp_feed_acc(&dsp, 0.0f, 0.0f, 1.0f, false);
        }
        phase += 2.0 * M_PI * (72.0 / 60.0) / 50.0;
        double pulse = pow(0.5 * (1.0 + sin(phase)), 3.0) - 0.35;
        uint32_t ir  = (uint32_t)(95000.0 + 1800.0 * pulse);
        uint32_t red = (uint32_t)(85000.0 + 1800.0 * (85000.0 / 95000.0) * r_ratio * pulse);
        kx_dsp_feed_ppg(&dsp, red, ir, false);
    }
    kx_dsp_get_live_vitals(&dsp, &v);
    assert(v.wearing);
    assert(v.hr_valid);
    assert(v.spo2_valid);
    assert(v.sqi >= KX_DSP_SQI_VALID_THRESHOLD);
    assert(v.hr_bpm >= 68.0f && v.hr_bpm <= 76.0f);
    assert(v.spo2_pct >= 94.0f && v.spo2_pct <= 100.0f);

    /* 3. Rolling live vitals survive 30s epoch finalize/reset cleanly */
    kx_epoch_record_t dummy_rec;
    kx_dsp_finalize_epoch(&dsp, 1795820460UL, false, &dummy_rec);
    kx_dsp_get_live_vitals(&dsp, &v);
    assert(v.wearing);
    assert(v.hr_valid);
    assert(v.hr_bpm >= 68.0f && v.hr_bpm <= 76.0f);

    /* 4. Remove finger -> immediately clears wearing & hr_valid */
    kx_dsp_feed_ppg(&dsp, 500, 900, false);
    kx_dsp_get_live_vitals(&dsp, &v);
    assert(!v.wearing);
    assert(!v.hr_valid);
    assert(v.hr_bpm == 0.0f);

    printf("[PASS] test_dsp_live_vitals (72 bpm lock, epoch-reset continuity, off-wrist clear)\n");
}

static void test_dsp_wrist_low_pi_dicrotic(void) {
    kx_dsp_epoch_ctx_t dsp;
    kx_dsp_live_vitals_t v;
    kx_dsp_epoch_init(&dsp);

    /* Simulate challenging wrist PPG matching real hardware log:
     * - IR_DC ~ 125,000, very low PI (~0.05%, systolic amplitude ~65 counts)
     * - Strong dicrotic secondary peak (~55% of systolic, 340 ms later) -> old algo doubled HR to ~150 bpm
     * - Large respiratory baseline wander (+/- 300 counts @ 0.22 Hz, 5x larger than pulse)
     * - Deterministic high-frequency ADC noise (+/- 10 counts)
     */
    const double true_hr = 68.0;
    const double period_s = 60.0 / true_hr;
    uint32_t rng = 0x12345678UL;

    for (int i = 0; i < 400; i++) { /* 8.0 seconds @ 50 Hz */
        double t = (double)i / 50.0;
        if ((i % 2) == 0) {
            kx_dsp_feed_acc(&dsp, 0.0f, 0.0f, 1.0f, false);
        }
        double ph = fmod(t, period_s) / period_s; /* 0..1 within beat */
        double sys = exp(-pow((ph - 0.20) / 0.08, 2.0));
        double dic = 0.55 * exp(-pow((ph - 0.58) / 0.10, 2.0)); /* Dicrotic notch ~340 ms after systolic */
        double pulse = sys + dic - 0.35;
        double resp_drift = 300.0 * sin(2.0 * M_PI * 0.22 * t);

        rng = rng * 1664525UL + 1013904223UL;
        double noise_ir = ((double)((int32_t)(rng >> 16) % 21) - 10.0);
        rng = rng * 1664525UL + 1013904223UL;
        double noise_red = ((double)((int32_t)(rng >> 16) % 21) - 10.0);

        double r_ratio = (110.0 - 97.0) / 25.0;
        uint32_t ir  = (uint32_t)(125000.0 + resp_drift + 65.0 * pulse + noise_ir);
        uint32_t red = (uint32_t)(110000.0 + 0.85 * resp_drift + 65.0 * (110000.0 / 125000.0) * r_ratio * pulse + noise_red);
        kx_dsp_feed_ppg(&dsp, red, ir, false);
    }

    kx_dsp_get_live_vitals(&dsp, &v);
    assert(v.wearing);
    assert(v.hr_valid);
    assert(v.acf_corr >= 0.40f);
    assert(v.red_ir_coh >= 0.60f);
    assert(v.hr_bpm >= 64.0f && v.hr_bpm <= 72.0f); /* Must lock ~68 bpm, NOT double to 136 bpm */

    /* Verify strong motion burst (3.0 s of >300 mg wrist shake):
     * HR display MUST stay valid (never blank to "--") and hold steady near 68 bpm! */
    for (int i = 0; i < 150; i++) {
        if ((i % 2) == 0) {
            float sgn = ((i / 6) & 1) ? 1.0f : -1.0f;
            kx_dsp_feed_acc(&dsp, 0.40f * sgn, -0.30f * sgn, 1.0f + 0.25f * sgn, false); /* > 300 mg strong shake */
        }
        rng = rng * 1664525UL + 1013904223UL;
        double spike = ((double)((int32_t)(rng >> 16) % 801) - 400.0);
        kx_dsp_feed_ppg(&dsp, (uint32_t)(110000.0 + spike), (uint32_t)(125000.0 + spike), false);
    }
    kx_dsp_live_vitals_t v_move;
    kx_dsp_get_live_vitals(&dsp, &v_move);
    assert(v_move.acc_dyn_mg >= 200U);
    assert(v_move.hr_valid); /* Must NOT blank out to "--" during strong motion! */
    assert(v_move.hr_bpm >= 62.0f && v_move.hr_bpm <= 74.0f); /* Holds steady near 68 bpm */

    /* Verify pure white noise (no pulse) does NOT false-lock */
    kx_dsp_epoch_init(&dsp);
    for (int i = 0; i < 350; i++) {
        if ((i % 2) == 0) kx_dsp_feed_acc(&dsp, 0.0f, 0.0f, 1.0f, false);
        rng = rng * 1664525UL + 1013904223UL;
        double ni = ((double)((int32_t)(rng >> 16) % 51) - 25.0);
        rng = rng * 1664525UL + 1013904223UL;
        double nr = ((double)((int32_t)(rng >> 16) % 51) - 25.0);
        kx_dsp_feed_ppg(&dsp, (uint32_t)(100000.0 + nr), (uint32_t)(110000.0 + ni), false);
    }
    kx_dsp_live_vitals_t v_noise;
    kx_dsp_get_live_vitals(&dsp, &v_noise);
    assert(!v_noise.hr_valid);

    printf("[PASS] test_dsp_wrist_low_pi_dicrotic (true=68.0 -> got=%.1f bpm, PI=%.3f%%, CONF=%.2f, COH=%.2f, SQI=%u, noise_rejected=OK)\n",
           v.hr_bpm, v.pi_pct, v.acf_corr, v.red_ir_coh, (unsigned)v.sqi);
}

static void test_dsp_fast_lock_and_gravity_offset(void) {
    kx_dsp_epoch_ctx_t dsp;
    kx_dsp_live_vitals_t v;
    kx_dsp_epoch_init(&dsp);

    /* Simulate wrist contact with:
     * - Large static sensor 0-g offset (az = 1.08g -> old ENMO=80mg permanently blocked lock!)
     * - Strong linear contact pressure ramp during first 2.5s
     * - Weak wrist PI (~0.06%) at 74 BPM, R = 0.50 (Maxim SpO2 ~ 98.8%)
     */
    const double true_hr = 74.0;
    const double r_val = 0.50;
    double phase = 0.0;
    int lock_sample = -1;

    for (int i = 0; i < 160; i++) { /* 3.2 seconds @ 50 Hz */
        double t = (double)i / 50.0;
        if ((i % 2) == 0) {
            kx_dsp_feed_acc(&dsp, 0.0f, 0.0f, 1.08f, false); /* 80 mg static offset */
        }
        phase += 2.0 * M_PI * (true_hr / 60.0) / 50.0;
        double pulse = pow(0.5 * (1.0 + sin(phase)), 3.0) - 0.35;
        double ramp = 450.0 * t; /* Contact pressure settling ramp */
        uint32_t ir  = (uint32_t)(130000.0 + ramp + 95.0 * pulse);
        uint32_t red = (uint32_t)(115000.0 + 0.9 * ramp + 95.0 * (115000.0 / 130000.0) * r_val * pulse);
        kx_dsp_feed_ppg(&dsp, red, ir, false);

        kx_dsp_get_live_vitals(&dsp, &v);
        if (lock_sample < 0 && v.hr_valid) {
            lock_sample = i;
        }
    }

    assert(lock_sample > 0 && lock_sample <= 150); /* Must lock within <= 3.0 seconds even under ramp */
    assert(v.acc_dyn_mg < 10U);                    /* 3-axis HPF immune to 1.08g static offset */
    assert(v.hr_valid && v.hr_bpm >= 70.0f && v.hr_bpm <= 78.0f);
    assert(v.spo2_valid && v.spo2_pct >= 97.5f && v.spo2_pct <= 100.0f);

    printf("[PASS] test_dsp_fast_lock_and_gravity_offset (locked in %.2fs, HR=%.1f bpm, SpO2=%.1f%%, acc_dyn=%umg)\n",
           (double)lock_sample / 50.0, v.hr_bpm, v.spo2_pct, (unsigned)v.acc_dyn_mg);
}

static void test_dsp_acc_rotation_and_spectral_masking(void) {
    kx_dsp_epoch_ctx_t dsp;
    kx_dsp_live_vitals_t v;
    kx_dsp_epoch_init(&dsp);

    /* 1. Pure wrist rotation keeping ||a|| == 1.0g exactly (ENMO = 0, but 3-axis HPF must detect it!) */
    for (int i = 0; i < 25; i++) {
        kx_dsp_feed_acc(&dsp, 0.0f, 0.0f, 1.0f, false);
    }
    for (int i = 0; i < 25; i++) {
        double ang = (M_PI * 0.5) * ((double)i / 24.0); /* 0 -> 90 deg wrist flip in 1.0s */
        kx_dsp_feed_acc(&dsp, (float)sin(ang), 0.0f, (float)cos(ang), false);
    }
    kx_dsp_feed_ppg(&dsp, 100000, 120000, false);
    kx_dsp_get_live_vitals(&dsp, &v);
    assert(v.acc_dyn_mg >= 120U); /* Rotation caught despite ||a|| == 1.0g! */

    /* 2. Periodic rhythmic hand motion at 112 BPM injected IN-PHASE into Red & IR while true HR = 70 BPM */
    kx_dsp_epoch_init(&dsp);
    const double true_hr = 70.0;
    const double motion_bpm = 112.0;
    for (int i = 0; i < 350; i++) { /* 7.0 s @ 50 Hz */
        double t = (double)i / 50.0;
        double mot_wave = sin(2.0 * M_PI * (motion_bpm / 60.0) * t);
        if ((i % 2) == 0) {
            /* Moderate periodic wrist motion (~60 mg RMS) at 112 BPM */
            kx_dsp_feed_acc(&dsp, (float)(0.075 * mot_wave), (float)(0.045 * mot_wave), 1.0f, false);
        }
        double heart_wave = sin(2.0 * M_PI * (true_hr / 60.0) * t) +
                            0.35 * sin(4.0 * M_PI * (true_hr / 60.0) * t);
        /* Motion artifact is 1.5x larger than heart pulse and IN-PHASE on both Red & IR! */
        double ir_ac  = 90.0 * heart_wave + 135.0 * mot_wave;
        double red_ac = 45.0 * heart_wave + 120.0 * mot_wave;
        kx_dsp_feed_ppg(&dsp, (uint32_t)(110000.0 + red_ac), (uint32_t)(130000.0 + ir_ac), false);
    }

    kx_dsp_get_live_vitals(&dsp, &v);
    assert(v.motion_masked);
    /* Must NOT false-lock onto 112 BPM motion frequency; either tracks ~70 BPM or stays unlocked */
    assert(!v.hr_valid || (v.hr_bpm >= 65.0f && v.hr_bpm <= 75.0f));

    printf("[PASS] test_dsp_acc_rotation_and_spectral_masking (rot_dyn=%s, masked=%d, hr_valid=%d, HR=%.1f bpm)\n",
           "CAUGHT", (int)v.motion_masked, (int)v.hr_valid, v.hr_bpm);
}

static void test_dsp_spo2_quadratic_and_saturation(void) {
    kx_dsp_epoch_ctx_t dsp;
    kx_dsp_live_vitals_t v;
    kx_dsp_epoch_init(&dsp);

    /* 1. Hypoxemia test: R = 0.80 -> Maxim quadratic SpO2 = -45.06*0.64 + 30.354*0.8 + 94.845 = 90.29%
     *    Add strong out-of-band noise at 2.4 Hz (144 BPM) only on Red to verify spectral R rejects it! */
    const double true_hr = 66.0;
    const double r_val = 0.80;
    for (int i = 0; i < 350; i++) { /* 7.0s */
        double t = (double)i / 50.0;
        if ((i % 2) == 0) kx_dsp_feed_acc(&dsp, 0.0f, 0.0f, 1.0f, false);
        double pulse = sin(2.0 * M_PI * (true_hr / 60.0) * t);
        double oob_noise = 120.0 * sin(2.0 * M_PI * 2.40 * t); /* Out-of-band interference on Red */
        uint32_t ir  = (uint32_t)(135000.0 + 500.0 * pulse);
        uint32_t red = (uint32_t)(120000.0 + 500.0 * (120000.0 / 135000.0) * r_val * pulse + oob_noise);
        kx_dsp_feed_ppg(&dsp, red, ir, false);
    }
    kx_dsp_get_live_vitals(&dsp, &v);
    assert(v.hr_valid && v.hr_bpm >= 63.0f && v.hr_bpm <= 69.0f);
    assert(v.spo2_valid && v.spo2_pct >= 88.5f && v.spo2_pct <= 92.0f);

    /* 2. ADC saturation must invalidate vitals immediately (never output bogus SpO2) */
    for (int i = 0; i < 10; i++) {
        kx_dsp_feed_ppg(&dsp, 258000U, 260000U, false);
    }
    kx_dsp_live_vitals_t v_sat;
    kx_dsp_get_live_vitals(&dsp, &v_sat);
    assert(v_sat.saturated);
    assert(!v_sat.hr_valid);
    assert(!v_sat.spo2_valid);

    printf("[PASS] test_dsp_spo2_quadratic_and_saturation (R=0.80+OOB_noise -> SpO2=%.1f%% [exp 90.3%%], sat_gate=OK)\n",
           v.spo2_pct);
}

static void test_dsp_hr_display_smoothness(void) {
    kx_dsp_epoch_ctx_t dsp;
    kx_dsp_live_vitals_t v;
    kx_dsp_epoch_init(&dsp);

    /* Simulate realistic resting wrist HR with +/-6 BPM respiratory sinus arrhythmia (0.20 Hz)
     * and verify live display stays calm (max 0.5s delta <= 1.8 BPM) while tracking true ~72 BPM. */
    double phase = 0.0;
    float prev_hr = 0.0f;
    float max_step_halfsec = 0.0f;
    double r_val = 0.52;

    for (int i = 0; i < 600; i++) { /* 12.0s @ 50 Hz */
        double t = (double)i / 50.0;
        if ((i % 2) == 0) kx_dsp_feed_acc(&dsp, 0.0f, 0.0f, 1.0f, false);
        double inst_hr = 72.0 + 6.0 * sin(2.0 * M_PI * 0.20 * t);
        phase += 2.0 * M_PI * (inst_hr / 60.0) / 50.0;
        double pulse = pow(0.5 * (1.0 + sin(phase)), 3.0) - 0.35;
        uint32_t ir  = (uint32_t)(135000.0 + 200.0 * pulse);
        uint32_t red = (uint32_t)(120000.0 + 200.0 * (120000.0 / 135000.0) * r_val * pulse);
        kx_dsp_feed_ppg(&dsp, red, ir, false);

        if (i >= 200 && (i % 25) == 0) {
            kx_dsp_get_live_vitals(&dsp, &v);
            assert(v.hr_valid);
            if (prev_hr > 0.0f) {
                float step = fabsf(v.hr_bpm - prev_hr);
                if (step > max_step_halfsec) max_step_halfsec = step;
            }
            prev_hr = v.hr_bpm;
        }
    }

    assert(max_step_halfsec <= 1.8f);
    assert(prev_hr >= 68.0f && prev_hr <= 76.0f);
    printf("[PASS] test_dsp_hr_display_smoothness (72+/-6 bpm RSA -> max_0.5s_step=%.2f bpm, final=%.1f bpm)\n",
           max_step_halfsec, prev_hr);
}

static void test_dsp_post_exercise_no_halving(void) {
    kx_dsp_epoch_ctx_t dsp;
    kx_dsp_live_vitals_t v;

    /* Reproduce real hardware post-exercise bug (Huawei Watch Fit 4 = 85..98 bpm,
     * old KxWatch halved to 46..49 bpm because 84 bpm anti-doubling snapped onto
     * respiratory/low-freq interference at f/2 ~ 46..49 bpm with >=32% power).
     * Note: fundamental sine amplitude of pow(0.5*(1+sin), 2.5) is ~0.37; injecting
     * 0.24 on IR / 0.12 on Red at f/2 gives ~40% of pulse cross-spectral power
     * (exceeded the old 32% halving trigger!). */
    const double test_hrs[3] = {92.0, 98.0, 114.0};
    for (int k = 0; k < 3; k++) {
        kx_dsp_epoch_init(&dsp);
        double true_hr = test_hrs[k];
        double sub_bpm = 0.5 * true_hr; /* Exact f/2 sub-harmonic interference (46 / 49 / 57 bpm) */
        double r_val = 0.52;
        for (int i = 0; i < 450; i++) { /* 9.0s @ 50 Hz */
            double t = (double)i / 50.0;
            if ((i % 2) == 0) kx_dsp_feed_acc(&dsp, 0.0f, 0.0f, 1.0f, false);
            double pulse = pow(0.5 * (1.0 + sin(2.0 * M_PI * (true_hr / 60.0) * t)), 2.5) - 0.35;
            double sub_ir  = 0.24 * sin(2.0 * M_PI * (sub_bpm / 60.0) * t);
            double sub_red = 0.12 * sin(2.0 * M_PI * (sub_bpm / 60.0) * t + 0.5);
            uint32_t ir  = (uint32_t)(128000.0 + 180.0 * (pulse + sub_ir));
            uint32_t red = (uint32_t)(112000.0 + 180.0 * (112000.0 / 128000.0) * (r_val * pulse + sub_red));
            kx_dsp_feed_ppg(&dsp, red, ir, false);
        }
        kx_dsp_get_live_vitals(&dsp, &v);
        printf("[INFO] post_exercise k=%d (true=%.0f bpm + f/2=%.0f bpm) -> valid=%d, got=%.1f bpm, SQI=%u\n",
               k, true_hr, sub_bpm, (int)v.hr_valid, v.hr_bpm, (unsigned)v.sqi);
        fflush(stdout);
        assert(v.wearing);
        assert(v.hr_valid);
        /* Must lock onto true elevated HR (~92, ~98, ~114 bpm), NEVER halve to 46, 49, 57 bpm! */
        assert(v.hr_bpm >= (float)(true_hr - 6.0) && v.hr_bpm <= (float)(true_hr + 6.0));
    }
    printf("[PASS] test_dsp_post_exercise_no_halving (92/98/114 bpm immune to f/2 halving)\n");
}

static void test_dsp_light_leak_no_hr_drop(void) {
    kx_dsp_epoch_ctx_t dsp;
    kx_dsp_live_vitals_t v;
    kx_dsp_epoch_init(&dsp);

    /* Phase 1: Establish steady lock at 76.0 BPM for 10.0s (stationary wrist, ACC = 0) */
    const double true_hr = 76.0;
    const double r_val = 0.52;
    double phase = 0.0;
    for (int i = 0; i < 500; i++) {
        if ((i % 2) == 0) kx_dsp_feed_acc(&dsp, 0.0f, 0.0f, 1.0f, false);
        phase += 2.0 * M_PI * (true_hr / 60.0) / 50.0;
        double pulse = pow(0.5 * (1.0 + sin(phase)), 2.5) - 0.35;
        uint32_t ir  = (uint32_t)(130000.0 + 180.0 * pulse);
        uint32_t red = (uint32_t)(115000.0 + 180.0 * (115000.0 / 130000.0) * r_val * pulse);
        kx_dsp_feed_ppg(&dsp, red, ir, false);
    }
    kx_dsp_get_live_vitals(&dsp, &v);
    assert(v.wearing && v.hr_valid);
    assert(v.hr_bpm >= 73.0f && v.hr_bpm <= 79.0f);

    /* Phase 2A: Strap tilt / ambient light leak for 3.5s (stationary wrist, ACC = 0):
     * - Moderate 8% DC shift (below 18% contact_shift!) + Red/IR ratio shift
     * - Strong in-phase 49 BPM (0.817 Hz) light-leak wave (1:1 Red/IR -> R ~ 1.0)
     * Old code teleported 76 -> 49 BPM in 1.5s! New code MUST catch optical_unstable and hold ~76 BPM. */
    bool caught_optical = false;
    float min_hr_seen = 999.0f;
    for (int i = 0; i < 175; i++) { /* 3.5s */
        double t = (double)i / 50.0;
        if ((i % 2) == 0) kx_dsp_feed_acc(&dsp, 0.0f, 0.0f, 1.0f, false);
        double leak_dc_ir  = 130000.0 + 11000.0 * (1.0 - exp(-t / 0.6)); /* +8.5% DC drift */
        double leak_dc_red = 115000.0 + 17000.0 * (1.0 - exp(-t / 0.6)); /* +14.8% Red drift (ambient light) */
        double leak_wave   = 450.0 * sin(2.0 * M_PI * (49.0 / 60.0) * t); /* In-phase 49 BPM artifact */
        uint32_t ir  = (uint32_t)(leak_dc_ir  + leak_wave);
        uint32_t red = (uint32_t)(leak_dc_red + leak_wave);
        kx_dsp_feed_ppg(&dsp, red, ir, false);

        if ((i % 25) == 24) {
            kx_dsp_get_live_vitals(&dsp, &v);
            if (v.optical_unstable) caught_optical = true;
            assert(v.hr_valid);
            if (v.hr_bpm < min_hr_seen) min_hr_seen = v.hr_bpm;
            assert(v.hr_bpm >= 71.0f && v.hr_bpm <= 80.0f); /* MUST NOT drop to 49 BPM */
        }
    }
    assert(caught_optical);

    /* Phase 2B: Recover cleanly at 76 BPM for 4.0s, then trigger hardware ALC_OVF + 49 BPM wave */
    for (int i = 0; i < 200; i++) {
        if ((i % 2) == 0) kx_dsp_feed_acc(&dsp, 0.0f, 0.0f, 1.0f, false);
        phase += 2.0 * M_PI * (true_hr / 60.0) / 50.0;
        double pulse = pow(0.5 * (1.0 + sin(phase)), 2.5) - 0.35;
        uint32_t ir  = (uint32_t)(141000.0 + 180.0 * pulse);
        uint32_t red = (uint32_t)(132000.0 + 180.0 * (132000.0 / 141000.0) * r_val * pulse);
        kx_dsp_feed_ppg(&dsp, red, ir, false);
    }
    for (int i = 0; i < 150; i++) { /* 3.0s with zero DC shift, pure ALC_OVF + 49 BPM artifact */
        double t = (double)i / 50.0;
        if ((i % 2) == 0) kx_dsp_feed_acc(&dsp, 0.0f, 0.0f, 1.0f, false);
        if ((i % 25) == 0) kx_dsp_flag_ambient_ovf(&dsp);
        double leak_wave = 350.0 * sin(2.0 * M_PI * (49.0 / 60.0) * t);
        kx_dsp_feed_ppg(&dsp, (uint32_t)(132000.0 + leak_wave), (uint32_t)(141000.0 + leak_wave), false);
    }
    kx_dsp_get_live_vitals(&dsp, &v);
    assert(v.optical_unstable);
    assert(v.hr_valid && v.hr_bpm >= 71.0f && v.hr_bpm <= 80.0f);

    /* Phase 2C: Stealthy 49 BPM in-phase artifact (0% DC drift, NO ALC_OVF, 1:1 Red/IR) for 3.0s.
     * Even without DC shift or ALC_OVF, steady-lock jump guard + R_spec guard MUST block 76 -> 49! */
    for (int i = 0; i < 150; i++) { /* Let ALC cooldown expire at 76 BPM */
        if ((i % 2) == 0) kx_dsp_feed_acc(&dsp, 0.0f, 0.0f, 1.0f, false);
        phase += 2.0 * M_PI * (true_hr / 60.0) / 50.0;
        double pulse = pow(0.5 * (1.0 + sin(phase)), 2.5) - 0.35;
        uint32_t ir  = (uint32_t)(141000.0 + 180.0 * pulse);
        uint32_t red = (uint32_t)(132000.0 + 180.0 * (132000.0 / 141000.0) * r_val * pulse);
        kx_dsp_feed_ppg(&dsp, red, ir, false);
    }
    for (int i = 0; i < 150; i++) { /* 3.0s stealthy 49 BPM 1:1 wave */
        double t = (double)i / 50.0;
        if ((i % 2) == 0) kx_dsp_feed_acc(&dsp, 0.0f, 0.0f, 1.0f, false);
        double leak_wave = 180.0 * sin(2.0 * M_PI * (49.0 / 60.0) * t);
        kx_dsp_feed_ppg(&dsp, (uint32_t)(132000.0 + leak_wave), (uint32_t)(141000.0 + leak_wave), false);
    }
    kx_dsp_get_live_vitals(&dsp, &v);
    assert(v.hr_valid && v.hr_bpm >= 71.0f && v.hr_bpm <= 80.0f);

    printf("[PASS] test_dsp_light_leak_no_hr_drop (76 bpm held -> min=%.1f bpm under 8%% DC leak, ALC_OVF & stealth 49 bpm)\n",
           min_hr_seen);
}

static void test_dsp_bimodal_psr_rejection(void) {
    kx_dsp_epoch_ctx_t dsp;
    kx_dsp_live_vitals_t v;
    kx_dsp_epoch_init(&dsp);

    /* Simulate Subject 2 shattered bimodal spectrum:
     * Two equal-power non-harmonic in-phase waves at 58 BPM and 88 BPM (PSR ~ 1.0..1.3)
     * plus mild ~40 mg wrist micro-tremor (at 125 BPM, outside 58/88) -> must NOT stay locked! */
    for (int i = 0; i < 450; i++) { /* 9.0s @ 50 Hz */
        double t = (double)i / 50.0;
        if ((i % 2) == 0) {
            float trem = (float)(0.055 * sin(2.0 * M_PI * (125.0 / 60.0) * t));
            kx_dsp_feed_acc(&dsp, trem, 0.0f, 1.0f, false);
        }
        double w1 = 40.0 * sin(2.0 * M_PI * (58.0 / 60.0) * t);
        double w2 = 38.0 * sin(2.0 * M_PI * (88.0 / 60.0) * t + 0.4);
        uint32_t ir  = (uint32_t)(102000.0 + w1 + w2);
        uint32_t red = (uint32_t)(106000.0 + 0.95 * (w1 + w2));
        kx_dsp_feed_ppg(&dsp, red, ir, false);
    }
    kx_dsp_get_live_vitals(&dsp, &v);
    assert(v.wearing);
    assert(v.spec_psr > 0.0f && v.spec_psr < 1.65f);
    assert(!v.hr_valid); /* Ambiguous bimodal spectrum must NOT falsely lock */
    assert(v.sqi < 75U); /* SQI honestly penalized */

    printf("[PASS] test_dsp_bimodal_psr_rejection (58+88 bpm bimodal -> PSR=%.2f, hr_valid=%d, SQI=%u)\n",
           v.spec_psr, (int)v.hr_valid, (unsigned)v.sqi);
}

static void test_dsp_sub52_startup_guard_and_escape(void) {
    kx_dsp_epoch_ctx_t dsp;
    kx_dsp_live_vitals_t v;
    kx_dsp_epoch_init(&dsp);

    /* Part A: 3.5s startup transient at 42 BPM (e.g. post-AGC 0.6 Hz HPF ringing) must NOT fast-lock */
    for (int i = 0; i < 175; i++) {
        double t = (double)i / 50.0;
        if ((i % 2) == 0) kx_dsp_feed_acc(&dsp, 0.0f, 0.0f, 1.0f, false);
        double w = 60.0 * sin(2.0 * M_PI * (42.0 / 60.0) * t);
        kx_dsp_feed_ppg(&dsp, (uint32_t)(158000.0 + 0.9 * w), (uint32_t)(158000.0 + w), false);
    }
    kx_dsp_get_live_vitals(&dsp, &v);
    assert(v.wearing && !v.hr_valid); /* Sub-52 BPM startup ringing must NOT lock in 3.5s */

    /* Part B: Real steady 46 BPM bradycardia/sleep pulse for 8.5s MUST eventually lock */
    kx_dsp_epoch_init(&dsp);
    for (int i = 0; i < 425; i++) {
        double t = (double)i / 50.0;
        if ((i % 2) == 0) kx_dsp_feed_acc(&dsp, 0.0f, 0.0f, 1.0f, false);
        double pulse = pow(0.5 * (1.0 + sin(2.0 * M_PI * (46.0 / 60.0) * t)), 2.5) - 0.35;
        kx_dsp_feed_ppg(&dsp, (uint32_t)(158000.0 + 90.0 * pulse), (uint32_t)(158000.0 + 140.0 * pulse), false);
    }
    kx_dsp_get_live_vitals(&dsp, &v);
    assert(v.hr_valid && v.hr_bpm >= 43.0f && v.hr_bpm <= 49.0f);

    /* Part C: Transition to normal 72 BPM pulse -> low_trap_escape must climb cleanly within 6.5s */
    for (int i = 0; i < 325; i++) {
        double t = (double)i / 50.0;
        if ((i % 2) == 0) kx_dsp_feed_acc(&dsp, 0.0f, 0.0f, 1.0f, false);
        double pulse = pow(0.5 * (1.0 + sin(2.0 * M_PI * (72.0 / 60.0) * t)), 2.5) - 0.35;
        kx_dsp_feed_ppg(&dsp, (uint32_t)(158000.0 + 90.0 * pulse), (uint32_t)(158000.0 + 140.0 * pulse), false);
    }
    kx_dsp_get_live_vitals(&dsp, &v);
    assert(v.hr_valid && v.hr_bpm >= 67.0f && v.hr_bpm <= 76.0f);

    printf("[PASS] test_dsp_sub52_startup_guard_and_escape (42 bpm transient blocked; 46 bpm sleep locked -> escaped to %.1f bpm)\n",
           v.hr_bpm);
}

int main(void) {
    test_protocol_and_crc();
    test_dsp_and_sleep_algo();
    test_dsp_live_vitals();
    test_dsp_wrist_low_pi_dicrotic();
    test_dsp_fast_lock_and_gravity_offset();
    test_dsp_acc_rotation_and_spectral_masking();
    test_dsp_spo2_quadratic_and_saturation();
    test_dsp_hr_display_smoothness();
    test_dsp_post_exercise_no_halving();
    test_dsp_light_leak_no_hr_drop();
    test_dsp_bimodal_psr_rejection();
    test_dsp_sub52_startup_guard_and_escape();
    printf("ALL TIER-3 PURE-C HOST TESTS PASSED!\n");
    return 0;
}
