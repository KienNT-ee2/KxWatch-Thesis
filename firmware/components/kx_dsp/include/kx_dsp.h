#pragma once

/**
 * @file kx_dsp.h
 * @brief Tier 3 Pure C Signal Processing & 30s Epoch Feature Extractor
 *        ZERO ESP-IDF dependencies — unit-testable on host PC via gcc.
 *        Formulas match docs/03_ml_sleep_wake_spec.md Section 2.1.
 */

#include <stdbool.h>
#include <stdint.h>
#include "kx_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KX_DSP_MAX_ACC_SAMPLES_PER_EPOCH 800U
#define KX_DSP_MAX_IBIS_PER_EPOCH        128U
#define KX_DSP_LIVE_IBI_WINDOW           8U
#define KX_DSP_HR_AVG_WINDOW             8U   /* Rolling 8-tick (~4.0s) trimmed average for steady HR display */
#define KX_DSP_SPO2_AVG_WINDOW           6U   /* Rolling 6-tick (~3.0s) trimmed average for steady SpO2 display */
#define KX_DSP_SPEC_WINDOW               250U /* 5.0 s @ 50 Hz for Cross-Spectral HR/SpO2 */
#define KX_DSP_SPEC_MIN_WINDOW           90U  /* 1.8 s @ 50 Hz for fast initial lock */
#define KX_DSP_ACC_SPEC_WINDOW           125U /* 5.0 s @ 25 Hz for ACC Spectral Masking */
#define KX_DSP_WEARING_IR_THRESHOLD      20000.0f
#define KX_DSP_PPG_SAT_THRESHOLD         250000U /* 18-bit MAX30102 ADC ceiling = 262143 */
#define KX_DSP_SQI_VALID_THRESHOLD       60U

/* Maxim MAX30102 empirical quadratic SpO2 curve: SpO2 = A*R^2 + B*R + C
 * Tunable for wrist reflectance calibration against clinical finger oximeter. */
#ifndef KX_SPO2_CAL_A
#define KX_SPO2_CAL_A                    (-45.060)
#endif
#ifndef KX_SPO2_CAL_B
#define KX_SPO2_CAL_B                    (30.354)
#endif
#ifndef KX_SPO2_CAL_C
#define KX_SPO2_CAL_C                    (94.845)
#endif

typedef struct {
    float z1;
    float z2;
} kx_biquad_state_t;

typedef struct {
    float    hr_bpm;          /**< Tracked live HR in BPM (0.0f if invalid) */
    float    spo2_pct;        /**< Tracked live spectral Ratio-of-Ratios SpO2 in % (0.0f if invalid) */
    float    pi_pct;          /**< Live Perfusion Index (%) = (Bandpass AC_rms / DC) * 100 */
    float    ir_dc;           /**< Current smoothed IR DC level */
    float    acf_corr;        /**< Spectral periodicity confidence (0.0..1.0) */
    float    red_ir_coh;      /**< Red-IR cross-spectral coherence at HR peak (0.0..1.0) */
    uint16_t last_ibi_ms;     /**< Most recent valid IBI in ms (0 if none) */
    uint8_t  valid_ibi_count; /**< Valid IBIs in the rolling live window (0..8) */
    uint8_t  sqi;             /**< Live Signal Quality Index (0..100) */
    bool     wearing;         /**< True when skin/finger contact detected */
    bool     hr_valid;        /**< True when wearing && !saturated && sqi >= 60 && HR tracker locked */
    bool     spo2_valid;      /**< True when wearing && !saturated && sqi >= 60 && tracked SpO2 valid */
    /* Extended diagnostics (appended for backwards compatibility) */
    float    red_dc;          /**< Current smoothed Red DC level */
    float    last_r_val;      /**< Latest in-phase Ratio-of-Ratios R (0.0f if invalid, for calibration) */
    uint16_t acc_dyn_mg;      /**< 3-axis high-pass dynamic wrist motion in mg */
    bool     saturated;       /**< True when MAX30102 ADC is near 18-bit ceiling */
    bool     motion_masked;   /**< True when ACC spectral masking suppressed a motion harmonic */
    bool     optical_unstable;/**< True when DC drift, Red/IR shift, PI spike, or ALC_OVF detected */
    float    spec_psr;        /**< Spectral Peak-to-Second-Peak Ratio (non-harmonic unimodality, >1.8 clean) */
} kx_dsp_live_vitals_t;

