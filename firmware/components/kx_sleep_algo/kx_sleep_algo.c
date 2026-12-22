#include "kx_sleep_algo.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

void kx_sleep_algo_init(kx_sleep_algo_ctx_t *ctx) {
    if (ctx == NULL) return;
    memset(ctx, 0, sizeof(*ctx));
}

/*
 * Phase 2 (A3) drop-in inference hook:
 * Currently implements a hardware-invariant multi-sensor causal logistic model
 * (ACC ENMO + Angle Change + Relative HR + Relative Skin Temp) so Phase 1/Mock
 * pipelines can be validated end-to-end. Replace this inner function with the
 * exported emlearn/m2cgen LightGBM/RF C function once trained on DREAMT + PhysioNet.
 */
static float kx_a3_model_score(float enmo_log_mean,
                               float angle_chg_deg,
                               float hr_rel_bpm,
                               bool has_hr,
                               float temp_delta_c,
                               bool has_temp) {
    /* High movement strongly favors Wake (negative logit); stillness favors Sleep */
    float logit = 2.6f - 0.95f * enmo_log_mean - 0.04f * angle_chg_deg;

    if (has_hr) {
        /* Lower HR relative to causal baseline favors Sleep */
        logit += -0.09f * hr_rel_bpm;
    }
    if (has_temp) {
        /* Wrist skin vasodilation (+0.3..+1.2 C) favors Sleep */
        logit += 0.65f * temp_delta_c;
    }

    float prob = 1.0f / (1.0f + expf(-logit));
    if (prob < 0.0f) prob = 0.0f;
    if (prob > 1.0f) prob = 1.0f;
    return prob;
}

uint8_t kx_sleep_algo_predict_epoch(kx_sleep_algo_ctx_t *ctx, kx_epoch_record_t *rec) {
    if (ctx == NULL || rec == NULL) return 0;

    float enmo_log = log1pf((float)rec->acc_enmo_mg);
    float angle_chg = (float)rec->acc_angle_chg_x10 / 10.0f;

    bool has_hr = ((rec->flags & KX_FLAG_HR_VALID) != 0) && (rec->hr_mean_x10 != KX_INVALID_U16);
    float hr_bpm = has_hr ? ((float)rec->hr_mean_x10 / 10.0f) : 0.0f;
    if (has_hr) {
        if (!ctx->hr_baseline_valid) {
            ctx->hr_baseline = hr_bpm;
            ctx->hr_baseline_valid = true;
        } else {
            ctx->hr_baseline += 0.05f * (hr_bpm - ctx->hr_baseline);
        }
    }

    bool has_temp = ((rec->flags & KX_FLAG_TEMP_VALID) != 0) && (rec->temp_c_x100 != KX_INVALID_I16);
    float temp_c = has_temp ? ((float)rec->temp_c_x100 / 100.0f) : 0.0f;
    if (has_temp) {
        if (!ctx->temp_baseline_valid) {
            ctx->temp_baseline = temp_c;
            ctx->temp_baseline_valid = true;
        } else {
            ctx->temp_baseline += 0.02f * (temp_c - ctx->temp_baseline);
        }
    }

    /* Update 5-minute causal ring buffer */
    ctx->enmo_hist[ctx->head] = enmo_log;
    ctx->hr_hist[ctx->head] = hr_bpm;
    ctx->temp_hist[ctx->head] = temp_c;
    ctx->head = (uint16_t)((ctx->head + 1U) % KX_ALGO_HISTORY_EPOCHS);
    if (ctx->count < KX_ALGO_HISTORY_EPOCHS) {
        ctx->count++;
    }

    /* Causal rolling mean of enmo_log */
    float enmo_sum = 0.0f;
    for (uint16_t i = 0; i < ctx->count; i++) {
        enmo_sum += ctx->enmo_hist[i];
    }
    float enmo_mean = enmo_sum / (float)ctx->count;

    float hr_rel = has_hr ? (hr_bpm - ctx->hr_baseline) : 0.0f;
    float temp_delta = has_temp ? (temp_c - ctx->temp_baseline) : 0.0f;

    float prob = kx_a3_model_score(enmo_mean, angle_chg, hr_rel, has_hr, temp_delta, has_temp);
    if ((rec->flags & KX_FLAG_WEARING) == 0) {
        prob = 0.0f; /* Off-wrist cannot be classified as Sleep */
    }

    uint8_t prob_u8 = (uint8_t)(prob * 255.0f + 0.5f);
    rec->edge_sleep_prob = prob_u8;
    rec->flags |= KX_FLAG_EDGE_PRED_VALID;
    kx_epoch_record_finalize_crc(rec);
    return prob_u8;
}

