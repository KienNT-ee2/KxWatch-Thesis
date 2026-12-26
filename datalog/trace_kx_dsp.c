/**
 * @file trace_kx_dsp.c
 * @brief Host-PC stage-by-stage trace runner for KxWatch kx_dsp (Tier-3 Pure C).
 *
 * Replays any 50 Hz raw PPG CSV recorded by datalog/record_ppg_raw.py through the
 * exact firmware kx_dsp.c compiled with -DKX_DSP_ENABLE_TRACE and writes:
 *   1) Per-sample 50 Hz stage trace CSV (raw -> DC EMA/slow -> AC -> HPF -> LPF/BP ->
 *      optical blanking -> adaptive peak detector -> physiological HR tracker)
 *   2) 124-bin Goertzel spectrum snapshot CSV (IR, Cross-before-ACC, ACC, Cross-after-ACC, Coh)
 *      at the requested snapshot timestamp (snap_t_sec).
 *
 * Build (auto-invoked by datalog/plot_ppg_raw.py --stages):
 *   gcc -O2 -Wall -Wextra -Werror -std=c11 -DKX_DSP_ENABLE_TRACE \
 *       -I../firmware/components/kx_protocol/include \
 *       -I../firmware/components/kx_dsp/include \
 *       ../firmware/components/kx_protocol/kx_protocol.c \
 *       ../firmware/components/kx_dsp/kx_dsp.c \
 *       trace_kx_dsp.c -lm -o trace_kx_dsp.exe
 *
 * Usage:
 *   trace_kx_dsp.exe <input_raw.csv> <out_stages.csv> <out_spec.csv> [snap_t_sec]
 */

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kx_dsp.h"

#ifndef KX_DSP_ENABLE_TRACE
#error "trace_kx_dsp.c must be compiled with -DKX_DSP_ENABLE_TRACE"
#endif

