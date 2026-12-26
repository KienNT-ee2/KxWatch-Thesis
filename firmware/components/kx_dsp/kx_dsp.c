#include "kx_dsp.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* 4th-order Butterworth Bandpass (2 cascaded 2nd-order sections @ fs = 50 Hz):
 * HPF fc = 0.72 Hz (-10 dB @ 36 BPM / -6.5 dB @ 42 BPM respiratory drift; flat >= 55 BPM)
 * LPF fc = 3.50 Hz (preserves 2nd harmonic up to 105 BPM HR, -33 dB @ 10 Hz)
 */
#define PPG_HP_B0   0.93802422f
#define PPG_HP_B1  -1.87604844f
#define PPG_HP_B2   0.93802422f
#define PPG_HP_A1  -1.87220375f
#define PPG_HP_A2   0.87989314f

#define PPG_LP_B0   0.03657484f
#define PPG_LP_B1   0.07314967f
#define PPG_LP_B2   0.03657484f
#define PPG_LP_A1  -1.39089527f
#define PPG_LP_A2   0.53719462f

/* Cross-Spectral HR search grid: 42 .. 165 BPM (1.0 BPM resolution, parabolic refined) */
#define SPEC_BPM_MIN  42U
#define SPEC_BPM_MAX  165U
#define SPEC_BINS     (SPEC_BPM_MAX - SPEC_BPM_MIN + 1U) /* 124 bins */

/* 3-axis dynamic acceleration thresholds (g, after 0.54 Hz HPF) */
#define ACC_MILD_MOTION_G     0.038f  /* Catch subtle 38..55 mg wrist tremor (Subject 2 had 40.6 mg) */
#define ACC_HEAVY_MOTION_G    0.140f
#define ACC_SPEC_MASK_RMS_G   0.020f  /* Start ACC spectral masking earlier at 20 mg */

/* Precomputed Goertzel cos/sin LUTs for 50 Hz PPG and 25 Hz ACC (computed once) */
static bool  s_lut_ready = false;
static float s_ppg_cw[SPEC_BINS];
static float s_ppg_sw[SPEC_BINS];
static float s_acc_cw[SPEC_BINS];
static float s_acc_sw[SPEC_BINS];

static void ensure_goertzel_lut(void) {
    if (s_lut_ready) return;
    for (uint16_t b = 0; b < SPEC_BINS; b++) {
        float hz = (float)(SPEC_BPM_MIN + b) / 60.0f;
        float om_ppg = (float)(2.0 * M_PI) * hz / 50.0f;
        float om_acc = (float)(2.0 * M_PI) * hz / 25.0f;
        s_ppg_cw[b] = cosf(om_ppg);
        s_ppg_sw[b] = sinf(om_ppg);
        s_acc_cw[b] = cosf(om_acc);
        s_acc_sw[b] = sinf(om_acc);
    }
    s_lut_ready = true;
}

static float compute_median_ibi_hr(const uint16_t *ring, uint8_t n, float *out_spread);

static float biquad_step(kx_biquad_state_t *st, float x,
                         float b0, float b1, float b2, float a1, float a2) {
    float y = b0 * x + st->z1;
    st->z1 = b1 * x - a1 * y + st->z2;
    st->z2 = b2 * x - a2 * y;
    return y;
}

static void reset_ppg_bandpass(kx_dsp_epoch_ctx_t *ctx) {
    memset(&ctx->ppg_ir_hp1, 0, sizeof(ctx->ppg_ir_hp1));
    memset(&ctx->ppg_ir_hp2, 0, sizeof(ctx->ppg_ir_hp2));
    memset(&ctx->ppg_ir_lp1, 0, sizeof(ctx->ppg_ir_lp1));
    memset(&ctx->ppg_ir_lp2, 0, sizeof(ctx->ppg_ir_lp2));
    memset(&ctx->ppg_red_hp1, 0, sizeof(ctx->ppg_red_hp1));
    memset(&ctx->ppg_red_hp2, 0, sizeof(ctx->ppg_red_hp2));
    memset(&ctx->ppg_red_lp1, 0, sizeof(ctx->ppg_red_lp1));
    memset(&ctx->ppg_red_lp2, 0, sizeof(ctx->ppg_red_lp2));
    ctx->ppg_ir_ac_prev1 = 0.0f;
    ctx->ppg_ir_ac_prev2 = 0.0f;
    ctx->ppg_ir_ac_env = 40.0f;
    ctx->ppg_has_last_peak = false;
}

static void reset_live_ppg_trackers(kx_dsp_epoch_ctx_t *ctx, bool clear_trackers) {
    ctx->live_ibi_count = 0U;
    ctx->live_ibi_head = 0U;
    ctx->live_ir_ac_sq_ema = 0.0f;
    ctx->live_red_ac_sq_ema = 0.0f;
    ctx->live_bp_head = 0U;
    ctx->live_bp_count = 0U;
    ctx->live_warmup_skip = 10U; /* Skip 0.2s IIR HPF startup transient before feeding spectral ring */
    ctx->live_spec_hr = 0.0f;
    ctx->live_spec_conf = 0.0f;
    ctx->live_spec_psr = 0.0f;
    ctx->live_red_ir_coh = 0.0f;
    ctx->live_spec_spo2 = 0.0f;
    ctx->live_spec_r_val = 0.0f;
    ctx->live_motion_masked = false;
    if (clear_trackers) {
        ctx->live_hr_tracked = 0.0f;
        ctx->live_hr_cand = 0.0f;
        ctx->live_hr_jump_cand = 0.0f;
        ctx->live_hr_hold_ticks = 0U;
        ctx->live_hr_jump_cnt = 0U;
        ctx->live_hr_lock_ticks = 0U;
        ctx->live_hr_avg_head = 0U;
        ctx->live_hr_avg_count = 0U;
        ctx->live_spo2_tracked = 0.0f;
        ctx->live_spo2_hold_ticks = 0U;
        ctx->live_spo2_avg_head = 0U;
        ctx->live_spo2_avg_count = 0U;
        ctx->live_pi_base_pct = 0.0f;
        ctx->live_r_base = 0.0f;
        ctx->live_saturated = false;
        ctx->live_sat_cooldown = 0U;
        ctx->live_optical_unstable = false;
        ctx->live_optical_cooldown = 0U;
    }
}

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

static double spo2_from_r(double r_val) {
    if (r_val <= 0.05 || r_val >= 2.2) {
        return -1.0;
    }
    double spo2 = KX_SPO2_CAL_A * r_val * r_val + KX_SPO2_CAL_B * r_val + KX_SPO2_CAL_C;
    if (spo2 > 100.0 && spo2 <= 101.5) {
        spo2 = 100.0; /* Slight calibration overshoot at very high saturation */
    }
    return spo2;
}

static void push_avg_ring(float *ring, uint8_t cap, uint8_t *head, uint8_t *count, float val) {
    ring[*head] = val;
    *head = (uint8_t)((*head + 1U) % cap);
    if (*count < cap) {
        (*count)++;
    }
}

/**
 * Compute trimmed rolling average over the last N readings:
 * - For count >= 4: drops the single min and max outlier, averages the rest (smooth + spike-proof).
 * - For count 1..3: returns direct arithmetic mean (zero extra initial lock delay).
 */
static float compute_trimmed_mean(const float *ring, uint8_t count) {
    if (count == 0U) return 0.0f;
    float sum = 0.0f;
    float vmin = ring[0];
    float vmax = ring[0];
    for (uint8_t i = 0; i < count; i++) {
        float v = ring[i];
        sum += v;
        if (v < vmin) vmin = v;
        if (v > vmax) vmax = v;
    }
    if (count >= 4U) {
        return (sum - vmin - vmax) / (float)(count - 2U);
    }
    return sum / (float)count;
}

/**
 * Unwrap ring buffer into dst[0..n-1], apply linear detrending (removes contact settling drift
 * immediately for fast lock), perform 2-pass robust Winsorizing (rejects motion twitch spikes),
 * apply Hann window, and normalize to unit L2 energy.
 * Returns pre-normalization L2 norm (scales linearly with AC amplitude -> preserves Red/IR R ratio).
 */
static float prepare_windowed_channel(const float *ring, uint16_t head, uint16_t n, float *dst) {
    uint16_t start = (n < KX_DSP_SPEC_WINDOW) ? 0U : head;
    double sum_y = 0.0;
    for (uint16_t i = 0; i < n; i++) {
        float v = ring[(start + i) % KX_DSP_SPEC_WINDOW];
        dst[i] = v;
        sum_y += (double)v;
    }
    double mean_y = sum_y / (double)n;
    double mid_x = 0.5 * (double)(n - 1U);

    /* Linear detrend: eliminates slow DC/pressure ramp during first 2 seconds of wrist contact */
    double s_xy = 0.0;
    double s_xx = 0.0;
    for (uint16_t i = 0; i < n; i++) {
        double dx = (double)i - mid_x;
        double dy = (double)dst[i] - mean_y;
        s_xy += dx * dy;
        s_xx += dx * dx;
    }
    double slope = (s_xx > 1e-9) ? (s_xy / s_xx) : 0.0;

    double mad1 = 0.0;
    for (uint16_t i = 0; i < n; i++) {
        double dx = (double)i - mid_x;
        dst[i] = (float)((double)dst[i] - (mean_y + slope * dx));
        mad1 += (double)fabsf(dst[i]);
    }
    mad1 /= (double)n;
    if (mad1 < 0.8) { /* Below ~0.8 count ADC floor */
        return 0.0f;
    }

    /* Pass 1 clip at 3.5 * MAD1 to suppress sudden motion spikes */
    float clip1 = (float)(3.5 * mad1);
    double sum2 = 0.0;
    for (uint16_t i = 0; i < n; i++) {
        if (dst[i] > clip1) dst[i] = clip1;
        else if (dst[i] < -clip1) dst[i] = -clip1;
        sum2 += (double)dst[i];
    }
    float mean2 = (float)(sum2 / (double)n);

    double mad2 = 0.0;
    for (uint16_t i = 0; i < n; i++) {
        dst[i] -= mean2;
        mad2 += (double)fabsf(dst[i]);
    }
    mad2 /= (double)n;
    if (mad2 < 0.6) {
        return 0.0f;
    }

    /* Pass 2 clip at 3.0 * MAD2 + Hann window + unit L2 energy normalization */
    float clip2 = (float)(3.0 * mad2);
    float inv_nm1 = (n > 1U) ? ((float)(2.0 * M_PI) / (float)(n - 1U)) : 0.0f;
    double energy = 0.0;
    for (uint16_t i = 0; i < n; i++) {
        float v = dst[i];
        if (v > clip2) v = clip2;
        else if (v < -clip2) v = -clip2;
        float w = 0.5f * (1.0f - cosf(inv_nm1 * (float)i));
        v *= w;
        dst[i] = v;
        energy += (double)v * (double)v;
    }

    float norm = (float)sqrt(energy);
    if (norm < 1e-3f) {
        return 0.0f;
    }
    float inv_norm = 1.0f / norm;
    for (uint16_t i = 0; i < n; i++) {
        dst[i] *= inv_norm;
    }
    return norm;
}

/**
 * Compute 3-axis ACC dynamic spectrum over the last n_acc samples (25 Hz) matching PPG window.
 * Returns window 3-axis dynamic RMS (g). If >= ACC_SPEC_MASK_RMS_G, populates p_acc[0..SPEC_BINS-1].
 */