void kx_sleep_algo_compute_metrics(const uint8_t *sleep_probs_u8,
                                   uint16_t n_epochs,
                                   uint8_t prob_threshold_u8,
                                   kx_sleep_metrics_t *out_metrics) {
    if (out_metrics == NULL) return;
    memset(out_metrics, 0, sizeof(*out_metrics));
    if (sleep_probs_u8 == NULL || n_epochs == 0) return;

    /* 3-epoch centered moving average + threshold classification (heap-allocated to protect task stack) */
    uint16_t n = (n_epochs > 1440U) ? 1440U : n_epochs;
    uint8_t *pred = (uint8_t *)malloc(n);
    if (pred == NULL) {
        return;
    }

    for (uint16_t i = 0; i < n; i++) {
        uint32_t sum = sleep_probs_u8[i];
        uint32_t cnt = 1;
        if (i > 0) {
            sum += sleep_probs_u8[i - 1];
            cnt++;
        }
        if (i + 1 < n) {
            sum += sleep_probs_u8[i + 1];
            cnt++;
        }
        uint8_t avg = (uint8_t)(sum / cnt);
        pred[i] = (avg >= prob_threshold_u8) ? 1U : 0U;
    }

    /* Minimum-Bout Rule (Webster-like): remove isolated 1-epoch Sleep surrounded by Wake */
    for (uint16_t i = 1; i + 1 < n; i++) {
        if (pred[i] == 1U && pred[i - 1] == 0U && pred[i + 1] == 0U) {
            pred[i] = 0U;
        }
    }

    /* Sleep Onset = first run of >= 2 consecutive Sleep epochs (or first Sleep if short test) */
    int32_t onset_idx = -1;
    int32_t last_sleep_idx = -1;
    for (uint16_t i = 0; i < n; i++) {
        if (pred[i] == 1U) {
            last_sleep_idx = (int32_t)i;
            if (onset_idx < 0 && (i + 1 < n && pred[i + 1] == 1U)) {
                onset_idx = (int32_t)i;
            }
        }
    }
    if (onset_idx < 0 && last_sleep_idx >= 0) {
        onset_idx = last_sleep_idx;
    }

    uint16_t sleep_ep = 0;
    uint16_t waso_ep = 0;
    for (uint16_t i = 0; i < n; i++) {
        if (pred[i] == 1U) {
            sleep_ep++;
        } else if (onset_idx >= 0 && (int32_t)i > onset_idx && (int32_t)i < last_sleep_idx) {
            waso_ep++;
        }
    }

    out_metrics->sleep_epochs = sleep_ep;
    out_metrics->wake_epochs = (uint16_t)(n - sleep_ep);
    out_metrics->tib_min = (float)n * 0.5f;
    out_metrics->tst_min = (float)sleep_ep * 0.5f;
    out_metrics->sol_min = (onset_idx >= 0) ? ((float)onset_idx * 0.5f) : out_metrics->tib_min;
    out_metrics->waso_min = (float)waso_ep * 0.5f;
    out_metrics->se_pct = (out_metrics->tib_min > 0.0f)
                              ? (100.0f * out_metrics->tst_min / out_metrics->tib_min)
                              : 0.0f;
    free(pred);
}
