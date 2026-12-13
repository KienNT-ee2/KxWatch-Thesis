#include "kx_dsp.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static uint16_t clamp_u16(double val) {
    if (val <= 0.0) return 0U;
    if (val >= 65534.0) return 65534U; /* Reserve 0xFFFF for sentinel */
    return (uint16_t)(val + 0.5);
}

static int16_t clamp_i16(double val, int16_t lo, int16_t hi) {
    if (val < (double)lo) return lo;
    if (val > (double)hi) return hi;
    return (int16_t)((val >= 0.0) ? (val + 0.5) : (val - 0.5));
}

void kx_dsp_epoch_init(kx_dsp_epoch_ctx_t *ctx) {
    if (ctx == NULL) return;
    memset(ctx, 0, sizeof(*ctx));
}

void kx_dsp_epoch_reset(kx_dsp_epoch_ctx_t *ctx) {
    if (ctx == NULL) return;
    /* Preserve continuous PPG DC/AC filter state across epoch boundaries */
    float ir_dc_ema = ctx->ppg_ir_dc_ema;
    float red_dc_ema = ctx->ppg_red_dc_ema;
    float ir_ac_env = ctx->ppg_ir_ac_env;
    bool  ppg_init = ctx->ppg_filter_inited;
    float hp_x = ctx->acc_hp_prev_x;
    float hp_y = ctx->acc_hp_prev_y;
    float lp_y = ctx->acc_lp_y;

    memset(ctx, 0, sizeof(*ctx));
    ctx->ppg_ir_dc_ema = ir_dc_ema;
    ctx->ppg_red_dc_ema = red_dc_ema;
    ctx->ppg_ir_ac_env = ir_ac_env;
    ctx->ppg_filter_inited = ppg_init;
    ctx->acc_hp_prev_x = hp_x;
    ctx->acc_hp_prev_y = hp_y;
    ctx->acc_lp_y = lp_y;
}

void kx_dsp_feed_acc(kx_dsp_epoch_ctx_t *ctx, float ax_g, float ay_g, float az_g,
                     bool buzzer_blanked) {
    if (ctx == NULL) return;
    if (buzzer_blanked) {
        ctx->buzzer_active = true;
        return;
    }

    float mag = sqrtf(ax_g * ax_g + ay_g * ay_g + az_g * az_g);
    float dyn = fabsf(mag - 1.0f);
    float enmo = (mag > 1.0f) ? (mag - 1.0f) : 0.0f;

    if (ctx->acc_count < KX_DSP_MAX_ACC_SAMPLES_PER_EPOCH) {
        ctx->acc_mags_mg[ctx->acc_count] = clamp_u16((double)mag * 1000.0);
    }
    ctx->acc_count++;
    ctx->acc_enmo_sum_g += enmo;
    ctx->acc_mag_sum_g += mag;
    if (dyn > ctx->acc_max_dyn_g) {
        ctx->acc_max_dyn_g = dyn;
    }

    /* 1st-order Bandpass ~0.25 Hz - 2.5 Hz @ 25 Hz for actigraphy activity_cnt */
    float x = mag - 1.0f;
    float hp = 0.94f * (ctx->acc_hp_prev_y + x - ctx->acc_hp_prev_x);
    ctx->acc_hp_prev_x = x;
    ctx->acc_hp_prev_y = hp;
    ctx->acc_lp_y = ctx->acc_lp_y + 0.38f * (hp - ctx->acc_lp_y);
    float bp_abs = fabsf(ctx->acc_lp_y);
    if (bp_abs > 0.015f) {
        ctx->acc_activity_accum += (bp_abs - 0.015f) * 100.0f;
    }

    /* Wrist Z-angle (van Hees / Walch): atan2(az, sqrt(ax^2 + ay^2)) in degrees */
    float horiz = sqrtf(ax_g * ax_g + ay_g * ay_g);
    float z_deg = atan2f(az_g, horiz) * (float)(180.0 / M_PI);
    ctx->acc_z_angle_sum_deg += z_deg;

    /* Measure posture angle change at ~1 Hz cadence (every 25 samples) to reject vibration */
    if ((ctx->acc_count % 25U) == 1U) {
        if (ctx->acc_has_prev_angle) {
            ctx->acc_angle_chg_sum_deg += fabsf(z_deg - ctx->acc_prev_z_angle_deg);
        }
        ctx->acc_prev_z_angle_deg = z_deg;
        ctx->acc_has_prev_angle = true;
    }
}

