"""Record 50 Hz raw MAX30102 PPG + LIS2DW12 ACC + kx_dsp telemetry from KxWatch Bring-up CLI.

Usage:
    python record_ppg_raw.py <COM_PORT> [subject_name] [duration_sec] [ref_hr_bpm]

Examples:
    python record_ppg_raw.py COM12 subjectA_wrist 45 78
    python record_ppg_raw.py COM12 subjectA_finger 30

Note: Close `idf.py monitor` before running so the COM port is free.
"""

from __future__ import annotations

import argparse
import csv
import os
import subprocess
import sys
import time
from datetime import datetime

try:
    import serial
except ImportError:
    print("Thieu thu vien pyserial. Cai dat bang lenh: pip install pyserial")
    sys.exit(1)

CSV_HEADER = [
    "t_ms",
    "red",
    "ir",
    "ax",
    "ay",
    "az",
    "led_r",
    "led_ir",
    "alc",
    "opt",
    "hr_dsp",
    "sqi",
    "coh",
]


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Ghi tin hieu tho 50 Hz cua MAX30102 tu KxWatch (Bring-up CLI phim 'p')."
    )
    parser.add_argument("port", help="Cong COM cua ESP32-S3 (vi du: COM12)")
    parser.add_argument(
        "subject",
        nargs="?",
        default="test",
        help="Ten nguoi test / vi tri deo (vi du: banA_cotay)",
    )
    parser.add_argument(
        "duration",
        nargs="?",
        type=float,
        default=45.0,
        help="Thoi luong ghi tinh bang giay (mac dinh: 45s)",
    )
    parser.add_argument(
        "ref_hr",
        nargs="?",
        type=float,
        default=None,
        help="Tuy chon: nhip tim tham chieu (bpm) tu may kep ngon tay / smartwatch chuan",
    )
    parser.add_argument(
        "--baud",
        type=int,
        default=115200,
        help="Baud rate (mac dinh: 115200)",
    )
    parser.add_argument(
        "--cmd",
        default="r",
        help="Phim kich hoat tren ESP32: 'r' cho Firmware chinh HW_LIVE_MODE (mac dinh), 'p' cho Bring-up CLI",
    )
    parser.add_argument(
        "--no-plot",
        action="store_true",
        help="Khong tu dong mo do thi sau khi ghi xong",
    )
    return parser.parse_args()


def main() -> None:
    args = parse_args()

    base_dir = os.path.dirname(os.path.abspath(__file__))
    out_dir = os.path.join(base_dir, "captures")
    os.makedirs(out_dir, exist_ok=True)

    ts = datetime.now().strftime("%Y%m%d_%H%M%S")
    ref_tag = f"_ref{int(round(args.ref_hr))}bpm" if args.ref_hr is not None else ""
    safe_subject = "".join(c if (c.isalnum() or c in "-_") else "_" for c in args.subject)
    out_csv = os.path.join(out_dir, f"ppg_{safe_subject}{ref_tag}_{ts}.csv")

    print(f"[INFO] Ket noi {args.port} @ {args.baud} baud...")
    try:
        ser = serial.Serial(args.port, args.baud, timeout=0.4)
    except Exception as exc:
        print(f"[ERR] Khong mo duoc cong {args.port}: {exc}")
        print("      Hay dong `idf.py monitor` hoac kiem tra lai so cong COM trong Device Manager.")
        sys.exit(1)

    time.sleep(0.4)
    ser.reset_input_buffer()
    start_byte = args.cmd.encode("ascii")[:1]
    ser.write(start_byte)
    ser.flush()

    print(f"[INFO] Da gui lenh '{args.cmd}' -> dang cho du lieu PPG_RAW (thoi luong {args.duration:.0f}s)...")
    print(f"[INFO] File luu: {out_csv}")
    print("[INFO] Bam Ctrl+C de dung som.\n")

    count = 0
    started = False
    t_first_sample = 0.0
    last_kick = time.time()

    with open(out_csv, "w", newline="", encoding="utf-8") as f:
        writer = csv.writer(f)
        writer.writerow(CSV_HEADER)

        try:
            while True:
                now = time.time()
                if not started and (now - last_kick) >= 2.5:
                    ser.write(start_byte)
                    ser.flush()
                    last_kick = now
                    print(f"[WAIT] Chua thay PPG_RAW (dang thu gui lai phim '{args.cmd}')...")

                if started and (now - t_first_sample) >= args.duration:
                    break

                raw_line = ser.readline()
                if not raw_line:
                    continue
                line = raw_line.decode("utf-8", errors="ignore").strip()

                if line.startswith("# PPG_ERR"):
                    print(f"[ERR] Tu ESP32: {line}")
                    break

                if line.startswith("PPG_RAW,"):
                    parts = line.split(",")[1:]
                    if len(parts) != len(CSV_HEADER):
                        continue
                    if not started:
                        started = True
                        t_first_sample = time.time()
                        print("[INFO] Da bat dau nhan du lieu 50 Hz!\n")
                        print("   t(s) |     IR |    Red | LED(R/I) | ALC | OPT | HR_DSP | SQI |  COH")
                        print("-" * 74)

                    writer.writerow(parts)
                    count += 1
                    if count % 50 == 0:
                        f.flush()
                        elapsed = time.time() - t_first_sample
                        print(
                            f" {elapsed:6.1f} | {int(parts[2]):6d} | {int(parts[1]):6d} | "
                            f"0x{int(parts[6]):02X}/0x{int(parts[7]):02X} |  {parts[8]}  |  {parts[9]}  | "
                            f"{float(parts[10]):6.1f} | {int(parts[11]):3d} | {float(parts[12]):.2f}"
                        )
        except KeyboardInterrupt:
            print("\n[INFO] Nguoi dung bam Ctrl+C — dang dung ghi...")
        finally:
            try:
                ser.write(b"q")
                ser.flush()
                time.sleep(0.1)
            except Exception:
                pass
            ser.close()

    print(f"\n[DONE] Da luu {count} mau (~{count / 50.0:.1f}s) vao:\n  {out_csv}")
    if count < 50:
        print("[WARN] So mau qua it (< 1s), khong ve do thi.")
        return

    plot_script = os.path.join(base_dir, "plot_ppg_raw.py")
    plot_cmd = [sys.executable, plot_script, out_csv]
    if args.ref_hr is not None:
        plot_cmd.append(str(args.ref_hr))

    if not args.no_plot and os.path.exists(plot_script):
        print("[INFO] Dang mo do thi phan tich...")
        subprocess.run(plot_cmd, check=False)
    else:
        cmd_str = f'python "{plot_script}" "{out_csv}"' + (f" {args.ref_hr}" if args.ref_hr else "")
        print(f"[TIP] Xem do thi bang lenh:\n  {cmd_str}")


if __name__ == "__main__":
    main()
