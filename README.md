# KxWatch — Đồ án Tốt nghiệp: Thiết bị đeo tay theo dõi sức khỏe & đánh giá giấc ngủ

Workspace trung tâm cho toàn bộ đồ án tốt nghiệp **KxWatch** (`KienNT-ee2/KxWatch-Thesis`, kế hoạch triển khai **6 tuần**).

> **Spec Freeze v1.0:** Bộ đặc tả kỹ thuật đã được đóng băng trong thư mục [`docs/`](docs/) và [`hardware/bringup_checklist.md`](hardware/bringup_checklist.md). Nhánh `main` giữ nguyên mã nguồn Đồ án 2; toàn bộ quá trình phát triển đồ án tốt nghiệp được thực hiện từ nhánh `feat/kxwatch-thesis`.

---

## 1. Các quyết định kiến trúc đã chốt (Spec Freeze)

| Hạng mục | Quyết định đã chốt | Ghi chú nâng cấp (Phase 2) |
| :--- | :--- | :--- |
| **Mốc thời gian** | **~6 tuần (1.5 tháng)** | Ưu tiên theo đúng thứ tự: Spec → ML/DL + Sleep Engine → Firmware + Bring-up → Tích hợp & Kiểm định |
| **Ranh giới xử lý ML** | **Phương án A2:** ESP32-S3 xử lý DSP + trích xuất đặc trưng 30s + đóng gói Binary → Backend chạy mô hình Sleep/Wake & RU-SATED | **Nâng cấp A3:** Export LightGBM/RF sang mã C chạy suy luận tại biên trên ESP32-S3 |
| **Backend & App** | Kế thừa **Flutter + MQTT** (Đồ án 2), bổ sung **Backend Python (FastAPI + SQLite/PostgreSQL + MQTT Worker)** để chạy ML/DL & Sleep Health Engine sạch sẽ | Cải tiến UI Flutter (Dashboard 6 trục RU-SATED, nhật ký CSD nhanh, bảng hỏi PSQI) |
| **Đánh dấu Time in Bed (TIB)** | **Phím cứng Hotkey** (nhấn giữ 2s) + **Nút Sleep trên màn hình cảm ứng ST7789** (khóa cảm ứng khi vào Sleep Mode) | Auto-fallback + cho phép chỉnh nhẹ qua CSD sáng hôm sau nếu quên bấm |
| **Bộ dữ liệu ML/DL** | **DREAMT 2.2.0** (bỏ EDA) + **PhysioNet Sleep-Accel** (đã có sẵn) | NSRR chỉ là bonus nếu kịp duyệt, không chặn tiến độ |
| **Phần cứng mục tiêu** | `gerber-kxwatch_Y2`: `mainBoard` (4 lớp, ~37 mm, ESP32-S3, TPS63070, ST7789, Buzzer, pin ~500 mAh) + `KxWatch-Sensors` (2 lớp, ~30 mm, MAX30102, LIS2DW12, TMP117) nối cáp FPC 10-pin | Kiểm định đối chiếu với **Garmin Forerunner 165** |

---

## 2. Cấu trúc thư mục Workspace

```text
KxWatch-Thesis/
├── README.md                          # Tổng quan & lộ trình 6 tuần
├── docs/                              # Bộ đặc tả kỹ thuật đã đóng băng (Spec Freeze)
│   ├── 01_architecture_and_power_budget.md
│   ├── 02_binary_protocol.md
│   ├── 03_ml_sleep_wake_spec.md
│   ├── 04_sleep_scoring_and_validation_spec.md
│   └── 05_firmware_architecture.md    # Kiến trúc Firmware Lai Dual-Plane, 5 FreeRTOS Task & Timestamp 3 tầng
├── AGENTS.md                          # Ngữ cảnh tự động cho AI Agent giữa các phiên làm việc
├── hardware/
│   ├── bringup_checklist.md           # Quy trình kiểm tra & bring-up bo gerber-kxwatch_Y2
│   └── schematics/                    # <-- Đặt Schematic PDF, BOM, Layout PDF vào đây
├── datasets/                          # <-- Đặt DREAMT 2.2.0 & Sleep-Accel ở máy cá nhân (được .gitignore bỏ qua)
├── ml/                                # Pipeline ML/DL phân loại Sleep/Wake (30s epoch)
├── sleep_engine/                      # Module tính TST/SOL/SE/WASO, Rolling Baseline, RU-SATED, CSD/PSQI & Binary Decoder
├── firmware/                          # Firmware ESP-IDF (kế thừa Đồ án 2, nâng cấp lên ESP32-S3 + KxWatch)
├── backend/                           # FastAPI + MQTT Worker + Binary Sync + DB
├── monitor_app/                       # Ứng dụng Flutter (kế thừa & cải tiến từ Đồ án 2)
└── datalog/                           # Script thu thập & vẽ tín hiệu thô qua Serial khi calibration
```

---