void kx_dsp_feed_ppg(kx_dsp_epoch_ctx_t *ctx, uint32_t red, uint32_t ir,
                     bool buzzer_blanked) {
    if (ctx == NULL) return;
    if (buzzer_blanked) {
        ctx->buzzer_active = true;
        return;
    }

    float f_ir = (float)ir;
    float f_red = (float)red;

    if (!ctx->ppg_filter_inited) {
        ctx->ppg_ir_dc_ema = f_ir;
        ctx->ppg_red_dc_ema = f_red;
        ctx->ppg_ir_ac_env = 200.0f;
        ctx->ppg_filter_inited = true;
    } else {
        /* Slow DC baseline tracker (~0.3 Hz @ 50 Hz) */
        ctx->ppg_ir_dc_ema += 0.04f * (f_ir - ctx->ppg_ir_dc_ema);
        ctx->ppg_red_dc_ema += 0.04f * (f_red - ctx->ppg_red_dc_ema);
    }

    float ir_ac = f_ir - ctx->ppg_ir_dc_ema;
    float red_ac = f_red - ctx->ppg_red_dc_ema;

    ctx->ppg_count++;
    ctx->ppg_ir_dc_sum += (double)f_ir;
    ctx->ppg_red_dc_sum += (double)f_red;
    ctx->ppg_ir_ac_sq_sum += (double)ir_ac * (double)ir_ac;
    ctx->ppg_red_ac_sq_sum += (double)red_ac * (double)red_ac;

    /* Smooth AC signal for clean systolic peak detection */
    float smooth = ctx->ppg_ir_ac_smooth + 0.35f * (ir_ac - ctx->ppg_ir_ac_smooth);
    float abs_ac = fabsf(smooth);
    if (abs_ac > ctx->ppg_ir_ac_env) {
        ctx->ppg_ir_ac_env += 0.25f * (abs_ac - ctx->ppg_ir_ac_env);
    } else {
        ctx->ppg_ir_ac_env += 0.01f * (abs_ac - ctx->ppg_ir_ac_env);
    }

    /* Local maximum detection at prev1 with adaptive threshold & refractory (300 ms = 15 samples) */
    float peak_thresh = 0.35f * ctx->ppg_ir_ac_env;
    if (peak_thresh < 40.0f) peak_thresh = 40.0f;

    if (ctx->ppg_sample_index >= 2U &&
        f_ir >= KX_DSP_WEARING_IR_THRESHOLD &&
        ctx->ppg_ir_ac_prev1 > ctx->ppg_ir_ac_prev2 &&
        ctx->ppg_ir_ac_prev1 >= smooth &&
        ctx->ppg_ir_ac_prev1 > peak_thresh) {

        uint32_t peak_idx = ctx->ppg_sample_index - 1U;
        if (ctx->ppg_has_last_peak) {
            uint32_t diff_samples = peak_idx - ctx->ppg_last_peak_idx;
            if (diff_samples >= 15U) { /* >= 300 ms refractory (max 200 bpm) */
                uint32_t ibi_ms = diff_samples * 20U; /* 50 Hz -> 20 ms/sample */
                if (ibi_ms >= 300U && ibi_ms <= 1800U) { /* 33..200 bpm */
                    if (ctx->ibi_count < KX_DSP_MAX_IBIS_PER_EPOCH) {
                        ctx->ibi_ms[ctx->ibi_count++] = (uint16_t)ibi_ms;
                    }
                }
                ctx->ppg_last_peak_idx = peak_idx;
            }
        } else {
            ctx->ppg_last_peak_idx = peak_idx;
            ctx->ppg_has_last_peak = true;
        }
    }

    ctx->ppg_ir_ac_prev2 = ctx->ppg_ir_ac_prev1;
    ctx->ppg_ir_ac_prev1 = smooth;
    ctx->ppg_sample_index++;
}