static float compute_acc_spectrum(kx_dsp_epoch_ctx_t *ctx, uint16_t n_ppg, float *p_acc) {
    uint16_t target_acc = (uint16_t)((n_ppg + 1U) / 2U); /* 25 Hz vs 50 Hz */
    if (target_acc > KX_DSP_ACC_SPEC_WINDOW) target_acc = KX_DSP_ACC_SPEC_WINDOW;
    uint16_t n_acc = (ctx->live_acc_count < target_acc) ? ctx->live_acc_count : target_acc;
    if (n_acc < 45U) {
        return 0.0f;
    }

    uint16_t start = (uint16_t)((ctx->live_acc_head + KX_DSP_ACC_SPEC_WINDOW - n_acc) %
                                KX_DSP_ACC_SPEC_WINDOW);

    /* Compute 3-axis dynamic RMS first (cheap early exit when wrist is still) */
    double sq_sum = 0.0;
    for (uint16_t i = 0; i < n_acc; i++) {
        uint16_t idx = (uint16_t)((start + i) % KX_DSP_ACC_SPEC_WINDOW);
        float ax = ctx->live_acc_x_ring[idx];
        float ay = ctx->live_acc_y_ring[idx];
        float az = ctx->live_acc_z_ring[idx];
        sq_sum += (double)ax * ax + (double)ay * ay + (double)az * az;
    }
    float rms_g = (float)sqrt(sq_sum / (double)n_acc);
    if (rms_g < ACC_SPEC_MASK_RMS_G) {
        return rms_g;
    }

    memset(p_acc, 0, sizeof(float) * SPEC_BINS);
    float inv_nm1 = (n_acc > 1U) ? ((float)(2.0 * M_PI) / (float)(n_acc - 1U)) : 0.0f;
    const float *rings[3] = {
        ctx->live_acc_x_ring,
        ctx->live_acc_y_ring,
        ctx->live_acc_z_ring,
    };

    for (uint8_t axis = 0; axis < 3U; axis++) {
        const float *ring = rings[axis];
        double mean = 0.0;
        for (uint16_t i = 0; i < n_acc; i++) {
            float v = ring[(start + i) % KX_DSP_ACC_SPEC_WINDOW];
            ctx->live_work_acc[i] = v;
            mean += (double)v;
        }
        float fmean = (float)(mean / (double)n_acc);
        for (uint16_t i = 0; i < n_acc; i++) {
            float w = 0.5f * (1.0f - cosf(inv_nm1 * (float)i));
            ctx->live_work_acc[i] = (ctx->live_work_acc[i] - fmean) * w;
        }

        const float *wa = ctx->live_work_acc;
        for (uint16_t b = 0; b < SPEC_BINS; b++) {
            float cw = s_acc_cw[b];
            float sw = s_acc_sw[b];
            float coeff = 2.0f * cw;
            float s1 = 0.0f, s2 = 0.0f;
            for (uint16_t i = 0; i < n_acc; i++) {
                float s0 = wa[i] + coeff * s1 - s2;
                s2 = s1;
                s1 = s0;
            }
            float re = s1 - s2 * cw;
            float im = s2 * sw;
            p_acc[b] += re * re + im * im;
        }
    }
    return rms_g;
}

/**
 * Dual-Wavelength (IR + Red) Coherent Cross-Spectral HR & SpO2 Estimator
 * with 3-Axis ACC Spectral Masking and Fast-Lock Physiological Tracker.
 * Stack usage: ~1.5 KB (3x 124 floats) — safe for both dsp_epoch_task (8 KB) and bringup (4 KB).
 */