typedef struct {
    /* ACC accumulators (25 Hz) */
    uint16_t acc_count;
    float acc_enmo_sum_g;
    float acc_mag_sum_g;
    float acc_max_dyn_g;
    float acc_z_angle_sum_deg;
    float acc_angle_chg_sum_deg;
    float acc_activity_accum;
    float acc_prev_z_angle_deg;
    bool  acc_has_prev_angle;
    /* Bandpass filter state for actigraphy (0.25 - 2.5 Hz @ 25 Hz) */
    float acc_hp_prev_x;
    float acc_hp_prev_y;
    float acc_lp_y;
    /* 3-axis HPF (~0.54 Hz @ 25 Hz) for orientation-invariant & offset-free motion detection */
    float acc_grav_x;
    float acc_grav_y;
    float acc_grav_z;
    bool  acc_grav_inited;
    /* Quantized magnitudes (mg) for exact MAD calculation */
    uint16_t acc_mags_mg[KX_DSP_MAX_ACC_SAMPLES_PER_EPOCH];

    /* PPG accumulators (50 Hz) */
    uint32_t ppg_count;
    uint32_t ppg_clean_ac_count;
    double   ppg_ir_dc_sum;
    double   ppg_red_dc_sum;
    double   ppg_ir_ac_sq_sum;
    double   ppg_red_ac_sq_sum;
    float    ppg_ir_dc_ema;
    float    ppg_red_dc_ema;
    float    ppg_ir_dc_slow;
    float    ppg_red_dc_slow;
    float    ppg_ir_ac_prev1;
    float    ppg_ir_ac_prev2;
    float    ppg_ir_ac_env;
    /* 4th-order Butterworth Bandpass (2x HPF 0.60Hz + 2x LPF 3.50Hz @ 50Hz) */
    kx_biquad_state_t ppg_ir_hp1;
    kx_biquad_state_t ppg_ir_hp2;
    kx_biquad_state_t ppg_ir_lp1;
    kx_biquad_state_t ppg_ir_lp2;
    kx_biquad_state_t ppg_red_hp1;
    kx_biquad_state_t ppg_red_hp2;
    kx_biquad_state_t ppg_red_lp1;
    kx_biquad_state_t ppg_red_lp2;
    bool     ppg_filter_inited;
    uint32_t ppg_sample_index;
    double   ppg_last_peak_pos; /**< Sub-sample parabolic peak index within epoch */
    bool     ppg_has_last_peak;

    /* Valid IBIs (ms) detected inside this 30s epoch */
    uint16_t ibi_ms[KX_DSP_MAX_IBIS_PER_EPOCH];
    uint16_t ibi_count;

    /* Per-epoch spectral HR & SpO2 weighted accumulators (keeps 30s epoch consistent with live) */
    double   epoch_spec_hr_wsum;
    double   epoch_spec_hr_w;
    double   epoch_spec_spo2_wsum;
    double   epoch_spec_spo2_w;

    /* Continuous rolling state for live vitals, Cross-Spectral HR/SpO2 & ACC Fusion */
    uint16_t live_ibi_ring[KX_DSP_LIVE_IBI_WINDOW];
    uint8_t  live_ibi_head;
    uint8_t  live_ibi_count;
    uint32_t live_last_ir_raw;
    uint32_t live_last_red_raw;
    uint32_t live_since_beat_samples;
    uint16_t live_sat_cooldown;
    uint16_t live_optical_cooldown;
    uint16_t live_off_samples;
    uint8_t  live_warmup_skip;
    bool     live_saturated;
    bool     live_optical_unstable;
    bool     live_motion_masked;
    float    live_ir_ac_sq_ema;
    float    live_red_ac_sq_ema;
    float    live_pi_base_pct;
    float    live_r_base;
    float    live_acc_enmo_ema_g;
    float    live_acc_dyn_ema_g;  /**< 3-axis HPF dynamic acceleration EMA (g) */
    uint32_t live_ppg_samples;
    float    live_ir_bp_ring[KX_DSP_SPEC_WINDOW];
    float    live_red_bp_ring[KX_DSP_SPEC_WINDOW];
    float    live_work_ir[KX_DSP_SPEC_WINDOW];
    float    live_work_red[KX_DSP_SPEC_WINDOW];
    uint16_t live_bp_head;
    uint16_t live_bp_count;

    /* Rolling 5s 3-axis HPF acceleration buffers (25 Hz) for ACC Spectral Masking */
    float    live_acc_x_ring[KX_DSP_ACC_SPEC_WINDOW];
    float    live_acc_y_ring[KX_DSP_ACC_SPEC_WINDOW];
    float    live_acc_z_ring[KX_DSP_ACC_SPEC_WINDOW];
    float    live_work_acc[KX_DSP_ACC_SPEC_WINDOW];
    uint16_t live_acc_head;
    uint16_t live_acc_count;

    float    live_spec_hr;
    float    live_spec_conf;
    float    live_spec_psr;
    float    live_red_ir_coh;
    float    live_spec_spo2;
    float    live_spec_r_val;
    float    live_hr_tracked;
    float    live_hr_cand;
    float    live_hr_jump_cand;
    uint8_t  live_hr_hold_ticks;
    uint8_t  live_hr_jump_cnt;
    uint16_t live_hr_lock_ticks;
    float    live_hr_avg_ring[KX_DSP_HR_AVG_WINDOW];
    uint8_t  live_hr_avg_head;
    uint8_t  live_hr_avg_count;
    float    live_spo2_tracked;
    uint8_t  live_spo2_hold_ticks;
    float    live_spo2_avg_ring[KX_DSP_SPO2_AVG_WINDOW];
    uint8_t  live_spo2_avg_head;
    uint8_t  live_spo2_avg_count;

    /* Skin Temperature (TMP117 One-Shot) */
    float temp_c;
    bool  temp_valid;

    /* Artifact / Operational flags */
    bool buzzer_active;

#ifdef KX_DSP_ENABLE_TRACE
#define KX_DSP_TRACE_SPEC_BINS 124U
#define KX_DSP_TRACE_BPM_MIN   42U
    /* Compile-time optional stage trace (0 bytes RAM / 0 CPU overhead on ESP32 when undefined) */
    struct {
        float    ir_raw;
        float    red_raw;
        float    ir_dc_ema;
        float    ir_dc_slow;
        float    red_dc_ema;
        float    ir_raw_ac;       /**< Step 1: After DC baseline subtraction */
        float    red_raw_ac;
        float    ir_hp;           /**< Step 2: After 4th-order HPF (0.60 Hz) */
        float    red_hp;
        float    ir_bp;           /**< Step 3: After 4th-order LPF (3.50 Hz) bandpass */
        float    red_bp;
        float    ir_ring_in;      /**< Step 4: Value pushed into 5s spectral ring (0 when blanked) */
        float    red_ring_in;
        float    peak_thresh;     /**< Step 5: Adaptive time-domain peak threshold */
        uint8_t  peak_event;      /**< 0=none, 1=accepted_systolic_beat, 2=blocked_refractory_peak */
        bool     blanked;         /**< True when saturation or optical-leak blanked spectral input */
        bool     optical_unstable;
        bool     saturated;
        bool     spec_updated;    /**< True on samples where update_spectral_hr_spo2() ran */
    } trace_sample;

    struct {
        uint16_t window_n;
        float    p_ir[KX_DSP_TRACE_SPEC_BINS];           /**< Step 6a: IR-only Goertzel power */
        float    p_cross_raw[KX_DSP_TRACE_SPEC_BINS];    /**< Step 6b: Red*IR cross-spectrum BEFORE ACC mask */
        float    p_acc[KX_DSP_TRACE_SPEC_BINS];          /**< Step 6c: 3-axis ACC motion spectrum */
        float    p_cross_masked[KX_DSP_TRACE_SPEC_BINS]; /**< Step 6d: Cross-spectrum AFTER ACC mask */
        float    cohs[KX_DSP_TRACE_SPEC_BINS];           /**< Red-IR phase coherence per BPM bin */
        float    exact_bpm;
        float    psr;
        float    conf;
        float    coh;
        float    acc_rms_g;
        bool     acc_mask_active;
        bool     good_hr_obs;
        uint16_t best_bpm;
        uint16_t second_bpm;      /**< Strongest non-harmonic competing peak BPM (0 if none) */
    } trace_spec;
    bool trace_spec_valid;
#endif
} kx_dsp_epoch_ctx_t;