void kx_dsp_feed_temp(kx_dsp_epoch_ctx_t *ctx, float temp_c) {
    if (ctx == NULL) return;
    if (temp_c > 10.0f && temp_c < 50.0f) {
        ctx->temp_c = temp_c;
        ctx->temp_valid = true;
    }
}

bool kx_dsp_is_wearing(const kx_dsp_epoch_ctx_t *ctx) {
    if (ctx == NULL || ctx->ppg_count == 0) return false;
    double mean_ir = ctx->ppg_ir_dc_sum / (double)ctx->ppg_count;
    return (mean_ir >= (double)KX_DSP_WEARING_IR_THRESHOLD);
}

void kx_dsp_finalize_epoch(kx_dsp_epoch_ctx_t *ctx,
                           uint32_t epoch_ts,
                           bool in_sleep_mode,
                           kx_epoch_record_t *out_rec) {
    if (ctx == NULL || out_rec == NULL) return;

    memset(out_rec, 0, sizeof(*out_rec));
    out_rec->epoch_ts = epoch_ts;
    out_rec->hr_mean_x10 = KX_INVALID_U16;
    out_rec->hr_std_x10 = KX_INVALID_U16;
    out_rec->rmssd_ms_x10 = KX_INVALID_U16;
    out_rec->spo2_mean_x10 = KX_INVALID_U16;
    out_rec->temp_c_x100 = KX_INVALID_I16;

    uint8_t flags = 0;
    if (in_sleep_mode) flags |= KX_FLAG_SLEEP_MODE;
    if (ctx->buzzer_active) flags |= KX_FLAG_BUZZER_ACTIVE;

    /* --- 1. ACC features --- */
    uint16_t acc_enmo_mg = 0;
    if (ctx->acc_count > 0) {
        double mean_enmo_g = (double)ctx->acc_enmo_sum_g / (double)ctx->acc_count;
        acc_enmo_mg = clamp_u16(mean_enmo_g * 1000.0);
        out_rec->acc_enmo_mg = acc_enmo_mg;

        /* Exact MAD = mean(|mag_i - mean(mag)|) */
        double mean_mag_mg = ((double)ctx->acc_mag_sum_g / (double)ctx->acc_count) * 1000.0;
        uint16_t stored = (ctx->acc_count < KX_DSP_MAX_ACC_SAMPLES_PER_EPOCH)
                              ? ctx->acc_count
                              : KX_DSP_MAX_ACC_SAMPLES_PER_EPOCH;
        double mad_sum = 0.0;
        for (uint16_t i = 0; i < stored; i++) {
            mad_sum += fabs((double)ctx->acc_mags_mg[i] - mean_mag_mg);
        }
        out_rec->acc_mad_mg = clamp_u16(mad_sum / (double)stored);

        out_rec->acc_activity_cnt = clamp_u16((double)ctx->acc_activity_accum);
        double mean_z_deg = (double)ctx->acc_z_angle_sum_deg / (double)ctx->acc_count;
        out_rec->acc_z_angle_x10 = clamp_i16(mean_z_deg * 10.0, -900, 900);
        out_rec->acc_angle_chg_x10 = clamp_u16((double)ctx->acc_angle_chg_sum_deg * 10.0);

        double max_g_x100 = (double)ctx->acc_max_dyn_g * 100.0;
        out_rec->acc_max_g_x100 = (max_g_x100 >= 255.0) ? 255U : (uint8_t)(max_g_x100 + 0.5);

        if (acc_enmo_mg > 120U) {
            flags |= KX_FLAG_MOTION_ARTIFACT;
        }
    }

    /* --- 2. Skin Temperature (TMP117) --- */
    if (ctx->temp_valid) {
        out_rec->temp_c_x100 = clamp_i16((double)ctx->temp_c * 100.0, -4000, 8500);
        flags |= KX_FLAG_TEMP_VALID;
    }

    /* --- 3. PPG, HR, RMSSD, SpO2, SQI --- */
    bool wearing = kx_dsp_is_wearing(ctx);
    if (wearing) {
        flags |= KX_FLAG_WEARING;
    }

    uint8_t sqi = 0;
    if (wearing && ctx->ppg_count > 50U) {
        double mean_ir = ctx->ppg_ir_dc_sum / (double)ctx->ppg_count;
        double mean_red = ctx->ppg_red_dc_sum / (double)ctx->ppg_count;
        double rms_ir = sqrt(ctx->ppg_ir_ac_sq_sum / (double)ctx->ppg_count);
        double rms_red = sqrt(ctx->ppg_red_ac_sq_sum / (double)ctx->ppg_count);

        /* Compute SQI (0..100) from perfusion index, beat count, and motion artifact */
        double pi_pct = (mean_ir > 1.0) ? ((rms_ir / mean_ir) * 100.0) : 0.0;
        int score = 40;
        if (pi_pct >= 0.08 && pi_pct <= 12.0) score += 25;
        else if (pi_pct >= 0.03) score += 10;

        if (ctx->ibi_count >= 10U) score += 25;
        else if (ctx->ibi_count >= 4U) score += 15;

        if (acc_enmo_mg < 40U) score += 10;
        else if (acc_enmo_mg > 120U) score -= 25;
        if (ctx->buzzer_active) score -= 20;

        if (score < 0) score = 0;
        if (score > 100) score = 100;
        sqi = (uint8_t)score;

        out_rec->ibi_count = ctx->ibi_count;

        if (sqi >= KX_DSP_SQI_VALID_THRESHOLD && ctx->ibi_count >= 3U) {
            /* Compute HR mean & std from IBIs */
            double hr_sum = 0.0;
            double hrs[KX_DSP_MAX_IBIS_PER_EPOCH];
            for (uint16_t i = 0; i < ctx->ibi_count; i++) {
                hrs[i] = 60000.0 / (double)ctx->ibi_ms[i];
                hr_sum += hrs[i];
            }
            double hr_mean = hr_sum / (double)ctx->ibi_count;
            double var_sum = 0.0;
            for (uint16_t i = 0; i < ctx->ibi_count; i++) {
                double d = hrs[i] - hr_mean;
                var_sum += d * d;
            }
            double hr_std = sqrt(var_sum / (double)ctx->ibi_count);

            out_rec->hr_mean_x10 = clamp_u16(hr_mean * 10.0);
            out_rec->hr_std_x10 = clamp_u16(hr_std * 10.0);
            flags |= KX_FLAG_HR_VALID;

            /* RMSSD valid when ibi_count >= 10 and sqi >= 60 (per docs/03 spec) */
            if (ctx->ibi_count >= 10U) {
                double diff_sq_sum = 0.0;
                uint16_t valid_pairs = 0;
                for (uint16_t i = 1; i < ctx->ibi_count; i++) {
                    double d = (double)ctx->ibi_ms[i] - (double)ctx->ibi_ms[i - 1];
                    if (fabs(d) < 350.0) { /* Reject ectopic/missed-beat jumps */
                        diff_sq_sum += d * d;
                        valid_pairs++;
                    }
                }
                if (valid_pairs >= 5U) {
                    double rmssd = sqrt(diff_sq_sum / (double)valid_pairs);
                    out_rec->rmssd_ms_x10 = clamp_u16(rmssd * 10.0);
                }
            }
        }

        /* SpO2 via Ratio-of-Ratios R = (AC_red/DC_red) / (AC_ir/DC_ir) */
        if (sqi >= KX_DSP_SQI_VALID_THRESHOLD && mean_red > 1000.0 && rms_ir > 5.0) {
            double r_val = (rms_red / mean_red) / (rms_ir / mean_ir);
            double spo2 = 110.0 - 25.0 * r_val;
            if (spo2 >= 70.0 && spo2 <= 100.0) {
                out_rec->spo2_mean_x10 = clamp_u16(spo2 * 10.0);
                flags |= KX_FLAG_SPO2_VALID;
            }
        }
    }

    out_rec->ppg_sqi = sqi;
    out_rec->flags = flags;
    kx_epoch_record_finalize_crc(out_rec);

    kx_dsp_epoch_reset(ctx);
}
