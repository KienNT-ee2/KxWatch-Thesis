#pragma once

/**
 * @file kx_sleep_algo.h
 * @brief Tier 3 Pure C On-Device Sleep/Wake Classifier Hook (Phase 2 - A3) &
 *        Clinical Sleep Metrics Calculator (TST, SOL, WASO, SE).
 *        ZERO ESP-IDF dependencies — unit-testable on host PC via gcc.
 */

#include <stdbool.h>
#include <stdint.h>
#include "kx_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KX_ALGO_HISTORY_EPOCHS  10U /* 5-minute causal rolling window */

typedef struct {
    float enmo_hist[KX_ALGO_HISTORY_EPOCHS];
    float hr_hist[KX_ALGO_HISTORY_EPOCHS];
    float temp_hist[KX_ALGO_HISTORY_EPOCHS];
    uint16_t count;
    uint16_t head;
    /* Online causal baseline trackers */
    float hr_baseline;
    float temp_baseline;
    bool  hr_baseline_valid;
    bool  temp_baseline_valid;
} kx_sleep_algo_ctx_t;

typedef struct {
    float tib_min;   /* Time in Bed (minutes) */
    float tst_min;   /* Total Sleep Time (minutes) */
    float sol_min;   /* Sleep Onset Latency (minutes) */
    float waso_min;  /* Wake After Sleep Onset (minutes) */
    float se_pct;    /* Sleep Efficiency = 100 * TST / TIB (%) */
    uint16_t sleep_epochs;
    uint16_t wake_epochs;
} kx_sleep_metrics_t;

void kx_sleep_algo_init(kx_sleep_algo_ctx_t *ctx);

/**
 * @brief Predict Sleep probability for one 30s epoch (0..255, where 255 = 1.0 Sleep).
 *        Sets rec->edge_sleep_prob, KX_FLAG_EDGE_PRED_VALID, and updates rec->crc16.
 */
uint8_t kx_sleep_algo_predict_epoch(kx_sleep_algo_ctx_t *ctx, kx_epoch_record_t *rec);

/**
 * @brief Compute clinical night-level metrics (TIB, TST, SOL, WASO, SE) from a
 *        sequence of epoch sleep probabilities (0..255) with 3-epoch smoothing
 *        and Webster minimum-bout rescoring.
 */
void kx_sleep_algo_compute_metrics(const uint8_t *sleep_probs_u8,
                                   uint16_t n_epochs,
                                   uint8_t prob_threshold_u8,
                                   kx_sleep_metrics_t *out_metrics);

#ifdef __cplusplus
}
#endif