static void write_spec_snapshot(const char *path,
                                double snap_t_actual,
                                const kx_dsp_epoch_ctx_t *dsp) {
    FILE *fp = fopen(path, "w");
    if (fp == NULL) {
        fprintf(stderr, "[ERR] Cannot open spectrum output: %s\n", path);
        return;
    }
    fprintf(fp,
            "# snap_t=%.3f,window_n=%u,best_bpm=%u,second_bpm=%u,exact_bpm=%.2f,"
            "psr=%.3f,coh=%.3f,conf=%.3f,acc_rms_g=%.4f,acc_mask=%d,good_obs=%d\n",
            snap_t_actual,
            (unsigned)dsp->trace_spec.window_n,
            (unsigned)dsp->trace_spec.best_bpm,
            (unsigned)dsp->trace_spec.second_bpm,
            dsp->trace_spec.exact_bpm,
            dsp->trace_spec.psr,
            dsp->trace_spec.coh,
            dsp->trace_spec.conf,
            dsp->trace_spec.acc_rms_g,
            dsp->trace_spec.acc_mask_active ? 1 : 0,
            dsp->trace_spec.good_hr_obs ? 1 : 0);
    fprintf(fp, "bpm,p_ir,p_cross_raw,p_acc,p_cross_masked,coh\n");
    for (uint16_t b = 0U; b < KX_DSP_TRACE_SPEC_BINS; b++) {
        fprintf(fp, "%u,%.6e,%.6e,%.6e,%.6e,%.4f\n",
                (unsigned)(KX_DSP_TRACE_BPM_MIN + b),
                dsp->trace_spec.p_ir[b],
                dsp->trace_spec.p_cross_raw[b],
                dsp->trace_spec.p_acc[b],
                dsp->trace_spec.p_cross_masked[b],
                dsp->trace_spec.cohs[b]);
    }
    fclose(fp);
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "Usage: %s <raw.csv> <out_stages.csv> <out_spec.csv> [snap_t_sec]\n",
                argv[0]);
        return 1;
    }

    const char *in_path = argv[1];
    const char *stages_path = argv[2];
    const char *spec_path = argv[3];
    double req_snap_t = (argc >= 5) ? atof(argv[4]) : -1.0;

    FILE *fin = fopen(in_path, "r");
    if (fin == NULL) {
        fprintf(stderr, "[ERR] Cannot open input CSV: %s\n", in_path);
        return 1;
    }

    FILE *fout = fopen(stages_path, "w");
    if (fout == NULL) {
        fprintf(stderr, "[ERR] Cannot open stages output CSV: %s\n", stages_path);
        fclose(fin);
        return 1;
    }

    fprintf(fout,
            "t_s,ir_raw,red_raw,ir_dc_ema,ir_dc_slow,red_dc_ema,"
            "ir_raw_ac,red_raw_ac,ir_hp,red_hp,ir_bp,red_bp,"
            "ir_ring_in,red_ring_in,peak_thresh,peak_event,blanked,"
            "opt,sat,acc_dyn_mg,spec_hr,hr_tracked,hr_out,psr,coh,conf,sqi,hold_ticks\n");

    kx_dsp_epoch_ctx_t dsp;
    kx_dsp_live_vitals_t v;
    kx_dsp_epoch_init(&dsp);

    char line[512];
    /* Skip CSV header */
    if (fgets(line, sizeof(line), fin) == NULL) {
        fprintf(stderr, "[ERR] Empty CSV file: %s\n", in_path);
        fclose(fin);
        fclose(fout);
        return 1;
    }

    /* Check whether t_ms advances monotonically (some bringup logs had t_ms=0 on first block) */
    bool first_row = true;
    double t0_ms = 0.0;
    double last_t_s = -1.0;
    uint32_t sample_idx = 0U;

    bool snap_saved = false;
    kx_dsp_epoch_ctx_t best_snap_ctx;
    double best_snap_t = 0.0;
    double best_snap_err = 1e9;
    bool has_any_spec = false;

    while (fgets(line, sizeof(line), fin) != NULL) {
        double t_ms = 0.0;
        unsigned long red_ul = 0UL, ir_ul = 0UL;
        float ax = 0.0f, ay = 0.0f, az = 1.0f;
        int led_r = 0, led_ir = 0, alc = 0, opt_in = 0;
        float hr_in = 0.0f, coh_in = 0.0f;
        int sqi_in = 0;

        int parsed = sscanf(line,
                            "%lf,%lu,%lu,%f,%f,%f,%d,%d,%d,%d,%f,%d,%f",
                            &t_ms, &red_ul, &ir_ul, &ax, &ay, &az,
                            &led_r, &led_ir, &alc, &opt_in, &hr_in, &sqi_in, &coh_in);
        if (parsed < 6) {
            continue;
        }

        if (first_row) {
            t0_ms = t_ms;
            first_row = false;
        }
        double t_s = (t_ms - t0_ms) / 1000.0;
        /* Match 50 Hz fallback if t_ms stalled at 0 in early rows */
        if (sample_idx > 0U && t_s <= last_t_s) {
            t_s = (double)sample_idx / 50.0;
        }
        last_t_s = t_s;

        /* Hardware cadence: ACC @ 25 Hz (every 2nd PPG sample), PPG @ 50 Hz */
        if ((sample_idx % 2U) == 0U) {
            kx_dsp_feed_acc(&dsp, ax, ay, az, false);
        }
        if (parsed >= 9 && alc > 0) {
            kx_dsp_flag_ambient_ovf(&dsp);
        }
        kx_dsp_feed_ppg(&dsp, (uint32_t)red_ul, (uint32_t)ir_ul, false);
        kx_dsp_get_live_vitals(&dsp, &v);

        fprintf(fout,
                "%.3f,%.1f,%.1f,%.2f,%.2f,%.2f,"
                "%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,"
                "%.3f,%.3f,%.3f,%u,%d,"
                "%d,%d,%u,%.2f,%.2f,%.2f,%.3f,%.3f,%.3f,%u,%u\n",
                t_s,
                dsp.trace_sample.ir_raw,
                dsp.trace_sample.red_raw,
                dsp.trace_sample.ir_dc_ema,
                dsp.trace_sample.ir_dc_slow,
                dsp.trace_sample.red_dc_ema,
                dsp.trace_sample.ir_raw_ac,
                dsp.trace_sample.red_raw_ac,
                dsp.trace_sample.ir_hp,
                dsp.trace_sample.red_hp,
                dsp.trace_sample.ir_bp,
                dsp.trace_sample.red_bp,
                dsp.trace_sample.ir_ring_in,
                dsp.trace_sample.red_ring_in,
                dsp.trace_sample.peak_thresh,
                (unsigned)dsp.trace_sample.peak_event,
                dsp.trace_sample.blanked ? 1 : 0,
                dsp.trace_sample.optical_unstable ? 1 : 0,
                dsp.trace_sample.saturated ? 1 : 0,
                (unsigned)v.acc_dyn_mg,
                dsp.live_spec_hr,
                dsp.live_hr_tracked,
                v.hr_valid ? v.hr_bpm : 0.0f,
                dsp.live_spec_psr,
                dsp.live_red_ir_coh,
                dsp.live_spec_conf,
                (unsigned)v.sqi,
                (unsigned)dsp.live_hr_hold_ticks);

        if (dsp.trace_sample.spec_updated && dsp.trace_spec_valid) {
            has_any_spec = true;
            if (req_snap_t >= 0.0) {
                double err = fabs(t_s - req_snap_t);
                if (err < best_snap_err) {
                    best_snap_err = err;
                    best_snap_t = t_s;
                    best_snap_ctx = dsp;
                    snap_saved = true;
                }
            } else {
                best_snap_t = t_s;
                best_snap_ctx = dsp;
                snap_saved = true;
            }
        }

        sample_idx++;
    }

    fclose(fin);
    fclose(fout);

    if (snap_saved && has_any_spec) {
        write_spec_snapshot(spec_path, best_snap_t, &best_snap_ctx);
    } else {
        /* Write empty valid header so Python still handles ultra-short CSVs gracefully */
        FILE *fspec = fopen(spec_path, "w");
        if (fspec != NULL) {
            fprintf(fspec, "# snap_t=0.000,window_n=0,best_bpm=0,second_bpm=0,exact_bpm=0.00,psr=0.000,coh=0.000,conf=0.000,acc_rms_g=0.0000,acc_mask=0,good_obs=0\n");
            fprintf(fspec, "bpm,p_ir,p_cross_raw,p_acc,p_cross_masked,coh\n");
            fclose(fspec);
        }
    }

    return 0;
}