static void update_spectral_hr_spo2(kx_dsp_epoch_ctx_t *ctx) {
    ensure_goertzel_lut();

    uint16_t n = ctx->live_bp_count;
    if (n < KX_DSP_SPEC_MIN_WINDOW) { /* Require >= 1.8 s of bandpass PPG */
        ctx->live_spec_hr = 0.0f;
        ctx->live_spec_conf = 0.0f;
        ctx->live_spec_psr = 0.0f;
        ctx->live_red_ir_coh = 0.0f;
        ctx->live_spec_spo2 = 0.0f;
        ctx->live_motion_masked = false;
        return;
    }

    float norm_ir = prepare_windowed_channel(ctx->live_ir_bp_ring, ctx->live_bp_head, n, ctx->live_work_ir);
    float norm_red = prepare_windowed_channel(ctx->live_red_bp_ring, ctx->live_bp_head, n, ctx->live_work_red);
    if (norm_ir < 4.0f) {
        ctx->live_spec_hr = 0.0f;
        ctx->live_spec_conf = 0.0f;
        ctx->live_red_ir_coh = 0.0f;
        ctx->live_spec_spo2 = 0.0f;
        ctx->live_motion_masked = false;
        return;
    }

    /* Adaptive Red channel weighting for wrist PPG (Red 660 nm is weaker than IR 880 nm on wrist) */
    bool use_red = (norm_red >= 3.0f);
    float red_w = 0.0f;
    if (use_red) {
        red_w = (norm_red - 3.0f) / 18.0f;
        if (red_w < 0.25f) red_w = 0.25f;
        if (red_w > 1.0f)  red_w = 1.0f;
    }

    float p_cross[SPEC_BINS];
    float cohs[SPEC_BINS];
    float p_acc[SPEC_BINS];
    double total_power = 1e-12;

    const float *wi = ctx->live_work_ir;
    const float *wr = ctx->live_work_red;

    for (uint16_t b = 0; b < SPEC_BINS; b++) {
        float cw = s_ppg_cw[b];
        float sw = s_ppg_sw[b];
        float coeff = 2.0f * cw;

        float s1_i = 0.0f, s2_i = 0.0f;
        if (use_red) {
            float s1_r = 0.0f, s2_r = 0.0f;
            for (uint16_t i = 0; i < n; i++) {
                float s0_i = wi[i] + coeff * s1_i - s2_i;
                s2_i = s1_i;
                s1_i = s0_i;
                float s0_r = wr[i] + coeff * s1_r - s2_r;
                s2_r = s1_r;
                s1_r = s0_r;
            }
            float re_i = s1_i - s2_i * cw;
            float im_i = s2_i * sw;
            float re_r = s1_r - s2_r * cw;
            float im_r = s2_r * sw;
            float pi_v = re_i * re_i + im_i * im_i;
            float pr_v = re_r * re_r + im_r * im_r;
            float cp = re_i * re_r + im_i * im_r; /* In-phase Red*IR cross-spectrum */
            float denom = sqrtf(pi_v * pr_v) + 1e-9f;
            float coh = cp / denom;
            if (coh < 0.0f) coh = 0.0f;
            if (coh > 1.0f) coh = 1.0f;
            cohs[b] = coh;

            float p_dual = 0.40f * pi_v + 0.12f * pr_v + ((cp > 0.0f) ? cp : 0.0f);
            float p_ir_only = 1.40f * pi_v;
            float p_val = red_w * p_dual + (1.0f - red_w) * p_ir_only;
            p_cross[b] = p_val;
            total_power += (double)p_val;
#ifdef KX_DSP_ENABLE_TRACE
            ctx->trace_spec.p_ir[b] = pi_v;
            ctx->trace_spec.p_cross_raw[b] = p_val;
#endif
        } else {
            for (uint16_t i = 0; i < n; i++) {
                float s0_i = wi[i] + coeff * s1_i - s2_i;
                s2_i = s1_i;
                s1_i = s0_i;
            }
            float re_i = s1_i - s2_i * cw;
            float im_i = s2_i * sw;
            float pi_v = re_i * re_i + im_i * im_i;
            cohs[b] = 0.0f;
            p_cross[b] = 1.40f * pi_v;
            total_power += (double)p_cross[b];
#ifdef KX_DSP_ENABLE_TRACE
            ctx->trace_spec.p_ir[b] = pi_v;
            ctx->trace_spec.p_cross_raw[b] = p_cross[b];
#endif
        }
    }

    /* --- 3-Axis ACC Spectral Masking (suppresses periodic step/shake harmonics in PPG) --- */
    float acc_rms_g = compute_acc_spectrum(ctx, n, p_acc);
    bool acc_mask_active = false;
    uint16_t acc_dom_b = 0U;
    float acc_dom_purity = 0.0f;
    float acc_max_p = 0.0f;
    double acc_tot_p = 1e-12;

    if (acc_rms_g >= ACC_SPEC_MASK_RMS_G) {
        for (uint16_t b = 0; b < SPEC_BINS; b++) {
            acc_tot_p += (double)p_acc[b];
            if (p_acc[b] > acc_max_p) {
                acc_max_p = p_acc[b];
                acc_dom_b = b;
            }
        }
        float acc_mean_p = (float)(acc_tot_p / (double)SPEC_BINS);
        if (acc_max_p > 3.0f * acc_mean_p) {
            /* Compute purity around dominant ACC frequency */
            uint16_t a_lo = (acc_dom_b >= 4U) ? (uint16_t)(acc_dom_b - 4U) : 0U;
            uint16_t a_hi = (uint16_t)(acc_dom_b + 4U);
            if (a_hi >= SPEC_BINS) a_hi = SPEC_BINS - 1U;
            double dom_e = 0.0;
            for (uint16_t k = a_lo; k <= a_hi; k++) {
                dom_e += (double)p_acc[k];
            }
            acc_dom_purity = (float)(dom_e / acc_tot_p);

            float strength = (acc_rms_g - ACC_SPEC_MASK_RMS_G) / 0.055f;
            if (strength > 1.0f) strength = 1.0f;

            /* Suppress PPG bins that coincide with prominent ACC spectral peaks */
            double new_total = 1e-12;
            for (uint16_t b = 0; b < SPEC_BINS; b++) {
                if (p_acc[b] >= 0.30f * acc_max_p && p_acc[b] >= 2.8f * acc_mean_p) {
                    float rel = p_acc[b] / acc_max_p;
                    float atten = 1.0f - 0.88f * strength * rel;
                    if (atten < 0.10f) atten = 0.10f;
                    p_cross[b] *= atten;
                    acc_mask_active = true;
                }
                new_total += (double)p_cross[b];
            }
            total_power = new_total;
        }
    }
    ctx->live_motion_masked = acc_mask_active;
#ifdef KX_DSP_ENABLE_TRACE
    ctx->trace_spec.window_n = n;
    ctx->trace_spec.acc_rms_g = acc_rms_g;
    ctx->trace_spec.acc_mask_active = acc_mask_active;
    for (uint16_t b = 0U; b < SPEC_BINS; b++) {
        ctx->trace_spec.p_acc[b] = p_acc[b];
        ctx->trace_spec.p_cross_masked[b] = p_cross[b];
        ctx->trace_spec.cohs[b] = cohs[b];
    }
#endif

    /* Harmonic comb scoring (boosts fundamental f0 using its 2*f0 harmonic) + gentle tracking prior */
    uint16_t best_b = 0U;
    float best_score = -1.0f;
    float prior_hr = ctx->live_hr_tracked;
    float comb_mean_p = (float)(total_power / (double)SPEC_BINS);

    for (uint16_t b = 0; b < SPEC_BINS; b++) {
        uint16_t bpm = SPEC_BPM_MIN + b;
        float s = p_cross[b];
        if ((uint16_t)(2U * bpm) <= SPEC_BPM_MAX) {
            uint16_t b2 = (uint16_t)(2U * bpm - SPEC_BPM_MIN);
            if (bpm < 54U) {
                /* Sub-54 bpm respiratory-overlap zone: only boost if f0 is already a strong coherent peak,
                 * preventing 42..53 bpm bins from stealing energy from 84..106 bpm post-exercise HR. */
                if (p_cross[b] >= 2.0f * comb_mean_p && (!use_red || cohs[b] >= 0.55f)) {
                    s += 0.15f * p_cross[b2];
                }
            } else {
                /* Normal resting fundamental (>= 54 bpm): preserve strong dicrotic anti-doubling */
                s += 0.45f * p_cross[b2];
            }
        }
        if (prior_hr > 0.0f) {
            float d = ((float)bpm - prior_hr) / 14.0f;
            s *= (1.0f + 0.28f * expf(-d * d));
        }
        if (s > best_score) {
            best_score = s;
            best_b = b;
        }
    }

    uint16_t best_bpm = SPEC_BPM_MIN + best_b;

    /* Anti-doubling fundamental check:
     *  - Never halve 84..103 bpm down to 42..51 bpm (fixes post-exercise respiratory sub-harmonic lock).
     *  - For 104..115 bpm (half = 52..57 bpm), require strong coherent local peak (>= 0.52) and no active high prior.
     *  - For >= 116 bpm (half >= 58 bpm, classic dicrotic doubling of 58..82 bpm), keep >= 0.34 with peak+coherence guard.
     */
    if (best_bpm >= 104U) {
        uint16_t half_center = (uint16_t)((best_bpm / 2U) - SPEC_BPM_MIN);
        uint16_t h_lo = (half_center >= 2U) ? (uint16_t)(half_center - 2U) : 0U;
        uint16_t h_hi = (uint16_t)(half_center + 2U);
        if (h_hi >= SPEC_BINS) h_hi = SPEC_BINS - 1U;

        uint16_t best_h = h_lo;
        for (uint16_t h = h_lo + 1U; h <= h_hi; h++) {
            if (p_cross[h] > p_cross[best_h]) {
                best_h = h;
            }
        }
        bool h_is_local_peak = (best_h > 0U && best_h + 1U < SPEC_BINS) &&
                               (p_cross[best_h] >= p_cross[best_h - 1U]) &&
                               (p_cross[best_h] >= p_cross[best_h + 1U]);
        bool h_coh_ok = (!use_red || cohs[best_h] >= 0.52f);
        bool prior_near_best = (prior_hr > 0.0f && fabsf((float)best_bpm - prior_hr) <= 18.0f);
        bool prior_near_half = (prior_hr > 0.0f && fabsf((float)(SPEC_BPM_MIN + best_h) - prior_hr) <= 15.0f);
        bool block_by_prior = (best_bpm < 116U) && prior_near_best;
        float req_ratio = (best_bpm >= 116U) ? 0.32f : (prior_near_half ? 0.40f : 0.52f);

        if (!block_by_prior && h_is_local_peak && h_coh_ok &&
            p_cross[best_h] >= req_ratio * p_cross[best_b]) {
            best_b = best_h;
            best_bpm = SPEC_BPM_MIN + best_b;
        }
    }

    /* Parabolic interpolation for sub-BPM precision */
    float exact_bpm = (float)best_bpm;
    if (best_b > 0U && best_b < (SPEC_BINS - 1U)) {
        float yp = p_cross[best_b - 1U];
        float yc = p_cross[best_b];
        float yn = p_cross[best_b + 1U];
        float denom = yp - 2.0f * yc + yn;
        if (fabsf(denom) > 1e-12f) {
            float delta = 0.5f * (yp - yn) / denom;
            if (delta > -0.5f && delta < 0.5f) {
                exact_bpm += delta;
            }
        }
    }

    /* Window-adaptive spectral purity: Hann main-lobe half-width is ~2200/n BPM at fs=50Hz.
     * Subtract white-noise floor (band_bins / SPEC_BINS) so short windows (2.0-2.5s)
     * capture >90% of a real pulse lobe while keeping white noise near 0.0! */
    uint16_t half_bw = (uint16_t)((2200U + (n / 2U)) / n);
    if (half_bw < 7U)  half_bw = 7U;
    if (half_bw > 22U) half_bw = 22U;

    uint16_t lo = (best_b >= half_bw) ? (uint16_t)(best_b - half_bw) : 0U;
    uint16_t hi = (uint16_t)(best_b + half_bw);
    if (hi >= SPEC_BINS) hi = SPEC_BINS - 1U;
    double band_e = 0.0;
    uint16_t band_bins = 0U;
    for (uint16_t k = lo; k <= hi; k++) {
        band_e += (double)p_cross[k];
        band_bins++;
    }
    if ((uint16_t)(2U * best_bpm) <= SPEC_BPM_MAX) {
        uint16_t b2 = (uint16_t)(2U * best_bpm - SPEC_BPM_MIN);
        uint16_t h2_bw = (uint16_t)((half_bw * 2U) / 3U);
        if (h2_bw < 5U) h2_bw = 5U;
        uint16_t d_lo = (b2 >= h2_bw) ? (uint16_t)(b2 - h2_bw) : 0U;
        uint16_t d_hi = (uint16_t)(b2 + h2_bw);
        if (d_hi >= SPEC_BINS) d_hi = SPEC_BINS - 1U;
        if (d_lo <= hi) d_lo = (uint16_t)(hi + 1U);
        for (uint16_t k = d_lo; k <= d_hi; k++) {
            band_e += (double)p_cross[k];
            band_bins++;
        }
    }

    float raw_purity = (float)(band_e / total_power);
    float noise_floor = (float)band_bins / (float)SPEC_BINS;
    float purity = (noise_floor < 0.95f) ? ((raw_purity - noise_floor) / (1.0f - noise_floor)) : 0.0f;
    if (purity < 0.0f) purity = 0.0f;
    if (purity > 1.0f) purity = 1.0f;
    float coh = cohs[best_b];
    float conf = use_red ? (purity * (0.50f + 0.50f * coh)) : (purity * 0.85f);

    /* Spectral Unimodality Gate (PSR = Peak1 / strongest non-harmonic competing peak):
     * Rejects shattered multi-peak wrist spectra (e.g. Subject 2 PSR=1.22) while preserving
     * clean fingertip (PSR~29) & dicrotic wrist pulses (PSR~9.7, 2*f0 excluded). */
    uint16_t excl_bw = (half_bw > 12U) ? half_bw : 12U;
    float p_best = p_cross[best_b];
    float p_second = 0.0f;
#ifdef KX_DSP_ENABLE_TRACE
    uint16_t second_bpm = 0U;
#endif
    for (uint16_t b = 0U; b < SPEC_BINS; b++) {
        int dist_f0 = (int)b - (int)best_b;
        if (dist_f0 > -(int)excl_bw && dist_f0 < (int)excl_bw) continue;
        uint16_t bpm = SPEC_BPM_MIN + b;
        /* Exclude 2nd harmonic (2*f0 +/- 10 bpm) and sub-harmonic (f0/2 +/- 8 bpm) */
        int dist_h2 = (int)bpm - (int)(2U * best_bpm);
        if (dist_h2 >= -10 && dist_h2 <= 10) continue;
        int dist_h_half = (int)bpm - (int)(best_bpm / 2U);
        if (dist_h_half >= -8 && dist_h_half <= 8) continue;

        bool is_lpk = ((b == 0U || p_cross[b] >= p_cross[b - 1U]) &&
                       (b + 1U == SPEC_BINS || p_cross[b] >= p_cross[b + 1U]));
        if (is_lpk && p_cross[b] > p_second) {
            p_second = p_cross[b];
#ifdef KX_DSP_ENABLE_TRACE
            second_bpm = bpm;
#endif
        }
    }
    float psr = (p_second > 1e-12f) ? (p_best / p_second) : 20.0f;
    if (psr > 99.0f) psr = 99.0f;
    bool near_locked_hr = (ctx->live_hr_tracked > 0.0f && fabsf(exact_bpm - ctx->live_hr_tracked) <= 8.0f);
    if (psr < 1.80f && !near_locked_hr) {
        /* Strict unimodality penalty for initial lock & off-target jumps (blocks bimodal false lock / drift);
         * when dominant peak already agrees with locked HR (e.g. post-artifact tail in 5s window), allow recovery. */
        float psr_scale = 0.45f + 0.55f * ((psr - 1.0f) / 0.80f);
        if (psr_scale < 0.40f) psr_scale = 0.40f;
        conf *= psr_scale;
    }

    /* Guard against motion-harmonic lock: if winner still sits on a strong ACC peak, penalize conf */
    bool hit_acc_peak = false;
    if (acc_mask_active && acc_rms_g >= 0.035f && acc_dom_purity >= 0.25f) {
        int diff_b = (int)best_b - (int)acc_dom_b;
        if (diff_b >= -4 && diff_b <= 4) {
            hit_acc_peak = true;
            conf *= 0.45f;
        }
    }

    ctx->live_spec_hr = exact_bpm;
    ctx->live_red_ir_coh = coh;
    ctx->live_spec_conf = conf;
    ctx->live_spec_psr = psr;

    /* --- Frequency-Domain In-Phase Coherent SpO2 at exact HR peak ---
     * Project Red onto IR phase at f_HR: R_coh = (Re{X_red * conj(X_ir)} / |X_ir|^2) * (norm_red/norm_ir) * (DC_ir/DC_red).
     * Cancels uncorrelated quadrature noise on the weaker wrist Red channel so SpO2 does not dip artificially. */
    float spec_spo2_obs = 0.0f;
    float spec_r_obs = 0.0f;
    bool heavy_motion = (ctx->live_acc_dyn_ema_g > ACC_HEAVY_MOTION_G);
    bool mild_motion  = (ctx->live_acc_dyn_ema_g > ACC_MILD_MOTION_G);
    bool spo2_still   = (ctx->live_acc_dyn_ema_g < 0.040f);
    bool sat_now      = (ctx->live_saturated || ctx->live_sat_cooldown > 0U);
    bool optical_bad  = (ctx->live_optical_unstable || ctx->live_optical_cooldown > 0U);

    if (use_red && spo2_still && !sat_now && !optical_bad && !hit_acc_peak &&
        coh >= 0.55f && conf >= 0.36f &&
        ctx->ppg_red_dc_ema > 10000.0f && ctx->ppg_ir_dc_ema > 10000.0f) {
        /* Re-evaluate exact Goertzel phasors at best_b on normalized wi/wr (1 bin -> ~0.01 ms) */
        float cw = s_ppg_cw[best_b];
        float sw = s_ppg_sw[best_b];
        float coeff = 2.0f * cw;
        float s1_i = 0.0f, s2_i = 0.0f;
        float s1_r = 0.0f, s2_r = 0.0f;
        for (uint16_t i = 0; i < n; i++) {
            float s0_i = wi[i] + coeff * s1_i - s2_i;
            s2_i = s1_i;
            s1_i = s0_i;
            float s0_r = wr[i] + coeff * s1_r - s2_r;
            s2_r = s1_r;
            s1_r = s0_r;
        }
        float re_i = s1_i - s2_i * cw;
        float im_i = s2_i * sw;
        float re_r = s1_r - s2_r * cw;
        float im_r = s2_r * sw;
        double p_ir_bin = (double)re_i * re_i + (double)im_i * im_i;
        double cross_in_phase = (double)re_r * re_i + (double)im_r * im_i;
        if (p_ir_bin > 1e-6 && cross_in_phase > 0.0 && norm_ir > 1e-3f) {
            double r_spec = (cross_in_phase / p_ir_bin) *
                            ((double)norm_red / (double)norm_ir) *
                            ((double)ctx->ppg_ir_dc_ema / (double)ctx->ppg_red_dc_ema);
            double spo2 = spo2_from_r(r_spec);
            if (spo2 >= 70.0 && spo2 <= 100.0) {
                spec_spo2_obs = (float)spo2;
                spec_r_obs = (float)r_spec;
            }
        }
    }
    ctx->live_spec_spo2 = spec_spo2_obs;
    if (spec_r_obs > 0.0f) {
        ctx->live_spec_r_val = spec_r_obs;
    }

    /* --- Fast-Lock Physiological HR Tracker (ACC-aware + anti-false-lock + slew limiter) --- */
    /* Include 2nd harmonic in peak SNR so strong-dicrotic wrist waveforms (energy split f0 & 2*f0) pass cleanly */
    float mean_p = (float)(total_power / (double)SPEC_BINS);
    float peak_comb = p_cross[best_b];
    if ((uint16_t)(2U * best_bpm) <= SPEC_BPM_MAX) {
        uint16_t b2 = (uint16_t)(2U * best_bpm - SPEC_BPM_MIN);
        peak_comb += ((best_bpm < 54U) ? 0.20f : 0.38f) * p_cross[b2];
    }
    float peak_snr = (mean_p > 1e-12f) ? (peak_comb / mean_p) : 0.0f;

    bool good_hr_obs = false;
    float req_psr_still = near_locked_hr ? 1.35f : 1.65f;
    float req_psr_mild  = near_locked_hr ? 1.50f : 1.85f;
    if (!heavy_motion && !sat_now && !optical_bad && !hit_acc_peak && peak_snr >= 2.5f) {
        if (!mild_motion) {
            if (n < 125U) {
                /* Early fast-lock window (2.1s .. 2.7s): requires unimodal peak (PSR >= 1.80) */
                good_hr_obs = (conf >= 0.42f && (!use_red || coh >= 0.60f) &&
                               peak_snr >= 3.0f && psr >= 1.80f);
            } else {
                good_hr_obs = (conf >= 0.30f && (!use_red || coh >= 0.38f) && psr >= req_psr_still);
            }
        } else if (ctx->live_hr_tracked > 0.0f) {
            /* During mild rhythmic motion (38..140 mg), keep tracking only on clear unimodal peak */
            good_hr_obs = (conf >= 0.38f && (!use_red || coh >= 0.42f) &&
                           peak_snr >= 3.0f && psr >= req_psr_mild);
        }
    }

    if (ctx->live_hr_tracked > 0.0f && ctx->live_hr_lock_ticks < 60000U) {
        ctx->live_hr_lock_ticks++;
    }
#ifdef KX_DSP_ENABLE_TRACE
    ctx->trace_spec.exact_bpm = exact_bpm;
    ctx->trace_spec.psr = psr;
    ctx->trace_spec.conf = conf;
    ctx->trace_spec.coh = coh;
    ctx->trace_spec.good_hr_obs = good_hr_obs;
    ctx->trace_spec.best_bpm = best_bpm;
    ctx->trace_spec.second_bpm = second_bpm;
    ctx->trace_spec_valid = true;
    ctx->trace_sample.spec_updated = true;
#endif

    if (good_hr_obs) {
        if (ctx->live_hr_tracked <= 0.0f) {
            /* Guard sub-52 BPM respiratory / 0.6 Hz HPF-ringing overlap zone:
             * never 1-frame fast-lock below 52 BPM (prevents AGC step-transient false locks at ~42 BPM). */
            bool low_init_zone = (exact_bpm < 52.0f);
            if (!low_init_zone && conf >= 0.42f && (!use_red || coh >= 0.58f) && peak_snr >= 3.0f) {
                /* Fast-lock: immediate lock on clear coherent pulse (>= 52 BPM) */
                ctx->live_hr_tracked = exact_bpm;
                ctx->live_hr_hold_ticks = 6U; /* Initial hold until confirmed by next tick */
                ctx->live_hr_lock_ticks = 1U;
                ctx->live_hr_cand = exact_bpm;
                ctx->live_hr_jump_cnt = 0U;
                ctx->live_hr_avg_head = 0U;
                ctx->live_hr_avg_count = 0U;
                push_avg_ring(ctx->live_hr_avg_ring, KX_DSP_HR_AVG_WINDOW,
                              &ctx->live_hr_avg_head, &ctx->live_hr_avg_count, exact_bpm);
            } else if (n >= (low_init_zone ? 225U : 125U) && ctx->live_hr_cand > 0.0f &&
                       fabsf(exact_bpm - ctx->live_hr_cand) <= (low_init_zone ? 5.0f : 8.0f)) {
                if (low_init_zone) {
                    /* Sub-52 BPM initial lock requires full >=4.5s window, high PSR/conf & 4 agreeing ticks (2.0s) */
                    if (conf >= 0.48f && psr >= 2.5f && (!use_red || coh >= 0.68f)) {
                        if (ctx->live_hr_jump_cnt < 250U) ctx->live_hr_jump_cnt++;
                        ctx->live_hr_cand = 0.5f * (ctx->live_hr_cand + exact_bpm);
                        if (ctx->live_hr_jump_cnt >= 4U) {
                            float init_hr = ctx->live_hr_cand;
                            ctx->live_hr_tracked = init_hr;
                            ctx->live_hr_hold_ticks = 10U;
                            ctx->live_hr_lock_ticks = 1U;
                            ctx->live_hr_jump_cnt = 0U;
                            ctx->live_hr_avg_head = 0U;
                            ctx->live_hr_avg_count = 0U;
                            push_avg_ring(ctx->live_hr_avg_ring, KX_DSP_HR_AVG_WINDOW,
                                          &ctx->live_hr_avg_head, &ctx->live_hr_avg_count, init_hr);
                        }
                    } else {
                        ctx->live_hr_jump_cnt = 0U;
                    }
                } else {
                    float init_hr = 0.5f * (exact_bpm + ctx->live_hr_cand);
                    ctx->live_hr_tracked = init_hr;
                    ctx->live_hr_hold_ticks = 10U;
                    ctx->live_hr_lock_ticks = 1U;
                    ctx->live_hr_jump_cnt = 0U;
                    ctx->live_hr_avg_head = 0U;
                    ctx->live_hr_avg_count = 0U;
                    push_avg_ring(ctx->live_hr_avg_ring, KX_DSP_HR_AVG_WINDOW,
                                  &ctx->live_hr_avg_head, &ctx->live_hr_avg_count, init_hr);
                }
            } else if (n >= (low_init_zone ? 225U : 125U)) {
                ctx->live_hr_cand = exact_bpm;
                ctx->live_hr_jump_cnt = (low_init_zone && conf >= 0.48f && psr >= 2.5f &&
                                         (!use_red || coh >= 0.68f)) ? 1U : 0U;
            }
        } else {
            float diff = exact_bpm - ctx->live_hr_tracked;
            bool low_trap_escape = (ctx->live_hr_tracked < 52.0f &&
                                    exact_bpm >= 55.0f && exact_bpm <= 120.0f &&
                                    conf >= 0.30f && psr >= 2.0f &&
                                    (!use_red || coh >= 0.65f));
            if (fabsf(diff) <= 15.0f) {
                /* Commercial-watch style damped tracking (smooth EMA + physiological slew limit <= 1.8 bpm / 0.5s) */
                float alpha = (conf >= 0.55f) ? 0.25f : 0.16f;
                float step = alpha * diff;
                float max_step = (conf >= 0.55f) ? 1.8f : 1.1f;
                if (step > max_step) step = max_step;
                else if (step < -max_step) step = -max_step;
                ctx->live_hr_tracked += step;
                /* Graduated hold-over: 5s (10 ticks) during first 4s proving, full 12s (24 ticks) once steady */
                ctx->live_hr_hold_ticks = (ctx->live_hr_lock_ticks >= 8U) ? 24U : 10U;
                ctx->live_hr_jump_cnt = 0U;
                push_avg_ring(ctx->live_hr_avg_ring, KX_DSP_HR_AVG_WINDOW,
                              &ctx->live_hr_avg_head, &ctx->live_hr_avg_count, ctx->live_hr_tracked);

                /* Update slow baseline optical Ratio-of-Ratios R while steadily locked */
                if (spec_r_obs > 0.20f && spec_r_obs < 1.20f && !mild_motion) {
                    if (ctx->live_r_base <= 0.0f) ctx->live_r_base = spec_r_obs;
                    else ctx->live_r_base += 0.08f * (spec_r_obs - ctx->live_r_base);
                }
            } else if (low_trap_escape || (conf >= 0.52f && (!use_red || coh >= 0.58f))) {
                /* Physiological steady-lock jump guard:
                 * - Strictly blocks downward light-leak / strap-shift drops (e.g. 76 -> 49 bpm).
                 * - Allows nimble upward escape if trapped in sub-52 BPM zone while true pulse is 55..120 BPM. */
                bool steady_lock = (ctx->live_hr_lock_ticks >= 16U);
                bool r_leak_suspect = (use_red && spec_r_obs > 0.0f &&
                                       (spec_r_obs > 0.92f ||
                                        (ctx->live_r_base > 0.25f &&
                                         fabsf(spec_r_obs - ctx->live_r_base) > 0.25f)));
                bool low_zone_drop = (ctx->live_hr_tracked >= 68.0f && exact_bpm < 58.0f);
                bool looks_like_halving = (ctx->live_hr_tracked >= 75.0f &&
                                           exact_bpm < 56.0f &&
                                           exact_bpm >= 0.42f * ctx->live_hr_tracked &&
                                           exact_bpm <= 0.60f * ctx->live_hr_tracked);

                uint8_t req_ticks = 3U;
                bool jump_ok = !r_leak_suspect;

                if (low_trap_escape) {
                    req_ticks = 3U; /* 1.5s confirmation to escape a <52 BPM false lock up to normal HR */
                } else if (steady_lock) {
                    if (low_zone_drop || looks_like_halving) {
                        req_ticks = 10U; /* Require 5.0s continuous confirmation for deep drop (<58 bpm) */
                        float ibi_spread = 1.0f;
                        float ibi_hr = compute_median_ibi_hr(ctx->live_ibi_ring, ctx->live_ibi_count, &ibi_spread);
                        bool ibi_agrees = (ctx->live_ibi_count >= 3U && ibi_hr > 0.0f &&
                                           ibi_spread <= 0.25f &&
                                           fabsf(ibi_hr - exact_bpm) <= (0.15f * exact_bpm));
                        jump_ok = jump_ok &&
                                  ((ibi_agrees && conf >= 0.62f && (!use_red || coh >= 0.68f)) ||
                                   (conf >= 0.75f && (!use_red || coh >= 0.80f)));
                    } else {
                        req_ticks = 8U; /* Require 4.0s confirmation for any >15 bpm jump in steady lock */
                        jump_ok = jump_ok && (conf >= 0.62f && (!use_red || coh >= 0.68f));
                    }
                } else if (looks_like_halving) {
                    req_ticks = 6U;
                    jump_ok = jump_ok && (conf >= 0.68f && (!use_red || coh >= 0.72f));
                }

                if (jump_ok) {
                    if (ctx->live_hr_jump_cnt > 0U && fabsf(exact_bpm - ctx->live_hr_jump_cand) <= 10.0f) {
                        if (ctx->live_hr_jump_cnt < 250U) ctx->live_hr_jump_cnt++;
                        ctx->live_hr_jump_cand = 0.5f * (ctx->live_hr_jump_cand + exact_bpm);
                        if (ctx->live_hr_jump_cnt >= req_ticks) {
                            if (steady_lock && !low_trap_escape) {
                                /* Steady lock: NEVER hard-teleport; ramp smoothly at physiological slew (<= 3 bpm/0.5s) */
                                float jdiff = ctx->live_hr_jump_cand - ctx->live_hr_tracked;
                                float jstep = jdiff;
                                if (jstep > 3.0f) jstep = 3.0f;
                                else if (jstep < -3.0f) jstep = -3.0f;
                                ctx->live_hr_tracked += jstep;
                                ctx->live_hr_hold_ticks = 24U;
                                push_avg_ring(ctx->live_hr_avg_ring, KX_DSP_HR_AVG_WINDOW,
                                              &ctx->live_hr_avg_head, &ctx->live_hr_avg_count, ctx->live_hr_tracked);
                            } else {
                                /* Early lock (< 8s) or upward escape from <52 BPM trap: snap cleanly */
                                ctx->live_hr_tracked = ctx->live_hr_jump_cand;
                                ctx->live_hr_jump_cnt = 0U;
                                ctx->live_hr_hold_ticks = 24U;
                                ctx->live_hr_avg_head = 0U;
                                ctx->live_hr_avg_count = 0U;
                                push_avg_ring(ctx->live_hr_avg_ring, KX_DSP_HR_AVG_WINDOW,
                                              &ctx->live_hr_avg_head, &ctx->live_hr_avg_count, ctx->live_hr_tracked);
                            }
                        }
                    } else {
                        ctx->live_hr_jump_cand = exact_bpm;
                        ctx->live_hr_jump_cnt = 1U;
                    }
                } else {
                    ctx->live_hr_jump_cnt = 0U;
                }
            }
        }

        /* Accumulate per-epoch spectral HR weighted by confidence */
        if (ctx->live_hr_tracked > 0.0f) {
            double w = (double)conf;
            ctx->epoch_spec_hr_wsum += (double)ctx->live_hr_tracked * w;
            ctx->epoch_spec_hr_w += w;
        }
    } else {
        ctx->live_hr_jump_cnt = 0U;
        /* Prolonged light leak or stationary bimodal spectrum expires hold-over faster (2x) */
        bool bimodal_still = (!heavy_motion && psr > 0.0f && psr < 1.35f);
        uint8_t dec = (optical_bad || bimodal_still) ? 2U : 1U;
        if (ctx->live_hr_hold_ticks > dec) {
            ctx->live_hr_hold_ticks = (uint8_t)(ctx->live_hr_hold_ticks - dec);
        } else {
            ctx->live_hr_hold_ticks = 0U;
            ctx->live_hr_tracked = 0.0f;
            ctx->live_hr_lock_ticks = 0U;
            ctx->live_hr_cand = 0.0f;
            ctx->live_hr_avg_head = 0U;
            ctx->live_hr_avg_count = 0U;
        }
    }

    /* --- Slew-Limited Spectral SpO2 Tracker + Rolling Trimmed Average --- */
    if (spec_spo2_obs >= 70.0f && !mild_motion) {
        if (ctx->live_spo2_tracked <= 0.0f) {
            ctx->live_spo2_tracked = spec_spo2_obs;
            ctx->live_spo2_avg_head = 0U;
            ctx->live_spo2_avg_count = 0U;
        } else {
            float diff = spec_spo2_obs - ctx->live_spo2_tracked;
            float step = 0.22f * diff;
            if (step > 0.8f) step = 0.8f;
            else if (step < -0.8f) step = -0.8f;
            ctx->live_spo2_tracked += step;
            if (ctx->live_spo2_tracked > 100.0f) ctx->live_spo2_tracked = 100.0f;
            if (ctx->live_spo2_tracked < 70.0f)  ctx->live_spo2_tracked = 70.0f;
        }
        push_avg_ring(ctx->live_spo2_avg_ring, KX_DSP_SPO2_AVG_WINDOW,
                      &ctx->live_spo2_avg_head, &ctx->live_spo2_avg_count, ctx->live_spo2_tracked);
        ctx->live_spo2_hold_ticks = 8U;

        double sw_spo2 = (double)coh * (double)conf;
        ctx->epoch_spec_spo2_wsum += (double)ctx->live_spo2_tracked * sw_spo2;
        ctx->epoch_spec_spo2_w += sw_spo2;
    } else {
        if (ctx->live_spo2_hold_ticks > 0U) {
            ctx->live_spo2_hold_ticks--;
            if (ctx->live_spo2_hold_ticks == 0U) {
                ctx->live_spo2_tracked = 0.0f;
                ctx->live_spo2_avg_head = 0U;
                ctx->live_spo2_avg_count = 0U;
            }
        } else {
            ctx->live_spo2_tracked = 0.0f;
            ctx->live_spo2_avg_head = 0U;
            ctx->live_spo2_avg_count = 0U;
        }
    }
}

