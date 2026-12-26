"""Plot and diagnose 50 Hz raw MAX30102 PPG CSV recorded by record_ppg_raw.py.

Usage:
    python plot_ppg_raw.py <csv_path> [ref_hr_bpm] [--save-only]
    python plot_ppg_raw.py <csv_path> [ref_hr_bpm] --stages [--zoom-start 17] [--snap-t 22]

Produces a 4-panel diagnostic figure + console summary:
    1. Raw 18-bit IR & Red DC levels (saturation, drift, ALC_OVF & OPT-UNSTABLE markers)
    2. Bandpass-filtered (0.6 - 3.5 Hz) IR & Red pulse waveforms (10s zoom)
    3. FFT Heart-Rate Spectrum (35 - 180 BPM) for IR, Red & Coherent Cross-Spectrum
    4. Live kx_dsp HR vs Reference HR + 3-axis ACC dynamic motion magnitude

With --stages, also replays the exact firmware C code (kx_dsp.c with KX_DSP_ENABLE_TRACE)
and saves a 6-panel step-by-step signal breakdown figure (<base>_stages.png):
    1. Raw IR + DC EMA (~0.48 Hz) + DC slow (~0.08 Hz) + OPT_UNSTABLE regions
    2. After DC subtraction (ir_raw_ac) vs After 4th-order HPF 0.60 Hz (ir_hp)
    3. After 4th-order LPF 3.50 Hz (ir_bp vs red_bp) + optical/sat blanking (blank_bp)
    4. Adaptive peak detector: ir_bp, peak_thresh, accepted systolic peaks & blocked refractory peaks
    5. 4-layer Goertzel spectrum @ snap-t (IR -> Cross raw -> ACC -> Cross after ACC mask + PSR)
    6. Physiological HR tracker (spec_hr raw -> hr_tracked -> hr_out + SQI & PSR)
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import tempfile

import numpy as np

try:
    import pandas as pd
    import matplotlib.pyplot as plt
    from scipy.signal import butter, filtfilt
except ImportError as exc:
    print(f"Thieu thu vien Python ({exc}). Cai dat bang lenh:")
    print("  pip install numpy pandas matplotlib scipy")
    sys.exit(1)


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Ve do thi phan tich tin hieu PPG tho 50 Hz.")
    parser.add_argument("csv_path", help="Duong dan toi file CSV do record_ppg_raw.py tao ra")
    parser.add_argument(
        "ref_hr",
        nargs="?",
        type=float,
        default=None,
        help="Tuy chon: nhip tim chuan tham chieu (BPM)",
    )
    parser.add_argument(
        "--zoom-start",
        type=float,
        default=None,
        help="Giay bat dau doan zoom 10s cho do thi dang song (mac dinh: doan giua file)",
    )
    parser.add_argument(
        "--save-only",
        action="store_true",
        help="Chi luu anh PNG, khong mo cua so matplotlib",
    )
    parser.add_argument(
        "--stages",
        action="store_true",
        help="Chay replay truc tiep kx_dsp.c (KX_DSP_ENABLE_TRACE) va ve hinh 6 buoc xu ly (*_stages.png)",
    )
    parser.add_argument(
        "--stages-only",
        action="store_true",
        help="Chi ve hinh 6 buoc xu ly (*_stages.png), bo qua hinh 4 panel cu",
    )
    parser.add_argument(
        "--snap-t",
        type=float,
        default=None,
        help="Moc thoi gian (giay) de chup pho 4 lop Goertzel (mac dinh: giua vung zoom)",
    )
    parser.add_argument(
        "--keep-trace",
        action="store_true",
        help="Giu lai 2 file CSV trung gian (*_stages.csv va *_spec.csv) canh file goc",
    )
    return parser.parse_args()


def find_gcc() -> str | None:
    gcc = shutil.which("gcc")
    if gcc:
        return gcc
    for cand in (r"C:\mingw64\bin\gcc.exe", r"C:\msys64\mingw64\bin\gcc.exe"):
        if os.path.exists(cand):
            return cand
    return None


def ensure_trace_runner() -> str:
    script_dir = os.path.dirname(os.path.abspath(__file__))
    repo_root = os.path.abspath(os.path.join(script_dir, ".."))
    fw_comp = os.path.join(repo_root, "firmware", "components")

    trace_c = os.path.join(script_dir, "trace_kx_dsp.c")
    dsp_c = os.path.join(fw_comp, "kx_dsp", "kx_dsp.c")
    dsp_h = os.path.join(fw_comp, "kx_dsp", "include", "kx_dsp.h")
    proto_c = os.path.join(fw_comp, "kx_protocol", "kx_protocol.c")
    proto_h = os.path.join(fw_comp, "kx_protocol", "include", "kx_protocol.h")

    exe_name = "trace_kx_dsp.exe" if os.name == "nt" else "trace_kx_dsp"
    exe_path = os.path.join(script_dir, exe_name)

    deps = [trace_c, dsp_c, dsp_h, proto_c, proto_h]
    needs_build = not os.path.exists(exe_path)
    if not needs_build:
        exe_mtime = os.path.getmtime(exe_path)
        for dep in deps:
            if os.path.exists(dep) and os.path.getmtime(dep) > exe_mtime:
                needs_build = True
                break

    if needs_build:
        gcc = find_gcc()
        if not gcc:
            print("[ERR] Khong tim thay gcc de bien dich trace_kx_dsp.c (can MinGW64 / gcc trong PATH).")
            sys.exit(1)
        cmd = [
            gcc,
            "-O2",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-std=c11",
            "-DKX_DSP_ENABLE_TRACE",
            f"-I{os.path.join(fw_comp, 'kx_protocol', 'include')}",
            f"-I{os.path.join(fw_comp, 'kx_dsp', 'include')}",
            proto_c,
            dsp_c,
            trace_c,
            "-lm",
            "-o",
            exe_path,
        ]
        print("[INFO] Dang bien dich lai trace_kx_dsp (tu kx_dsp.c moi nhat)...")
        res = subprocess.run(cmd, capture_output=True, text=True)
        if res.returncode != 0:
            print("[ERR] Bien dich trace_kx_dsp that bai:")
            print(res.stderr or res.stdout)
            sys.exit(1)
    return exe_path


def parse_spec_meta(spec_csv: str) -> dict[str, str]:
    meta: dict[str, str] = {}
    with open(spec_csv, "r", encoding="utf-8") as fp:
        first = fp.readline().strip()
    if first.startswith("#"):
        body = first.lstrip("#").strip()
        for item in body.split(","):
            if "=" in item:
                k, v = item.split("=", 1)
                meta[k.strip()] = v.strip()
    return meta


def plot_pipeline_stages(
    csv_path: str,
    ref_hr: float | None,
    z0: float,
    z1: float,
    snap_t: float,
    keep_trace: bool,
    save_only: bool,
) -> None:
    exe_path = ensure_trace_runner()
    base = os.path.splitext(csv_path)[0]
    tmp_dir: str | None = None
    if keep_trace:
        stages_csv = base + "_stages.csv"
        spec_csv = base + "_spec.csv"
    else:
        tmp_dir = tempfile.mkdtemp(prefix="kx_trace_")
        stages_csv = os.path.join(tmp_dir, "stages.csv")
        spec_csv = os.path.join(tmp_dir, "spec.csv")

    try:
        res = subprocess.run(
            [exe_path, csv_path, stages_csv, spec_csv, f"{snap_t:.3f}"],
            capture_output=True,
            text=True,
        )
        if res.returncode != 0:
            print("[ERR] trace_kx_dsp chay loi:")
            print(res.stderr or res.stdout)
            sys.exit(1)

        st = pd.read_csv(stages_csv)
        sp_meta = parse_spec_meta(spec_csv)
        sp = pd.read_csv(spec_csv, comment="#")
    finally:
        if tmp_dir and os.path.isdir(tmp_dir):
            shutil.rmtree(tmp_dir, ignore_errors=True)

    ts = st["t_s"].to_numpy(dtype=float)
    zmask = (ts >= z0) & (ts <= z1)
    if np.sum(zmask) < 25:
        zmask = np.ones(len(ts), dtype=bool)
        z0, z1 = float(ts[0]), float(ts[-1])

    tz = ts[zmask]
    ir_raw_z = st["ir_raw"].to_numpy(dtype=float)[zmask]
    dc_ema_z = st["ir_dc_ema"].to_numpy(dtype=float)[zmask]
    dc_slow_z = st["ir_dc_slow"].to_numpy(dtype=float)[zmask]
    raw_ac_z = st["ir_raw_ac"].to_numpy(dtype=float)[zmask]
    ir_hp_z = st["ir_hp"].to_numpy(dtype=float)[zmask]
    ir_bp_z = st["ir_bp"].to_numpy(dtype=float)[zmask]
    red_bp_z = st["red_bp"].to_numpy(dtype=float)[zmask]
    ring_in_z = st["ir_ring_in"].to_numpy(dtype=float)[zmask]
    blanked_z = st["blanked"].to_numpy(dtype=int)[zmask]
    opt_z = st["opt"].to_numpy(dtype=int)[zmask]
    pth_z = st["peak_thresh"].to_numpy(dtype=float)[zmask]

    # Note: kx_dsp peak detector fires on ppg_ir_ac_prev1 (1 sample prior to peak_event)
    ev_all = st["peak_event"].to_numpy(dtype=int)
    ir_bp_all = st["ir_bp"].to_numpy(dtype=float)
    acc_idx = np.where(ev_all == 1)[0] - 1
    rej_idx = np.where(ev_all == 2)[0] - 1
    acc_idx = acc_idx[(acc_idx >= 0) & (ts[acc_idx] >= z0) & (ts[acc_idx] <= z1)]
    rej_idx = rej_idx[(rej_idx >= 0) & (ts[rej_idx] >= z0) & (ts[rej_idx] <= z1)]

    fig, axes = plt.subplots(6, 1, figsize=(13.5, 16.0))
    title = f"KxWatch kx_dsp Step-by-Step Signal Breakdown — {os.path.basename(csv_path)}"
    if ref_hr is not None:
        title += f" (Ref HR = {ref_hr:.0f} bpm)"
    fig.suptitle(title, fontsize=12, fontweight="bold")

    # Stage 1: Raw IR & Dual-Speed DC Baseline Tracker
    ax = axes[0]
    ax.plot(tz, ir_raw_z, color="tab:red", lw=1.0, label="IR raw (18-bit)")
    ax.plot(tz, dc_ema_z, color="tab:blue", lw=1.2, ls="--", label="DC EMA (~0.48 Hz)")
    ax.plot(tz, dc_slow_z, color="black", lw=1.1, ls=":", label="DC slow (~0.08 Hz)")
    if np.any(opt_z > 0):
        ax.scatter(tz[opt_z > 0], ir_raw_z[opt_z > 0], s=8, color="magenta", alpha=0.65, label="OPT_UNSTABLE")
    ax.set_ylabel("ADC")
    ax.set_title(f"Buoc 1. Tin hieu tho IR & Bo bam nen DC (Zoom {z0:.1f}s .. {z1:.1f}s)")
    ax.legend(loc="upper right", ncol=4, fontsize=8)
    ax.grid(True, alpha=0.3)

    # Stage 2: After DC Subtraction vs After 4th-Order HPF (0.60 Hz)
    ax = axes[1]
    ax.plot(tz, raw_ac_z, color="tab:gray", lw=0.9, alpha=0.75, label="Sau tru DC (ir_raw_ac)")
    ax.plot(tz, ir_hp_z, color="tab:orange", lw=1.2, label="Sau HPF 0.60 Hz bac 4 (ir_hp)")
    ax.axhline(0.0, color="black", lw=0.6, alpha=0.4)
    ax.set_ylabel("Counts")
    ax.set_title("Buoc 2. Tru thanh phan DC (ir_raw_ac) -> Loc thong cao HPF 0.60 Hz (khu troi nen & ho hap)")
    ax.legend(loc="upper right", ncol=2, fontsize=8)
    ax.grid(True, alpha=0.3)

    # Stage 3 & 4: After 4th-Order LPF (3.50 Hz) + Optical Blanking (blank_bp)
    ax = axes[2]
    ir_std = float(np.std(ir_bp_z)) + 1e-9
    rd_std = float(np.std(red_bp_z)) + 1e-9
    ax.plot(tz, ir_bp_z / ir_std, color="tab:red", lw=1.25, label="IR bandpass 0.6-3.5 Hz (chuan hoa)")
    ax.plot(tz, red_bp_z / rd_std, color="tab:blue", lw=1.0, alpha=0.75, label="Red bandpass (chuan hoa)")
    if np.any(blanked_z > 0):
        ax.plot(tz, ring_in_z / ir_std, color="black", lw=0.9, ls="--", alpha=0.8, label="Ring input (sau blank_bp)")
        ax.fill_between(
            tz,
            -3.5,
            3.5,
            where=(blanked_z > 0),
            color="magenta",
            alpha=0.16,
            label="Vung cat nhieu (blank_bp=0)",
        )
    ax.axhline(0.0, color="black", lw=0.6, alpha=0.4)
    ax.set_ylabel("Z-score")
    ax.set_title("Buoc 3 & 4. Loc thong thap LPF 3.50 Hz (song mach thuc cua kx_dsp) & Cat nhieu quang hoc (blank_bp)")
    ax.legend(loc="upper right", ncol=4, fontsize=8)
    ax.grid(True, alpha=0.3)

    # Stage 5: Adaptive Peak Detector & Dynamic Refractory Period
    ax = axes[3]
    ax.plot(tz, ir_bp_z, color="tab:red", lw=1.1, label="IR bandpass (counts)")
    ax.plot(tz, pth_z, color="tab:purple", lw=1.0, ls="--", label="Nguong dong peak_thresh (0.40*env)")
    if len(acc_idx) > 0:
        ax.scatter(
            ts[acc_idx],
            ir_bp_all[acc_idx],
            color="tab:green",
            s=36,
            zorder=5,
            label=f"Dinh tam thu chap nhan ({len(acc_idx)})",
        )
    if len(rej_idx) > 0:
        ax.scatter(
            ts[rej_idx],
            ir_bp_all[rej_idx],
            color="darkorange",
            marker="x",
            s=46,
            linewidths=1.8,
            zorder=6,
            label=f"Dinh phu/som bi chan boi vung tro ({len(rej_idx)})",
        )
    ax.axhline(0.0, color="black", lw=0.6, alpha=0.4)
    ax.set_ylabel("Counts")
    ax.set_xlabel("Thoi gian zoom (s)")
    ax.set_title("Buoc 5. Do dinh thich nghi & Vung tro dong 0.65*T (kiem tra chan dinh phu dicrotic)")
    ax.legend(loc="upper right", ncol=4, fontsize=8)
    ax.grid(True, alpha=0.3)

    # Stage 6: 4-Layer Goertzel Spectrum Snapshot at snap_t
    ax = axes[4]
    if len(sp) > 0:
        bpm = sp["bpm"].to_numpy(dtype=float)
        p_ir_s = sp["p_ir"].to_numpy(dtype=float)
        p_cr_raw = sp["p_cross_raw"].to_numpy(dtype=float)
        p_acc_s = sp["p_acc"].to_numpy(dtype=float)
        p_cr_msk = sp["p_cross_masked"].to_numpy(dtype=float)

        p_ir_n = p_ir_s / (np.max(p_ir_s) + 1e-12)
        p_raw_n = p_cr_raw / (np.max(p_cr_raw) + 1e-12)
        p_msk_n = p_cr_msk / (np.max(p_cr_msk) + 1e-12)
        p_acc_n = p_acc_s / (np.max(p_acc_s) + 1e-12) if np.max(p_acc_s) > 1e-12 else np.zeros_like(p_acc_s)

        ax.plot(bpm, p_ir_n, color="tab:red", lw=1.0, alpha=0.55, label="6a. Pho IR don kenh")
        ax.plot(bpm, p_raw_n, color="tab:blue", lw=1.1, ls="--", alpha=0.75, label="6b. Pho cheo Red*IR (truoc ACC mask)")
        ax.fill_between(bpm, 0, p_acc_n * 0.5, color="tab:gray", alpha=0.25, label="6c. Pho rung tay ACC (x0.5)")
        ax.plot(bpm, p_msk_n, color="tab:purple", lw=1.8, label="6d. Pho sau ACC mask (chot dinh)")

        best_b_val = float(sp_meta.get("exact_bpm", "0"))
        sec_b_val = float(sp_meta.get("second_bpm", "0"))
        psr_val = float(sp_meta.get("psr", "0"))
        coh_val = float(sp_meta.get("coh", "0"))
        snap_actual = float(sp_meta.get("snap_t", str(snap_t)))
        acc_mask_flag = int(sp_meta.get("acc_mask", "0"))

        if best_b_val > 0:
            ax.axvline(best_b_val, color="tab:purple", ls="-.", lw=1.2, label=f"Peak1={best_b_val:.1f} (PSR={psr_val:.2f})")
        if sec_b_val > 0:
            ax.axvline(sec_b_val, color="darkorange", ls=":", lw=1.2, label=f"Peak2={sec_b_val:.0f}")
        if ref_hr is not None:
            ax.axvline(ref_hr, color="tab:green", ls="--", lw=1.4, label=f"Ref={ref_hr:.0f}")
        ax.set_title(
            f"Buoc 6. Pho Goertzel 4 lop tai t={snap_actual:.1f}s "
            f"(PSR={psr_val:.2f}, COH={coh_val:.2f}, ACC_MASK={'ON' if acc_mask_flag else 'OFF'})"
        )
    else:
        ax.set_title("Buoc 6. Pho Goertzel (khong du mau)")
    ax.set_xlim(36, 159)
    ax.set_ylabel("Cong suat chuan hoa")
    ax.set_xlabel("Tan so quy doi (BPM)")
    ax.legend(loc="upper right", ncol=3, fontsize=8)
    ax.grid(True, alpha=0.3)

    # Stage 7: Physiological HR Tracker (Full Recording Timeline)
    ax = axes[5]
    spec_hr = np.where(st["spec_hr"].to_numpy(dtype=float) > 0, st["spec_hr"].to_numpy(dtype=float), np.nan)
    hr_trk = np.where(st["hr_tracked"].to_numpy(dtype=float) > 0, st["hr_tracked"].to_numpy(dtype=float), np.nan)
    hr_out = np.where(st["hr_out"].to_numpy(dtype=float) > 0, st["hr_out"].to_numpy(dtype=float), np.nan)
    sqi_s = st["sqi"].to_numpy(dtype=float)
    psr_s = np.clip(st["psr"].to_numpy(dtype=float), 0.0, 10.0)

    ax.plot(ts, spec_hr, color="tab:orange", lw=0.9, alpha=0.65, label="spec_hr tho (khung 0.5s)")
    ax.plot(ts, hr_trk, color="tab:blue", lw=1.2, ls="--", label="hr_tracked (sau slew/jump guard)")
    ax.plot(ts, hr_out, color="tab:green", lw=1.8, label="hr_out (hien thi cuoi)")
    if ref_hr is not None:
        ax.axhline(ref_hr, color="black", ls="--", lw=1.1, label=f"Ref={ref_hr:.0f} bpm")
    ax.axvspan(z0, z1, color="tab:blue", alpha=0.07, label="Vung zoom")
    ax.set_ylabel("HR (BPM)")
    ax.set_xlabel("Thoi gian toan ban ghi (s)")
    ax.set_ylim(35, 165)
    ax.grid(True, alpha=0.3)

    ax_r = ax.twinx()
    ax_r.plot(ts, sqi_s, color="tab:gray", lw=0.9, alpha=0.55, label="SQI (0-100)")
    ax_r.plot(ts, psr_s * 10.0, color="tab:purple", lw=0.9, ls=":", alpha=0.65, label="PSR*10 (cap 100)")
    ax_r.axhline(16.5, color="tab:purple", lw=0.7, ls=":", alpha=0.35)
    ax_r.set_ylabel("SQI / PSR*10", color="tab:gray")
    ax_r.set_ylim(0, 105)

    l1, lb1 = ax.get_legend_handles_labels()
    l2, lb2 = ax_r.get_legend_handles_labels()
    ax.legend(l1 + l2, lb1 + lb2, loc="upper right", ncol=4, fontsize=8)
    ax.set_title("Buoc 7. Bo theo doi nhip tim sinh ly (spec_hr -> hr_tracked -> hr_out) & SQI / PSR")

    plt.tight_layout(rect=[0, 0, 1, 0.97])
    out_png = base + "_stages.png"
    fig.savefig(out_png, dpi=150)
    print(f"[INFO] Da luu anh phan tich tung buoc: {out_png}")
    if keep_trace:
        print(f"[INFO] Da giu CSV trung gian: {stages_csv} | {spec_csv}")
    if not save_only:
        plt.show()
    else:
        plt.close(fig)


def bandpass_zero_phase(x: np.ndarray, fs: float, lo_hz: float = 0.6, hi_hz: float = 3.5) -> np.ndarray:
    if len(x) < 30:
        return x - np.median(x)
    b, a = butter(2, [lo_hz / (fs * 0.5), hi_hz / (fs * 0.5)], btype="band")
    return filtfilt(b, a, x - np.median(x))


def main() -> None:
    args = parse_args()
    if not os.path.exists(args.csv_path):
        print(f"[ERR] Khong tim thay file: {args.csv_path}")
        sys.exit(1)

    df = pd.read_csv(args.csv_path)
    if len(df) < 25:
        print(f"[ERR] File qua ngan ({len(df)} mau).")
        sys.exit(1)

    t = (df["t_ms"].to_numpy(dtype=float) - float(df["t_ms"].iloc[0])) / 1000.0
    dt = np.diff(t)
    dt_pos = dt[dt > 0.001]
    fs = (1.0 / float(np.median(dt_pos))) if len(dt_pos) > 5 else 50.0
    if fs < 20.0 or fs > 100.0:
        fs = 50.0

    ir = df["ir"].to_numpy(dtype=float)
    red = df["red"].to_numpy(dtype=float)
    ax = df["ax"].to_numpy(dtype=float)
    ay = df["ay"].to_numpy(dtype=float)
    az = df["az"].to_numpy(dtype=float)
    hr_dsp = df["hr_dsp"].to_numpy(dtype=float)
    sqi = df["sqi"].to_numpy(dtype=float)
    coh = df["coh"].to_numpy(dtype=float)
    alc = df["alc"].to_numpy(dtype=int) if "alc" in df.columns else np.zeros(len(df), dtype=int)
    opt = df["opt"].to_numpy(dtype=int) if "opt" in df.columns else np.zeros(len(df), dtype=int)

    acc_dyn_mg = np.abs(np.sqrt(ax * ax + ay * ay + az * az) - 1.0) * 1000.0

    ir_bp = bandpass_zero_phase(ir, fs, 0.6, 3.5)
    red_bp = bandpass_zero_phase(red, fs, 0.6, 3.5)

    # Select 10-second analysis window (default: middle 10s where sensor is settled)
    if args.zoom_start is not None:
        z0 = args.zoom_start
        z1 = z0 + 10.0
    else:
        mid_t = 0.5 * (t[0] + t[-1])
        z0 = max(t[0], mid_t - 5.0)
        z1 = min(t[-1], z0 + 10.0)
    zmask = (t >= z0) & (t <= z1)
    if np.sum(zmask) < 50:
        zmask = np.ones(len(t), dtype=bool)

    if args.stages_only:
        snap_t = args.snap_t if args.snap_t is not None else 0.5 * (z0 + z1)
        plot_pipeline_stages(
            args.csv_path,
            args.ref_hr,
            z0,
            z1,
            snap_t,
            args.keep_trace,
            args.save_only,
        )
        return

    # Zero-padded Hann FFT on the zoom window for IR, Red, and In-Phase Cross-Spectrum
    seg_ir = ir_bp[zmask]
    seg_rd = red_bp[zmask]
    win = np.hanning(len(seg_ir))
    seg_ir_w = (seg_ir - np.mean(seg_ir)) * win
    seg_rd_w = (seg_rd - np.mean(seg_rd)) * win
    n_fft = max(2048, int(2 ** np.ceil(np.log2(len(seg_ir_w) * 4))))

    X_ir = np.fft.rfft(seg_ir_w, n=n_fft)
    X_rd = np.fft.rfft(seg_rd_w, n=n_fft)
    freqs_bpm = np.fft.rfftfreq(n_fft, d=1.0 / fs) * 60.0

    p_ir = np.abs(X_ir) ** 2
    p_rd = np.abs(X_rd) ** 2
    p_cross = np.maximum(0.0, np.real(X_ir * np.conj(X_rd)))

    fmask = (freqs_bpm >= 35.0) & (freqs_bpm <= 180.0)
    fb = freqs_bpm[fmask]
    p_ir_n = p_ir[fmask] / (np.max(p_ir[fmask]) + 1e-12)
    p_rd_n = p_rd[fmask] / (np.max(p_rd[fmask]) + 1e-12)
    p_cr_n = p_cross[fmask] / (np.max(p_cross[fmask]) + 1e-12)

    fft_ir_bpm = float(fb[int(np.argmax(p_ir_n))])
    fft_cr_bpm = float(fb[int(np.argmax(p_cr_n))])

    # Summary statistics
    mean_ir = float(np.mean(ir[zmask]))
    mean_red = float(np.mean(red[zmask]))
    pi_ir_pct = (float(np.std(seg_ir)) / max(mean_ir, 1.0)) * 100.0
    pi_red_pct = (float(np.std(seg_rd)) / max(mean_red, 1.0)) * 100.0
    valid_hr = hr_dsp[hr_dsp > 0.0]

    print("\n================= TOM TAT PHAN TICH PPG THO =================")
    print(f"File           : {os.path.basename(args.csv_path)}")
    print(f"Thoi luong     : {t[-1]:.1f} s ({len(df)} mau, fs ~ {fs:.1f} Hz)")
    print(f"Doan phan tich : {z0:.1f}s .. {z1:.1f}s")
    print(f"IR_DC / PI_IR  : {mean_ir:,.0f} / {pi_ir_pct:.3f}%")
    print(f"Red_DC / PI_Red: {mean_red:,.0f} / {pi_red_pct:.3f}%")
    print(f"Bao hoa (>=250k): IR={int(np.sum(ir >= 250000))} mau | Red={int(np.sum(red >= 250000))} mau")
    print(f"ALC_OVF / OPT  : ALC={int(np.sum(alc > 0))} mau | OPT_UNSTABLE={int(np.sum(opt > 0))} mau")
    print(f"Dinh FFT       : IR={fft_ir_bpm:.1f} bpm | Cross(Red*IR)={fft_cr_bpm:.1f} bpm")
    if len(valid_hr) > 0:
        print(
            f"HR kx_dsp      : mean={np.mean(valid_hr):.1f} bpm | median={np.median(valid_hr):.1f} bpm "
            f"| min..max={np.min(valid_hr):.1f}..{np.max(valid_hr):.1f} bpm "
            f"(SQI_mean={np.mean(sqi):.0f}, COH_mean={np.mean(coh):.2f})"
        )
        if args.ref_hr is not None:
            mae = float(np.mean(np.abs(valid_hr - args.ref_hr)))
            print(f"So voi Ref HR  : Ref={args.ref_hr:.1f} bpm -> MAE={mae:.2f} bpm | FFT_err={fft_cr_bpm - args.ref_hr:+.1f} bpm")
    else:
        print("HR kx_dsp      : Khong khoa duoc nhip nao (hr_dsp = 0)")
    print("=============================================================\n")

    fig, axes = plt.subplots(4, 1, figsize=(13, 10.5))
    title = f"KxWatch Raw PPG Diagnostic — {os.path.basename(args.csv_path)}"
    if args.ref_hr is not None:
        title += f" (Ref HR = {args.ref_hr:.0f} bpm)"
    fig.suptitle(title, fontsize=12, fontweight="bold")

    # Panel 1: Raw 18-bit DC levels
    axes[0].plot(t, ir, color="tab:red", lw=1.1, label="IR raw")
    axes[0].plot(t, red, color="tab:orange", lw=1.0, alpha=0.85, label="Red raw")
    axes[0].axvspan(z0, z1, color="tab:blue", alpha=0.08, label="Vung zoom/FFT")
    axes[0].axhline(250000, ls="--", color="black", alpha=0.4, lw=0.9, label="Saturation (250k)")
    if np.any(opt > 0):
        opt_t = t[opt > 0]
        axes[0].scatter(opt_t, ir[opt > 0], s=8, color="magenta", alpha=0.6, label="OPT_UNSTABLE / ALC")
    axes[0].set_ylabel("ADC (18-bit)")
    axes[0].set_title(f"1. Tin hieu tho DC (IR_PI={pi_ir_pct:.3f}%, Red_PI={pi_red_pct:.3f}%)")
    axes[0].legend(loc="upper right", ncol=3, fontsize=8)
    axes[0].grid(True, alpha=0.3)

    # Panel 2: Zoomed Bandpass 0.6 - 3.5 Hz waveforms (normalized & overlaid)
    ir_z_norm = seg_ir / (np.std(seg_ir) + 1e-9)
    rd_z_norm = seg_rd / (np.std(seg_rd) + 1e-9)
    axes[1].plot(t[zmask], ir_z_norm, color="tab:red", lw=1.2, label="IR bandpass (chuan hoa)")
    axes[1].plot(t[zmask], rd_z_norm, color="tab:blue", lw=1.0, alpha=0.75, label="Red bandpass (chuan hoa)")
    axes[1].set_ylabel("Z-score")
    axes[1].set_xlabel("Thoi gian (s)")
    axes[1].set_title(f"2. Dang song mach sau loc 0.6-3.5 Hz (Zoom {z0:.1f}s .. {z1:.1f}s — kiem tra dong pha Red/IR & dicrotic)")
    axes[1].legend(loc="upper right", fontsize=8)
    axes[1].grid(True, alpha=0.3)

    # Panel 3: FFT Spectrum
    axes[2].plot(fb, p_ir_n, color="tab:red", alpha=0.65, lw=1.1, label=f"IR FFT (peak {fft_ir_bpm:.1f})")
    axes[2].plot(fb, p_rd_n, color="tab:blue", alpha=0.50, lw=1.0, label="Red FFT")
    axes[2].plot(fb, p_cr_n, color="tab:purple", lw=1.6, label=f"Cross Red*IR (peak {fft_cr_bpm:.1f})")
    if args.ref_hr is not None:
        axes[2].axvline(args.ref_hr, ls="--", color="tab:green", lw=1.5, label=f"Ref = {args.ref_hr:.0f}")
        if args.ref_hr * 2.0 <= 180.0:
            axes[2].axvline(args.ref_hr * 2.0, ls=":", color="tab:red", alpha=0.7, label=f"2x = {args.ref_hr*2:.0f}")
        if args.ref_hr * 0.5 >= 35.0:
            axes[2].axvline(args.ref_hr * 0.5, ls=":", color="tab:gray", alpha=0.7, label=f"0.5x = {args.ref_hr*0.5:.0f}")
    axes[2].set_xlabel("Tan so quy doi (BPM)")
    axes[2].set_ylabel("Cong suat chuan hoa")
    axes[2].set_title("3. Pho tan so FFT (so sanh dinh that voi hai 2x / 0.5x)")
    axes[2].legend(loc="upper right", ncol=3, fontsize=8)
    axes[2].grid(True, alpha=0.3)

    # Panel 4: Live kx_dsp HR + ACC dynamic motion
    ax_hr = axes[3]
    ax_hr.plot(t, np.where(hr_dsp > 0, hr_dsp, np.nan), color="tab:green", lw=1.5, label="HR kx_dsp (bpm)")
    if args.ref_hr is not None:
        ax_hr.axhline(args.ref_hr, ls="--", color="black", lw=1.2, label=f"Ref = {args.ref_hr:.0f} bpm")
    ax_hr.set_ylabel("HR (BPM)", color="tab:green")
    ax_hr.set_xlabel("Thoi gian (s)")
    ax_hr.set_ylim(35, 170)
    ax_hr.grid(True, alpha=0.3)

    ax_acc = ax_hr.twinx()
    ax_acc.fill_between(t, 0, acc_dyn_mg, color="tab:gray", alpha=0.22, label="ACC |a-1g| (mg)")
    ax_acc.set_ylabel("ACC dyn (mg)", color="tab:gray")
    ax_acc.set_ylim(0, max(250.0, float(np.percentile(acc_dyn_mg, 99)) * 1.4))

    lines1, labels1 = ax_hr.get_legend_handles_labels()
    lines2, labels2 = ax_acc.get_legend_handles_labels()
    ax_hr.legend(lines1 + lines2, labels1 + labels2, loc="upper right", fontsize=8)
    ax_hr.set_title("4. Nhip tim thuat toan kx_dsp theo thoi gian & Rung tay (LIS2DW12)")

    plt.tight_layout(rect=[0, 0, 1, 0.96])

    out_png = os.path.splitext(args.csv_path)[0] + ".png"
    fig.savefig(out_png, dpi=150)
    print(f"[INFO] Da luu anh do thi: {out_png}")

    if args.stages:
        snap_t = args.snap_t if args.snap_t is not None else 0.5 * (z0 + z1)
        plot_pipeline_stages(
            args.csv_path,
            args.ref_hr,
            z0,
            z1,
            snap_t,
            args.keep_trace,
            args.save_only,
        )

    if not args.save_only:
        plt.show()
    else:
        plt.close(fig)


if __name__ == "__main__":
    main()