void kx_dsp_epoch_init(kx_dsp_epoch_ctx_t *ctx);
void kx_dsp_epoch_reset(kx_dsp_epoch_ctx_t *ctx);
/** Clear live SpO2 rolling tracker for a fresh dedicated SpO2 measurement */
void kx_dsp_reset_live_spo2(kx_dsp_epoch_ctx_t *ctx);

/** Feed one ACC sample (25 Hz, units: g). Skipped & flagged if buzzer_blanked=true. */
void kx_dsp_feed_acc(kx_dsp_epoch_ctx_t *ctx, float ax_g, float ay_g, float az_g,
                     bool buzzer_blanked);

/** Feed one PPG Red+IR sample (50 Hz, raw ADC counts). Skipped & flagged if buzzer_blanked=true. */
void kx_dsp_feed_ppg(kx_dsp_epoch_ctx_t *ctx, uint32_t red, uint32_t ir,
                     bool buzzer_blanked);

/** Flag MAX30102 hardware ALC_OVF (Ambient Light Cancellation Overflow) to freeze HR/SpO2 updates. */
void kx_dsp_flag_ambient_ovf(kx_dsp_epoch_ctx_t *ctx);

/** Feed latest TMP117 skin temperature sample (degC). */
void kx_dsp_feed_temp(kx_dsp_epoch_ctx_t *ctx, float temp_c);

/** Check current wearing status based on accumulated IR DC level (for 30s epoch) */
bool kx_dsp_is_wearing(const kx_dsp_epoch_ctx_t *ctx);

/** Check instantaneous wearing status from latest raw IR & EMA (for prompt off-wrist detection) */
bool kx_dsp_is_wearing_instant(const kx_dsp_epoch_ctx_t *ctx);

/**
 * @brief Non-destructive live vitals snapshot (HR, SpO2, PI, SQI) from rolling PPG/ACC state.
 *        Safe to call every 0.5-2s in ACTIVE_UI or Bring-up CLI without resetting the 30s epoch.
 */
void kx_dsp_get_live_vitals(const kx_dsp_epoch_ctx_t *ctx, kx_dsp_live_vitals_t *out);

/**
 * @brief Finalize the current 30s window into a CRC-16 signed kx_epoch_record_t (32B)
 *        and reset epoch accumulators while preserving continuous IIR filter & tracker state.
 */
void kx_dsp_finalize_epoch(kx_dsp_epoch_ctx_t *ctx,
                           uint32_t epoch_ts,
                           bool in_sleep_mode,
                           kx_epoch_record_t *out_rec);

#ifdef __cplusplus
}
#endif
