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
#define KX_DSP_WEARING_IR_THRESHOLD      20000.0f
#define KX_DSP_SQI_VALID_THRESHOLD       60U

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
    /* Quantized magnitudes (mg) for exact MAD calculation */
    uint16_t acc_mags_mg[KX_DSP_MAX_ACC_SAMPLES_PER_EPOCH];

    /* PPG accumulators (50 Hz) */
    uint32_t ppg_count;
    double   ppg_ir_dc_sum;
    double   ppg_red_dc_sum;
    double   ppg_ir_ac_sq_sum;
    double   ppg_red_ac_sq_sum;
    float    ppg_ir_dc_ema;
    float    ppg_red_dc_ema;
    float    ppg_ir_ac_smooth;
    float    ppg_ir_ac_prev1;
    float    ppg_ir_ac_prev2;
    float    ppg_ir_ac_env;
    bool     ppg_filter_inited;
    uint32_t ppg_sample_index;
    uint32_t ppg_last_peak_idx;
    bool     ppg_has_last_peak;

    /* Valid IBIs (ms) detected inside this 30s epoch */
    uint16_t ibi_ms[KX_DSP_MAX_IBIS_PER_EPOCH];
    uint16_t ibi_count;

    /* Skin Temperature (TMP117 One-Shot) */
    float temp_c;
    bool  temp_valid;

    /* Artifact / Operational flags */
    bool buzzer_active;
} kx_dsp_epoch_ctx_t;

void kx_dsp_epoch_init(kx_dsp_epoch_ctx_t *ctx);
void kx_dsp_epoch_reset(kx_dsp_epoch_ctx_t *ctx);

/** Feed one ACC sample (25 Hz, units: g). Skipped & flagged if buzzer_blanked=true. */
void kx_dsp_feed_acc(kx_dsp_epoch_ctx_t *ctx, float ax_g, float ay_g, float az_g,
                     bool buzzer_blanked);

/** Feed one PPG Red+IR sample (50 Hz, raw ADC counts). Skipped & flagged if buzzer_blanked=true. */
void kx_dsp_feed_ppg(kx_dsp_epoch_ctx_t *ctx, uint32_t red, uint32_t ir,
                     bool buzzer_blanked);

/** Feed latest TMP117 skin temperature sample (degC). */
void kx_dsp_feed_temp(kx_dsp_epoch_ctx_t *ctx, float temp_c);

/** Check current wearing status based on accumulated IR DC level */
bool kx_dsp_is_wearing(const kx_dsp_epoch_ctx_t *ctx);

/**
 * @brief Finalize the current 30s window into a CRC-16 signed kx_epoch_record_t (32B)
 *        and reset epoch accumulators while preserving continuous IIR filter state.
 */
void kx_dsp_finalize_epoch(kx_dsp_epoch_ctx_t *ctx,
                           uint32_t epoch_ts,
                           bool in_sleep_mode,
                           kx_epoch_record_t *out_rec);

#ifdef __cplusplus
}
#endif