## 3. Lộ trình triển khai 6 tuần (1.5 tháng)

| Tuần | Trọng tâm chính | Đầu ra cụ thể (Deliverables) |
| :--- | :--- | :--- |
| **Tuần 1** | **Spec Freeze + Khởi tạo ML/DL & Sleep Engine** | Hoàn tất toàn bộ `docs/` & `hardware/bringup_checklist.md`; hoàn thiện `ml/data_loader.py` + `ml/features.py` (DREAMT 2.2.0 & Sleep-Accel); kiểm thử đơn vị `sleep_engine/` (TST/SOL/SE/WASO, RU-SATED, CSD/PSQI). |
| **Tuần 2** | **Thực nghiệm ML/DL & Chốt mô hình Sleep/Wake** | Benchmark **Random Forest vs LightGBM vs Compact Sequence DL (1D-CNN/BiGRU)** bằng GroupKFold/LOSO; ablation study (`ACC` vs `ACC+PPG` vs `ACC+PPG+Temp`); cross-dataset DREAMT ↔ Sleep-Accel; hậu xử lý chuỗi thời gian tối ưu MAE cho TST/SOL/SE/WASO. |
| **Tuần 3** | **Khung Firmware ESP-IDF v5.4.3 + Hardware Bring-up** | Hoàn thiện các component firmware (`kx_sensors`, `kx_dsp`, `kx_power`, `kx_sync`, `kx_ui_st7789`, `kx_alert`); bring-up phần cứng `gerber-kxwatch_Y2` khi PCB từ JLCPCB về (nguồn TPS63070, FPC 10-pin, I2C, cảm biến, màn hình, Buzzer, TMP117). |
| **Tuần 4** | **Tích hợp End-to-End (KxWatch ↔ Backend ↔ Flutter)** | Chạy thông suốt luồng Binary Sync (ESP32-S3 → Backend → ML → Sleep Engine → Flutter App); tích hợp cảnh báo cứng/mềm, Hotkey + nút Sleep cảm ứng, giao diện 6 trục RU-SATED và nhật ký CSD/PSQI; đo Power Profiling xuyên đêm với pin ~500 mAh. |
| **Tuần 5** | **Kiểm định thực nghiệm & Nâng cấp A3 (nếu kịp)** | Đối chiếu Bland-Altman HR/SpO2/chuyển động với **Garmin Forerunner 165**; thu thập dữ liệu thực địa 7–10 đêm kèm CSD/PSQI; nếu tiến độ thuận lợi thì triển khai **nâng cấp A3** (export LightGBM/RF sang C chạy trên ESP32-S3). |
| **Tuần 6** | **Hoàn thiện báo cáo, biểu đồ & Diễn tập bảo vệ** | Xuất toàn bộ bảng số liệu, biểu đồ ROC/PR/Bland-Altman/Power/RU-SATED; kiểm tra bản demo ổn định; tổng hợp báo cáo đồ án tốt nghiệp & slide bảo vệ. |

---

## 4. Chỉ mục Bộ Đặc tả Đóng băng (Spec Freeze v1.0)

1. [`docs/01_architecture_and_power_budget.md`](docs/01_architecture_and_power_budget.md) — Kiến trúc hệ thống End-to-End (A2/A3), FSM, cơ chế đánh dấu TIB & Power Budget (pin ~500 mAh)
2. [`docs/02_binary_protocol.md`](docs/02_binary_protocol.md) — Giao thức nhị phân (`kx_session_header_t`, `kx_epoch_record_t`, `kx_alert_packet_t`), CRC-16 & đồng bộ Store-and-Forward
3. [`docs/03_ml_sleep_wake_spec.md`](docs/03_ml_sleep_wake_spec.md) — Pipeline ML/DL phân loại Sleep/Wake (30s epoch), chuẩn hóa DREAMT 2.2.0 & Sleep-Accel, đặc trưng 2 tầng chống Domain Shift
4. [`docs/04_sleep_scoring_and_validation_spec.md`](docs/04_sleep_scoring_and_validation_spec.md) — Engine tính TST/SOL/SE/WASO, Rolling Baseline 14 ngày, 6 trục RU-SATED, CSD/PSQI & kịch bản kiểm định với Garmin Forerunner 165
5. [`docs/05_firmware_architecture.md`](docs/05_firmware_architecture.md) — Kiến trúc Firmware Lai "Dual-Plane" (Active FSM + Producer–Consumer Pipeline), phân bổ 5 Task / Core / PM Lock, chiến lược Timestamp 3 tầng không cần RTC ngoài & cấu trúc 4 tầng component
6. [`hardware/PINOUT_AND_ROADMAP.md`](hardware/PINOUT_AND_ROADMAP.md) & [`hardware/bringup_checklist.md`](hardware/bringup_checklist.md) — Bảng Pinout thực tế từ Schematic, Hardware Gotchas & quy trình kiểm tra an toàn bo `gerber-kxwatch_Y2`