void kx_dsp_epoch_init(kx_dsp_epoch_ctx_t *ctx) {
    if (ctx == NULL) return;
    memset(ctx, 0, sizeof(*ctx));
    ensure_goertzel_lut();
}

void kx_dsp_reset_live_spo2(kx_dsp_epoch_ctx_t *ctx) {
    if (ctx == NULL) return;
    ctx->live_spec_spo2 = 0.0f;
    ctx->live_spec_r_val = 0.0f;
    ctx->live_spo2_tracked = 0.0f;
    ctx->live_spo2_hold_ticks = 0U;
    ctx->live_spo2_avg_head = 0U;
    ctx->live_spo2_avg_count = 0U;
}

void kx_dsp_epoch_reset(kx_dsp_epoch_ctx_t *ctx) {
    if (ctx == NULL) return;
    /* Reset ONLY per-epoch accumulators; preserve continuous filters, rings & trackers */
    ctx->acc_count = 0;
    ctx->acc_enmo_sum_g = 0.0f;
    ctx->acc_mag_sum_g = 0.0f;
    ctx->acc_max_dyn_g = 0.0f;
    ctx->acc_z_angle_sum_deg = 0.0f;
    ctx->acc_angle_chg_sum_deg = 0.0f;
    ctx->acc_activity_accum = 0.0f;
    ctx->acc_prev_z_angle_deg = 0.0f;
    ctx->acc_has_prev_angle = false;

    ctx->ppg_count = 0;
    ctx->ppg_clean_ac_count = 0;
    ctx->ppg_ir_dc_sum = 0.0;
    ctx->ppg_red_dc_sum = 0.0;
    ctx->ppg_ir_ac_sq_sum = 0.0;
    ctx->ppg_red_ac_sq_sum = 0.0;
    ctx->ppg_sample_index = 0;
    ctx->ppg_last_peak_pos = 0.0;
    ctx->ppg_has_last_peak = false;
    ctx->ibi_count = 0;

    ctx->epoch_spec_hr_wsum = 0.0;
    ctx->epoch_spec_hr_w = 0.0;
    ctx->epoch_spec_spo2_wsum = 0.0;
    ctx->epoch_spec_spo2_w = 0.0;

    ctx->temp_c = 0.0f;
    ctx->temp_valid = false;
    ctx->buzzer_active = false;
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
    ctx->live_acc_enmo_ema_g += 0.08f * (enmo - ctx->live_acc_enmo_ema_g);
    ctx->acc_mag_sum_g += mag;
    if (dyn > ctx->acc_max_dyn_g) {
        ctx->acc_max_dyn_g = dyn;
    }

    /* 3-axis HPF (~0.54 Hz @ 25 Hz): catches wrist rotation & immune to sensor 0-g offset */
    if (!ctx->acc_grav_inited) {
        ctx->acc_grav_x = ax_g;
        ctx->acc_grav_y = ay_g;
        ctx->acc_grav_z = az_g;
        ctx->acc_grav_inited = true;
    } else {
        ctx->acc_grav_x += 0.12f * (ax_g - ctx->acc_grav_x);
        ctx->acc_grav_y += 0.12f * (ay_g - ctx->acc_grav_y);
        ctx->acc_grav_z += 0.12f * (az_g - ctx->acc_grav_z);
    }
    float hp_x = ax_g - ctx->acc_grav_x;
    float hp_y = ay_g - ctx->acc_grav_y;
    float hp_z = az_g - ctx->acc_grav_z;
    float dyn_3d = sqrtf(hp_x * hp_x + hp_y * hp_y + hp_z * hp_z);

    /* Asymmetric EMA: fast attack (reacts in ~120ms), responsive release (~0.5s for fast re-lock) */
    float alpha_dyn = (dyn_3d > ctx->live_acc_dyn_ema_g) ? 0.35f : 0.15f;
    ctx->live_acc_dyn_ema_g += alpha_dyn * (dyn_3d - ctx->live_acc_dyn_ema_g);

    /* Push 3-axis HPF sample into 5s rolling ring for ACC Spectral Masking */
    ctx->live_acc_x_ring[ctx->live_acc_head] = hp_x;
    ctx->live_acc_y_ring[ctx->live_acc_head] = hp_y;
    ctx->live_acc_z_ring[ctx->live_acc_head] = hp_z;
    ctx->live_acc_head = (uint16_t)((ctx->live_acc_head + 1U) % KX_DSP_ACC_SPEC_WINDOW);
    if (ctx->live_acc_count < KX_DSP_ACC_SPEC_WINDOW) {
        ctx->live_acc_count++;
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

void kx_dsp_flag_ambient_ovf(kx_dsp_epoch_ctx_t *ctx) {
    if (ctx == NULL) return;
    ctx->live_optical_unstable = true;
    if (ctx->live_optical_cooldown < 100U) {
        ctx->live_optical_cooldown = 100U; /* 2.0 s @ 50 Hz recovery window */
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

    ctx->live_last_ir_raw = ir;
    ctx->live_last_red_raw = red;
    ctx->live_ppg_samples++;
    ctx->live_since_beat_samples++;
#ifdef KX_DSP_ENABLE_TRACE
    memset(&ctx->trace_sample, 0, sizeof(ctx->trace_sample));
    ctx->trace_sample.ir_raw = f_ir;
    ctx->trace_sample.red_raw = f_red;
#endif

    /* Saturation detection (18-bit MAX30102 ceiling = 262143) */
    bool sample_sat = (ir >= KX_DSP_PPG_SAT_THRESHOLD || red >= KX_DSP_PPG_SAT_THRESHOLD);
    if (sample_sat) {
        ctx->live_saturated = true;
        ctx->live_sat_cooldown = 25U; /* 0.5 s recovery cooldown after AGC lowers LED */
    } else if (ctx->live_sat_cooldown > 0U) {
        ctx->live_sat_cooldown--;
        if (ctx->live_sat_cooldown == 0U) {
            ctx->live_saturated = false;
        }
    } else {
        ctx->live_saturated = false;
    }

    bool finger_just_placed = ctx->ppg_filter_inited &&
                              (ctx->ppg_ir_dc_ema < KX_DSP_WEARING_IR_THRESHOLD) &&
                              (f_ir >= KX_DSP_WEARING_IR_THRESHOLD);
    bool contact_shift = ctx->ppg_filter_inited &&
                         (ctx->ppg_ir_dc_ema >= KX_DSP_WEARING_IR_THRESHOLD) &&
                         (f_ir >= KX_DSP_WEARING_IR_THRESHOLD) &&
                         ((fabsf(f_ir - ctx->ppg_ir_dc_ema) > (0.18f * ctx->ppg_ir_dc_ema)) ||
                          (ctx->ppg_red_dc_ema > 2000.0f &&
                           fabsf(f_red - ctx->ppg_red_dc_ema) > (0.22f * ctx->ppg_red_dc_ema)));

    if (!ctx->ppg_filter_inited || finger_just_placed) {
        ctx->ppg_ir_dc_ema = f_ir;
        ctx->ppg_red_dc_ema = f_red;
        ctx->ppg_ir_dc_slow = f_ir;
        ctx->ppg_red_dc_slow = f_red;
        reset_ppg_bandpass(ctx);
        /* Only clear tracked HR on true re-wear (>= 0.5s off-wrist), NOT brief lift during arm swing */
        bool full_clear = (!ctx->ppg_filter_inited) || (ctx->live_off_samples >= 25U);
        reset_live_ppg_trackers(ctx, full_clear);
        ctx->ppg_filter_inited = true;
    } else if (contact_shift) {
        /* Sudden strap shift or AGC LED step: snap DC & flush biquad ringing, freeze HR via optical cooldown */
        ctx->ppg_ir_dc_ema = f_ir;
        ctx->ppg_red_dc_ema = f_red;
        ctx->ppg_ir_dc_slow = f_ir;
        ctx->ppg_red_dc_slow = f_red;
        reset_ppg_bandpass(ctx);
        reset_live_ppg_trackers(ctx, false);
        ctx->live_optical_unstable = true;
        if (ctx->live_optical_cooldown < 100U) {
            ctx->live_optical_cooldown = 100U; /* 2.0 s settling guard */
        }
    } else {
        /* Fast-settling DC baseline tracker (~0.48 Hz @ 50 Hz) + slow optical drift reference (~0.08 Hz) */
        ctx->ppg_ir_dc_ema += 0.06f * (f_ir - ctx->ppg_ir_dc_ema);
        ctx->ppg_red_dc_ema += 0.06f * (f_red - ctx->ppg_red_dc_ema);
        if (ctx->ppg_ir_dc_slow <= 0.0f) {
            ctx->ppg_ir_dc_slow = f_ir;
            ctx->ppg_red_dc_slow = f_red;
        } else {
            ctx->ppg_ir_dc_slow += 0.01f * (f_ir - ctx->ppg_ir_dc_slow);
            ctx->ppg_red_dc_slow += 0.01f * (f_red - ctx->ppg_red_dc_slow);
        }

        /* Optical Contact Stability Gate (catches 3.5..18% strap shift, ambient light leak & PI spikes) */
        bool opt_trip = false;
        if (f_ir >= KX_DSP_WEARING_IR_THRESHOLD && ctx->ppg_ir_dc_slow >= KX_DSP_WEARING_IR_THRESHOLD) {
            float ir_drift = fabsf(ctx->ppg_ir_dc_ema - ctx->ppg_ir_dc_slow) / ctx->ppg_ir_dc_slow;
            float red_drift = (ctx->ppg_red_dc_slow > 2000.0f)
                                  ? (fabsf(ctx->ppg_red_dc_ema - ctx->ppg_red_dc_slow) / ctx->ppg_red_dc_slow)
                                  : 0.0f;
            float ratio_drift = 0.0f;
            if (ctx->ppg_red_dc_slow > 2000.0f && ctx->ppg_ir_dc_ema > 1000.0f) {
                float r_fast = ctx->ppg_red_dc_ema / ctx->ppg_ir_dc_ema;
                float r_slow = ctx->ppg_red_dc_slow / ctx->ppg_ir_dc_slow;
                if (r_slow > 1e-4f) {
                    ratio_drift = fabsf(r_fast - r_slow) / r_slow;
                }
            }
            float inst_pi_pct = (ctx->ppg_ir_dc_ema > 1.0f && ctx->live_ir_ac_sq_ema > 0.0f)
                                    ? ((sqrtf(ctx->live_ir_ac_sq_ema) / ctx->ppg_ir_dc_ema) * 100.0f)
                                    : 0.0f;
            bool pi_spike = (ctx->live_hr_lock_ticks >= 4U &&
                             ctx->live_pi_base_pct >= 0.02f &&
                             inst_pi_pct > (3.5f * ctx->live_pi_base_pct) &&
                             inst_pi_pct > 0.60f);

            if (ir_drift >= 0.035f || red_drift >= 0.045f || ratio_drift >= 0.045f || pi_spike) {
                opt_trip = true;
            }
        }

        if (opt_trip) {
            ctx->live_optical_unstable = true;
            if (ctx->live_optical_cooldown < 75U) {
                ctx->live_optical_cooldown = 75U; /* 1.5 s recovery cooldown */
            }
        } else if (ctx->live_optical_cooldown > 0U) {
            ctx->live_optical_cooldown--;
            if (ctx->live_optical_cooldown == 0U) {
                ctx->live_optical_unstable = false;
            }
        } else {
            ctx->live_optical_unstable = false;
        }
    }

    float ir_raw_ac = f_ir - ctx->ppg_ir_dc_ema;
    float red_raw_ac = f_red - ctx->ppg_red_dc_ema;

    /* 4th-order Butterworth Bandpass (0.60 - 3.50 Hz @ 50 Hz) on both IR and Red */
    float ir_h1 = biquad_step(&ctx->ppg_ir_hp1, ir_raw_ac,
                              PPG_HP_B0, PPG_HP_B1, PPG_HP_B2, PPG_HP_A1, PPG_HP_A2);
    float ir_h2 = biquad_step(&ctx->ppg_ir_hp2, ir_h1,
                              PPG_HP_B0, PPG_HP_B1, PPG_HP_B2, PPG_HP_A1, PPG_HP_A2);
    float ir_l1 = biquad_step(&ctx->ppg_ir_lp1, ir_h2,
                              PPG_LP_B0, PPG_LP_B1, PPG_LP_B2, PPG_LP_A1, PPG_LP_A2);
    float ir_bp = biquad_step(&ctx->ppg_ir_lp2, ir_l1,
                              PPG_LP_B0, PPG_LP_B1, PPG_LP_B2, PPG_LP_A1, PPG_LP_A2);

    float rd_h1 = biquad_step(&ctx->ppg_red_hp1, red_raw_ac,
                              PPG_HP_B0, PPG_HP_B1, PPG_HP_B2, PPG_HP_A1, PPG_HP_A2);
    float rd_h2 = biquad_step(&ctx->ppg_red_hp2, rd_h1,
                              PPG_HP_B0, PPG_HP_B1, PPG_HP_B2, PPG_HP_A1, PPG_HP_A2);
    float rd_l1 = biquad_step(&ctx->ppg_red_lp1, rd_h2,
                              PPG_LP_B0, PPG_LP_B1, PPG_LP_B2, PPG_LP_A1, PPG_LP_A2);
    float red_bp = biquad_step(&ctx->ppg_red_lp2, rd_l1,
                               PPG_LP_B0, PPG_LP_B1, PPG_LP_B2, PPG_LP_A1, PPG_LP_A2);
#ifdef KX_DSP_ENABLE_TRACE
    ctx->trace_sample.ir_dc_ema = ctx->ppg_ir_dc_ema;
    ctx->trace_sample.ir_dc_slow = ctx->ppg_ir_dc_slow;
    ctx->trace_sample.red_dc_ema = ctx->ppg_red_dc_ema;
    ctx->trace_sample.ir_raw_ac = ir_raw_ac;
    ctx->trace_sample.red_raw_ac = red_raw_ac;
    ctx->trace_sample.ir_hp = ir_h2;
    ctx->trace_sample.red_hp = rd_h2;
    ctx->trace_sample.ir_bp = ir_bp;
    ctx->trace_sample.red_bp = red_bp;
    ctx->trace_sample.optical_unstable = (ctx->live_optical_unstable || ctx->live_optical_cooldown > 0U);
    ctx->trace_sample.saturated = (ctx->live_saturated || ctx->live_sat_cooldown > 0U);
#endif

    ctx->ppg_count++;
    ctx->ppg_ir_dc_sum += (double)f_ir;
    ctx->ppg_red_dc_sum += (double)f_red;

    if (f_ir < KX_DSP_WEARING_IR_THRESHOLD) {
        if (ctx->live_off_samples < 1000U) {
            ctx->live_off_samples++;
        }
        /* Debounce full HR tracker clear by 0.5s (25 samples) so brief lift during strong motion keeps hold-over */
        reset_live_ppg_trackers(ctx, ctx->live_off_samples >= 25U);
        reset_ppg_bandpass(ctx);
        ctx->ppg_sample_index++;
        return;
    }
    ctx->live_off_samples = 0U;

    bool heavy_motion = (ctx->live_acc_dyn_ema_g > ACC_HEAVY_MOTION_G);
    bool ac_ok = !sample_sat && (ctx->live_sat_cooldown == 0U) && !heavy_motion &&
                 (ctx->ppg_ir_dc_ema >= KX_DSP_WEARING_IR_THRESHOLD) &&
                 (fabsf(ir_raw_ac) < (0.20f * ctx->ppg_ir_dc_ema));
    bool clean_sample = ac_ok && !ctx->live_optical_unstable;

    /* Always keep live_ir_ac_sq_ema tracking on ac_ok so PI spike decays naturally once leak ends */
    if (ac_ok) {
        float ir_sq = ir_bp * ir_bp;
        float red_sq = red_bp * red_bp;
        if (ctx->live_ir_ac_sq_ema <= 0.0f) {
            ctx->live_ir_ac_sq_ema = ir_sq;
            ctx->live_red_ac_sq_ema = red_sq;
        } else {
            ctx->live_ir_ac_sq_ema += 0.04f * (ir_sq - ctx->live_ir_ac_sq_ema);
            ctx->live_red_ac_sq_ema += 0.04f * (red_sq - ctx->live_red_ac_sq_ema);
        }
    }

    /* Only accumulate clean epoch AC energy & slow PI baseline when optically stable */
    if (clean_sample) {
        ctx->ppg_clean_ac_count++;
        ctx->ppg_ir_ac_sq_sum += (double)ir_bp * (double)ir_bp;
        ctx->ppg_red_ac_sq_sum += (double)red_bp * (double)red_bp;

        if (ctx->live_hr_tracked > 0.0f && ctx->ppg_ir_dc_ema > 1.0f && ctx->live_ir_ac_sq_ema > 0.0f) {
            float pi_now = (sqrtf(ctx->live_ir_ac_sq_ema) / ctx->ppg_ir_dc_ema) * 100.0f;
            if (ctx->live_pi_base_pct <= 0.0f) {
                ctx->live_pi_base_pct = pi_now;
            } else {
                ctx->live_pi_base_pct += 0.01f * (pi_now - ctx->live_pi_base_pct);
            }
        }
    }

    /* Keep 5s spectral ring time-aligned (skip first 0.2s HPF startup transient;
     * blank saturated clips & active optical-leak transients + 0.5s IIR settle so huge
     * ambient-light waves do not poison the 5s Goertzel buffer after contact recovers). */
    if (ctx->ppg_ir_dc_ema >= KX_DSP_WEARING_IR_THRESHOLD) {
        if (ctx->live_warmup_skip > 0U) {
            ctx->live_warmup_skip--;
        } else {
            bool blank_bp = sample_sat || (ctx->live_optical_cooldown > 50U);
            ctx->live_ir_bp_ring[ctx->live_bp_head]  = blank_bp ? 0.0f : ir_bp;
            ctx->live_red_bp_ring[ctx->live_bp_head] = blank_bp ? 0.0f : red_bp;
#ifdef KX_DSP_ENABLE_TRACE
            ctx->trace_sample.ir_ring_in = blank_bp ? 0.0f : ir_bp;
            ctx->trace_sample.red_ring_in = blank_bp ? 0.0f : red_bp;
            ctx->trace_sample.blanked = blank_bp;
#endif
            ctx->live_bp_head = (uint16_t)((ctx->live_bp_head + 1U) % KX_DSP_SPEC_WINDOW);
            if (ctx->live_bp_count < KX_DSP_SPEC_WINDOW) {
                ctx->live_bp_count++;
            }

            /* Fast-Acquire cadence: 0.25s (12 samples) during 1.8..2.5s window, 0.5s (25 samples) once >= 2.5s
             * (ensures 2-frame consistency checks are at least 0.5s apart to prevent noise false-locks) */
            uint32_t spec_step = (ctx->live_hr_tracked <= 0.0f && ctx->live_bp_count < 125U) ? 12U : 25U;
            if (ctx->live_bp_count >= KX_DSP_SPEC_MIN_WINDOW &&
                (ctx->live_ppg_samples % spec_step) == 0U) {
                update_spectral_hr_spo2(ctx);
            }
        }
    }

    /* Motion-gated & saturation-gated adaptive peak detector with parabolic sub-sample IBI */
    if (clean_sample) {
        float abs_bp = fabsf(ir_bp);
        if (abs_bp > ctx->ppg_ir_ac_env) {
            ctx->ppg_ir_ac_env += 0.25f * (abs_bp - ctx->ppg_ir_ac_env);
        } else {
            ctx->ppg_ir_ac_env += 0.02f * (abs_bp - ctx->ppg_ir_ac_env);
        }

        /* Wrist-capable adaptive peak threshold (floor = 5.0 counts for PI >= 0.02%) */
        float peak_thresh = 0.40f * ctx->ppg_ir_ac_env;
        if (peak_thresh < 5.0f) peak_thresh = 5.0f;
#ifdef KX_DSP_ENABLE_TRACE
        ctx->trace_sample.peak_thresh = peak_thresh;
#endif

        /* Dynamic refractory period guided by tracked HR (eliminates dicrotic double-peaks) */
        double min_refractory = 18.0; /* 360 ms base */
        float ref_hr = (ctx->live_hr_tracked > 0.0f) ? ctx->live_hr_tracked
                       : ((ctx->live_spec_conf >= 0.42f) ? ctx->live_spec_hr : 0.0f);
        if (ref_hr >= 40.0f && ref_hr <= 165.0f) {
            double period_samples = 3000.0 / (double)ref_hr;
            double dyn_refrac = 0.65 * period_samples;
            if (dyn_refrac > min_refractory) {
                min_refractory = dyn_refrac;
            }
        }

        if (ctx->ppg_sample_index >= 2U &&
            ctx->ppg_ir_ac_prev1 > ctx->ppg_ir_ac_prev2 &&
            ctx->ppg_ir_ac_prev1 >= ir_bp &&
            ctx->ppg_ir_ac_prev1 > peak_thresh) {

            /* Parabolic 3-point interpolation for ~1-2 ms IBI precision (fixes 20ms RMSSD inflation) */
            double ym1 = (double)ctx->ppg_ir_ac_prev2;
            double y0  = (double)ctx->ppg_ir_ac_prev1;
            double yp1 = (double)ir_bp;
            double denom = ym1 - 2.0 * y0 + yp1;
            double frac = 0.0;
            if (fabs(denom) > 1e-9) {
                frac = 0.5 * (ym1 - yp1) / denom;
                if (frac < -0.5) frac = -0.5;
                else if (frac > 0.5) frac = 0.5;
            }
            double peak_pos = (double)(ctx->ppg_sample_index - 1U) + frac;

            if (ctx->ppg_has_last_peak) {
                double diff_samples = peak_pos - ctx->ppg_last_peak_pos;
                if (diff_samples >= min_refractory) {
                    double ibi_ms_f = diff_samples * 20.0; /* 50 Hz -> 20 ms/sample */
                    if (ibi_ms_f >= 360.0 && ibi_ms_f <= 1600.0) { /* 37.5..166 bpm */
                        uint16_t ibi_ms = (uint16_t)(ibi_ms_f + 0.5);
                        if (ctx->ibi_count < KX_DSP_MAX_IBIS_PER_EPOCH) {
                            ctx->ibi_ms[ctx->ibi_count++] = ibi_ms;
                        }
                        ctx->live_ibi_ring[ctx->live_ibi_head] = ibi_ms;
                        ctx->live_ibi_head = (uint8_t)((ctx->live_ibi_head + 1U) % KX_DSP_LIVE_IBI_WINDOW);
                        if (ctx->live_ibi_count < KX_DSP_LIVE_IBI_WINDOW) {
                            ctx->live_ibi_count++;
                        }
                        ctx->live_since_beat_samples = 0U;
                    }
                    ctx->ppg_last_peak_pos = peak_pos;
#ifdef KX_DSP_ENABLE_TRACE
                    ctx->trace_sample.peak_event = 1U;
#endif
                }
#ifdef KX_DSP_ENABLE_TRACE
                else {
                    ctx->trace_sample.peak_event = 2U; /* Rejected by dynamic refractory period (e.g. dicrotic notch) */
                }
#endif
            } else {
                ctx->ppg_last_peak_pos = peak_pos;
                ctx->ppg_has_last_peak = true;
#ifdef KX_DSP_ENABLE_TRACE
                ctx->trace_sample.peak_event = 1U;
#endif
            }
        }
    } else {
        /* Break peak chain across heavy motion/saturation gap so interval doesn't bridge artifact */
        ctx->ppg_has_last_peak = false;
    }

    if (ctx->live_since_beat_samples > 150U) { /* > 3.0s @ 50Hz without a valid beat */
        ctx->live_ibi_count = 0U;
        ctx->live_ibi_head = 0U;
    }

    ctx->ppg_ir_ac_prev2 = ctx->ppg_ir_ac_prev1;
    ctx->ppg_ir_ac_prev1 = ir_bp;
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

bool kx_dsp_is_wearing_instant(const kx_dsp_epoch_ctx_t *ctx) {
    if (ctx == NULL || ctx->live_ppg_samples == 0U) return false;
    return (ctx->live_last_ir_raw >= (uint32_t)KX_DSP_WEARING_IR_THRESHOLD) &&
           (ctx->ppg_ir_dc_ema >= KX_DSP_WEARING_IR_THRESHOLD);
}

/** Compute median IBI HR and relative IQR spread (0.0 = perfectly steady, >0.25 = noisy) */
static float compute_median_ibi_hr(const uint16_t *ring, uint8_t n, float *out_spread) {
    if (out_spread != NULL) *out_spread = 1.0f;
    if (n < 3U) return 0.0f;
    uint16_t sorted[KX_DSP_LIVE_IBI_WINDOW];
    if (n > KX_DSP_LIVE_IBI_WINDOW) n = KX_DSP_LIVE_IBI_WINDOW;
    for (uint8_t i = 0; i < n; i++) {
        sorted[i] = ring[i];
    }
    for (uint8_t i = 1; i < n; i++) {
        uint16_t key = sorted[i];
        int j = (int)i - 1;
        while (j >= 0 && sorted[j] > key) {
            sorted[j + 1] = sorted[j];
            j--;
        }
        sorted[j + 1] = key;
    }
    double median_ibi_ms = ((n & 1U) != 0U)
                               ? (double)sorted[n / 2U]
                               : 0.5 * ((double)sorted[(n / 2U) - 1U] + (double)sorted[n / 2U]);
    if (median_ibi_ms < 360.0 || median_ibi_ms > 1600.0) {
        return 0.0f;
    }
    if (out_spread != NULL) {
        double iqr = (double)(sorted[(n * 3U) / 4U] - sorted[n / 4U]);
        *out_spread = (float)(iqr / median_ibi_ms);
    }
    return (float)(60000.0 / median_ibi_ms);
}

void kx_dsp_get_live_vitals(const kx_dsp_epoch_ctx_t *ctx, kx_dsp_live_vitals_t *out) {
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    if (ctx == NULL || ctx->live_ppg_samples == 0U) return;

    out->ir_dc = ctx->ppg_ir_dc_ema;
    out->red_dc = ctx->ppg_red_dc_ema;
    out->last_r_val = ctx->live_spec_r_val;
    out->valid_ibi_count = ctx->live_ibi_count;
    out->acf_corr = ctx->live_spec_conf;
    out->red_ir_coh = ctx->live_red_ir_coh;
    out->acc_dyn_mg = clamp_u16((double)ctx->live_acc_dyn_ema_g * 1000.0);
    out->saturated = (ctx->live_saturated || ctx->live_sat_cooldown > 0U);
    out->motion_masked = ctx->live_motion_masked;
    out->optical_unstable = (ctx->live_optical_unstable || ctx->live_optical_cooldown > 0U);
    out->spec_psr = ctx->live_spec_psr;

    bool wearing = (ctx->live_last_ir_raw >= (uint32_t)KX_DSP_WEARING_IR_THRESHOLD) &&
                   (ctx->ppg_ir_dc_ema >= KX_DSP_WEARING_IR_THRESHOLD);
    out->wearing = wearing;
    if (!wearing || ctx->live_ppg_samples < 25U) {
        return;
    }

    double rms_ir = sqrt((double)ctx->live_ir_ac_sq_ema);
    double pi_pct = (ctx->ppg_ir_dc_ema > 1.0f)
                        ? ((rms_ir / (double)ctx->ppg_ir_dc_ema) * 100.0)
                        : 0.0;
    out->pi_pct = (float)pi_pct;

    float ibi_spread = 1.0f;
    float ibi_hr = compute_median_ibi_hr(ctx->live_ibi_ring, ctx->live_ibi_count, &ibi_spread);
    bool ibi_tight = (ibi_hr > 0.0f && ctx->live_ibi_count >= 4U && ibi_spread <= 0.25f);

    /* Wrist-aware SQI combining perfusion, Red-IR spectral confidence, 3-axis ACC motion & saturation */
    uint16_t acc_dyn_mg = out->acc_dyn_mg;
    int score = 30;
    if (pi_pct >= 0.05 && pi_pct <= 12.0) score += 20;
    else if (pi_pct >= 0.008 && pi_pct <= 12.0) score += 12;

    int spec_pts = 0;
    if (ctx->live_spec_conf >= 0.48f && ctx->live_red_ir_coh >= 0.55f) spec_pts = 40;
    else if (ctx->live_spec_conf >= 0.36f && ctx->live_red_ir_coh >= 0.40f) spec_pts = 34;
    else if (ctx->live_spec_conf >= 0.28f && ctx->live_red_ir_coh >= 0.30f) spec_pts = 26;
    else if (ctx->live_hr_tracked > 0.0f && ctx->live_hr_hold_ticks > 0U) spec_pts = 22;

    bool spec_unimodal_ok = (ctx->live_bp_count < KX_DSP_SPEC_MIN_WINDOW ||
                             ctx->live_spec_psr == 0.0f ||
                             ctx->live_spec_psr >= 1.65f);
    int ibi_pts = (ibi_tight && pi_pct >= 0.008 && ctx->live_red_ir_coh >= 0.35f &&
                   spec_unimodal_ok &&
                   (ctx->live_bp_count < KX_DSP_SPEC_MIN_WINDOW || ctx->live_spec_conf >= 0.26f))
                      ? 24
                      : 0;
    score += (spec_pts > ibi_pts) ? spec_pts : ibi_pts;

    if (acc_dyn_mg < 45U) score += 10;
    else if (acc_dyn_mg > 140U) score -= 30;
    else if (acc_dyn_mg > 80U) score -= 12;

    if (out->saturated) score -= 45;
    if (out->optical_unstable) score -= 20;
    if (ctx->live_spec_psr > 0.0f && ctx->live_spec_psr < 1.65f) score -= 18;
    if (ctx->buzzer_active) score -= 20;

    if (score < 0) score = 0;
    if (score > 100) score = 100;
    out->sqi = (uint8_t)score;

    if (ctx->live_ibi_count > 0U) {
        uint8_t last_idx = (uint8_t)((ctx->live_ibi_head + KX_DSP_LIVE_IBI_WINDOW - 1U) %
                                     KX_DSP_LIVE_IBI_WINDOW);
        out->last_ibi_ms = ctx->live_ibi_ring[last_idx];
    }

    if (!out->saturated) {
        if (ctx->live_hr_tracked > 0.0f && ctx->live_hr_hold_ticks > 0U) {
            /* Commercial-watch motion hold-over: keep displaying steady last locked HR through
             * strong arm motion (up to 12s) instead of blanking the screen to "--" whenever SQI dips. */
            float smooth_hr = (ctx->live_hr_avg_count > 0U)
                                  ? compute_trimmed_mean(ctx->live_hr_avg_ring, ctx->live_hr_avg_count)
                                  : ctx->live_hr_tracked;
            out->hr_bpm = smooth_hr;
            out->hr_valid = true;
        } else if (out->sqi >= KX_DSP_SQI_VALID_THRESHOLD && ibi_pts > 0) {
            out->hr_bpm = ibi_hr;
            out->hr_valid = true;
        }
    }

    /* Live SpO2 from Frequency-Domain Slew-Limited Tracker + 6-tick (~3s) trimmed average */
    if (!out->saturated && out->sqi >= KX_DSP_SQI_VALID_THRESHOLD &&
        ctx->live_spo2_tracked >= 70.0f && ctx->live_spo2_tracked <= 100.0f) {
        out->spo2_pct = (ctx->live_spo2_avg_count > 0U)
                            ? compute_trimmed_mean(ctx->live_spo2_avg_ring, ctx->live_spo2_avg_count)
                            : ctx->live_spo2_tracked;
        out->spo2_valid = true;
    }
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

    /* --- 1. ACC features (preserved 1:1 with docs/03_ml_sleep_wake_spec.md Section 2.1) --- */
    uint16_t acc_enmo_mg = 0;
    uint16_t acc_dyn_mg = clamp_u16((double)ctx->live_acc_dyn_ema_g * 1000.0);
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

        if (acc_enmo_mg > 120U || out_rec->acc_mad_mg > 100U) {
            flags |= KX_FLAG_MOTION_ARTIFACT;
        }
    }

    /* --- 2. Wearing & Skin Temperature (TMP117 — only valid when wrist contacts copper pad) --- */
    bool wearing = kx_dsp_is_wearing(ctx);
    if (wearing) {
        flags |= KX_FLAG_WEARING;
        if (ctx->temp_valid) {
            out_rec->temp_c_x100 = clamp_i16((double)ctx->temp_c * 100.0, -4000, 8500);
            flags |= KX_FLAG_TEMP_VALID;
        }
    }

    /* --- 3. PPG, HR, RMSSD, SpO2, SQI --- */

    uint8_t sqi = 0;
    if (wearing && ctx->ppg_count > 50U) {
        double mean_ir = ctx->ppg_ir_dc_sum / (double)ctx->ppg_count;
        double mean_red = ctx->ppg_red_dc_sum / (double)ctx->ppg_count;
        double rms_ir = (ctx->ppg_clean_ac_count > 25U)
                            ? sqrt(ctx->ppg_ir_ac_sq_sum / (double)ctx->ppg_clean_ac_count)
                            : 0.0;
        double rms_red = (ctx->ppg_clean_ac_count > 25U)
                             ? sqrt(ctx->ppg_red_ac_sq_sum / (double)ctx->ppg_clean_ac_count)
                             : 0.0;

        /* Compute SQI (0..100) from clean perfusion index, beat/spectral quality, and motion */
        double pi_pct = (mean_ir > 1.0) ? ((rms_ir / mean_ir) * 100.0) : 0.0;
        int score = 30;
        if (pi_pct >= 0.06 && pi_pct <= 12.0) score += 20;
        else if (pi_pct >= 0.015 && pi_pct <= 12.0) score += 12;

        int beat_pts = 0;
        if (ctx->ibi_count >= 10U) beat_pts = 40;
        else if (ctx->ibi_count >= 4U) beat_pts = 25;
        if (ctx->epoch_spec_hr_w >= 4.0 && beat_pts < 40) beat_pts = 40;
        else if (ctx->live_spec_conf >= 0.50f && beat_pts < 40) beat_pts = 40;
        else if (ctx->live_spec_conf >= 0.36f && beat_pts < 30) beat_pts = 30;
        score += beat_pts;

        uint16_t motion_ref_mg = (out_rec->acc_mad_mg > acc_enmo_mg) ? out_rec->acc_mad_mg : acc_enmo_mg;
        if (motion_ref_mg < 40U && acc_dyn_mg < 60U) score += 10;
        else if (motion_ref_mg > 120U) score -= 25;
        if (ctx->buzzer_active) score -= 20;
        if (ctx->live_saturated) score -= 35;

        if (score < 0) score = 0;
        if (score > 100) score = 100;
        sqi = (uint8_t)score;

        double epoch_spec_hr = (ctx->epoch_spec_hr_w > 0.5)
                                   ? (ctx->epoch_spec_hr_wsum / ctx->epoch_spec_hr_w)
                                   : (double)ctx->live_hr_tracked;

        if (sqi >= KX_DSP_SQI_VALID_THRESHOLD) {
            /* Filter IBIs consistently around spectral reference HR (rejects missed/false wrist peaks) */
            uint16_t clean_ibis[KX_DSP_MAX_IBIS_PER_EPOCH];
            uint16_t clean_n = 0;
            double ref_ibi = (epoch_spec_hr >= 40.0 && epoch_spec_hr <= 165.0)
                                 ? (60000.0 / epoch_spec_hr)
                                 : 0.0;
            for (uint16_t i = 0; i < ctx->ibi_count; i++) {
                double ibi = (double)ctx->ibi_ms[i];
                if (ref_ibi > 0.0) {
                    if (fabs(ibi - ref_ibi) <= 0.22 * ref_ibi) {
                        clean_ibis[clean_n++] = ctx->ibi_ms[i];
                    }
                } else {
                    clean_ibis[clean_n++] = ctx->ibi_ms[i];
                }
            }
            out_rec->ibi_count = clean_n;

            if (clean_n >= 4U) {
                double hr_sum = 0.0;
                double hrs[KX_DSP_MAX_IBIS_PER_EPOCH];
                for (uint16_t i = 0; i < clean_n; i++) {
                    hrs[i] = 60000.0 / (double)clean_ibis[i];
                    hr_sum += hrs[i];
                }
                double ibi_hr_mean = hr_sum / (double)clean_n;
                double var_sum = 0.0;
                for (uint16_t i = 0; i < clean_n; i++) {
                    double d = hrs[i] - ibi_hr_mean;
                    var_sum += d * d;
                }
                double hr_std = sqrt(var_sum / (double)clean_n);

                /* Blend epoch spectral HR with clean IBI HR so 30s epoch stays consistent with live */
                double final_hr = (epoch_spec_hr >= 40.0)
                                      ? (0.60 * epoch_spec_hr + 0.40 * ibi_hr_mean)
                                      : ibi_hr_mean;

                out_rec->hr_mean_x10 = clamp_u16(final_hr * 10.0);
                out_rec->hr_std_x10 = clamp_u16(hr_std * 10.0);
                flags |= KX_FLAG_HR_VALID;

                /* RMSSD valid when clean_n >= 10 and sqi >= 60 (per docs/03 spec) */
                if (clean_n >= 10U) {
                    double diff_sq_sum = 0.0;
                    uint16_t valid_pairs = 0;
                    for (uint16_t i = 1; i < clean_n; i++) {
                        double d = (double)clean_ibis[i] - (double)clean_ibis[i - 1];
                        if (fabs(d) < 300.0) { /* Reject ectopic/gap jumps */
                            diff_sq_sum += d * d;
                            valid_pairs++;
                        }
                    }
                    if (valid_pairs >= 5U) {
                        double rmssd = sqrt(diff_sq_sum / (double)valid_pairs);
                        out_rec->rmssd_ms_x10 = clamp_u16(rmssd * 10.0);
                    }
                }
            } else if (epoch_spec_hr >= 40.0 && epoch_spec_hr <= 165.0) {
                /* Spectral-only fallback for very low-PI wrist epochs */
                out_rec->hr_mean_x10 = clamp_u16(epoch_spec_hr * 10.0);
                out_rec->hr_std_x10 = 0U;
                flags |= KX_FLAG_HR_VALID;
            }
        } else {
            out_rec->ibi_count = ctx->ibi_count;
        }

        /* Epoch SpO2: prefer clean spectral-peak accumulated SpO2; fallback to motion-gated RMS */
        if (sqi >= KX_DSP_SQI_VALID_THRESHOLD && !ctx->live_saturated) {
            if (ctx->epoch_spec_spo2_w > 0.2) {
                double spo2 = ctx->epoch_spec_spo2_wsum / ctx->epoch_spec_spo2_w;
                if (spo2 >= 70.0 && spo2 <= 100.0) {
                    out_rec->spo2_mean_x10 = clamp_u16(spo2 * 10.0);
                    flags |= KX_FLAG_SPO2_VALID;
                }
            } else if (ctx->ppg_clean_ac_count > 50U &&
                       mean_red > 2000.0 && rms_ir > 3.0 &&
                       ((ctx->live_bp_count < KX_DSP_SPEC_MIN_WINDOW) || (ctx->live_red_ir_coh >= 0.45f))) {
                double r_val = (rms_red / mean_red) / (rms_ir / mean_ir);
                double spo2 = spo2_from_r(r_val);
                if (spo2 >= 70.0 && spo2 <= 100.0) {
                    out_rec->spo2_mean_x10 = clamp_u16(spo2 * 10.0);
                    flags |= KX_FLAG_SPO2_VALID;
                }
            }
        }
    }

    out_rec->ppg_sqi = sqi;
    out_rec->flags = flags;
    kx_epoch_record_finalize_crc(out_rec);

    kx_dsp_epoch_reset(ctx);
}
