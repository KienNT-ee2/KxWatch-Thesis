# 01. Đặc tả Kiến trúc Hệ thống, Tương tác Người dùng & Ngân sách Năng lượng (KxWatch)

- **Phiên bản:** v1.0 (Spec Freeze)
- **Kiến trúc mục tiêu:** **Phương án A2** (Edge DSP & Feature Extraction → Binary Sync → Backend ML/DL & Sleep Health Engine), thiết kế sẵn điểm mở rộng cho **A3** (On-device ML Inference).
- **Nền tảng phần cứng:** `gerber-kxwatch_Y2` (`mainBoard` 4 lớp ~37 mm + `KxWatch-Sensors` 2 lớp ~30 mm, cáp FPC 10-pin, pin Li-Po ~500 mAh).

---

## 1. Kiến trúc tổng thể End-to-End

```mermaid
flowchart LR
    subgraph WATCH["KxWatch (ESP32-S3 — gerber-kxwatch_Y2)"]
        SENS["Cảm biến (FPC 10-pin)\nLIS2DW12 25Hz | MAX30102 50Hz | TMP117 1/30s"]
        DSP["Edge DSP & Feature Extraction\nVector 30s (kx_epoch_record_t, 32B)"]
        A3["(Phase 2 - A3 Optional)\nOn-device RF/LightGBM C Inference"]
        FLASH["LittleFS Ring Buffer\n/littlefs/sess_<id>.kxb"]
        UI["ST7789 Touch + Hotkey\nTIB_START / TIB_END / SOS"]
        ALERT["kx_alert + Buzzer\n(flags.buzzer_active + 2s)"]
        SENS --> DSP --> FLASH
        DSP -.-> A3 -.-> FLASH
        UI --> DSP
        UI --> ALERT
        DSP --> ALERT
    end

    subgraph BACKEND["Backend Python (FastAPI + MQTT Worker)"]
        API["POST /api/v1/sessions/binary\nBinary Decoder + CRC-16"]
        ML["Sleep/Wake Model\nRF / LightGBM / 1D-CNN-BiGRU + Post-proc"]
        ENGINE["Sleep Health Engine\nTST/SOL/SE/WASO | Rolling 14d | RU-SATED | CSD/PSQI"]
        DB[("SQLite / PostgreSQL")]
        MQTT["MQTT Broker\nAlert / Status / Cmd"]
        API --> ML --> ENGINE --> DB
        MQTT --> DB
    end

    subgraph APP["Flutter App (monitor_app)"]
        DASH["Dashboard Giấc ngủ\nHypnogram | 6 trục RU-SATED | Rolling 14d"]
        DIARY["Nhật ký CSD sáng (<30s)\n& Khảo sát PSQI + Đối chiếu ΔTST/ΔSOL"]
        PUSH["Trạng thái thiết bị\n& Cảnh báo mềm Realtime"]
    end

    FLASH -->|"HTTP Binary Sync (~30 KB/đêm)"| API
    ALERT -->|"MQTT QoS 1 (kx_alert_packet_t, 24B)"| MQTT
    DB -->|"REST API"| DASH
    DIARY -->|"REST API"| ENGINE
    MQTT -->|"MQTT Realtime"| PUSH
```

### Nguyên tắc phân chia trách nhiệm (A2 + Cải tiến Flutter)

1. **KxWatch (ESP32-S3):**
   - Thu thập tín hiệu đa cảm biến ổn định, lọc nhiễu và trích xuất **vector đặc trưng 30 giây** tại biên.
   - Đảm bảo **không mất dữ liệu khi rớt Wi-Fi** nhờ bộ đệm vòng trên Flash (`LittleFS`).
   - Đánh dấu chính xác mốc **Time in Bed (TIB)** qua phím cứng Hotkey hoặc nút Sleep trên màn hình cảm ứng.
   - Phát **cảnh báo cứng** qua Buzzer (nhịp tim/SpO2 vượt ngưỡng nguy hiểm, xác nhận SOS) và đồng thời gắn cờ `buzzer_active` để tránh làm bẩn mẫu cảm biến.
2. **Backend Python (Mới — tách logic nặng khỏi App):**
   - Giải mã gói Binary (`CRC16`), chạy mô hình **Sleep/Wake** (scikit-learn/LightGBM/PyTorch) và **Sleep Health Engine** (RU-SATED, Rolling Baseline, CSD/PSQI).
   - Nhận sự kiện cảnh báo thời gian thực từ **MQTT Broker** (giữ tương thích kiến trúc Đồ án 2) và đẩy cảnh báo mềm sang Flutter App.
3. **Ứng dụng Flutter (Kế thừa & Cải tiến từ Đồ án 2):**
   - Giữ nền tảng MQTT cho trạng thái thiết bị & cảnh báo mềm, bổ sung gọi REST API sang Backend Python để hiển thị báo cáo giấc ngủ chuẩn khoa học.
   - **Điểm cải tiến chính so với Đồ án 2:**
     - Biểu đồ **Hypnogram** (Sleep/Wake theo trục thời gian) + 4 chỉ số cốt lõi (**TST, SOL, SE, WASO**).
     - Biểu đồ **Radar / 6 thanh RU-SATED** thay cho nhãn "Tốt/Xấu" đơn lẻ.
     - Đường xu hướng **Rolling Baseline 14 ngày** (hiển thị độ lệch hôm nay so với đường nền cá nhân).
     - Màn hình nhập nhanh **CSD** mỗi sáng (< 30 giây), màn hình khảo sát **PSQI** định kỳ, và thẻ **Đối chiếu Khách quan vs Chủ quan** (ΔTST, ΔSOL).

---

## 2. Máy trạng thái thiết bị (FSM) & Cơ chế đánh dấu Time in Bed (TIB)

### 2.1. Quy ước thao tác Hotkey & Màn hình cảm ứng ST7789

Để đánh dấu **Time in Bed (TIB)** chính xác mà **không bị chạm nhầm vào chăn/gối khi ngủ** hoặc **kích nhầm SOS**:

| Thao tác | Nguồn kích hoạt | Hành vi hệ thống |
| :--- | :--- | :--- |
| **Bấm ngắn (< 0.8s)** | Phím cứng Hotkey | Đánh thức màn hình ST7789 (trong Sleep Mode chỉ hiện giờ + icon trạng thái ngủ độ sáng thấp 15% trong 5 giây rồi tự tắt) |
| **Nhấn giữ 2 giây (2.0s – 3.5s)** | Phím cứng Hotkey | **Toggle Sleep Mode:** Bắt đầu phiên ngủ (`TIB_START`, nguồn `HOTKEY`) hoặc Kết thúc phiên ngủ (`TIB_END`, nguồn `HOTKEY`), kèm 1 tiếng bíp ngắn xác nhận |
| **Nhấn giữ ≥ 5 giây (hoặc bấm nhanh 3 lần)** | Phím cứng Hotkey | **Kích hoạt SOS:** Bật Buzzer chu kỳ cảnh báo + bật Wi-Fi gửi gói `kx_alert_packet_t (SOS)` qua MQTT |
| **Giữ nút `Sleep` trên màn hình (1.0s)** | Màn hình cảm ứng ST7789 | Bắt đầu phiên ngủ (`TIB_START`, nguồn `TOUCHSCREEN`) → hiện đếm ngược 3s rồi **tắt hoàn toàn màn hình + tắt bộ điều khiển cảm ứng** |
| **Bấm ngắn Hotkey → Giữ nút `Wake Up` (1.0s)** | Hotkey + ST7789 | Kết thúc phiên ngủ (`TIB_END`, nguồn `TOUCHSCREEN`) → chuyển sang `SYNC_BATCH` đồng bộ dữ liệu đêm lên Backend |

**Chống chạm nhầm khi ngủ:** Ngay khi vào trạng thái `SLEEP_MONITORING`, firmware **tắt đèn nền + đưa ST7789 vào Sleep In (`0x10`) + đưa IC cảm ứng vào Sleep/Disable INT**. Chỉ phím cứng Hotkey mới đánh thức được màn hình.

### 2.2. Biểu đồ trạng thái (State Machine)

```mermaid
stateDiagram-v2
    [*] --> ACTIVE_UI : Power On / Boot

    ACTIVE_UI --> SLEEP_MONITORING : Hotkey giữ 2s hoặc giữ nút Sleep 1s\n(ghi TIB_START, khóa cảm ứng, tắt ST7789)
    ACTIVE_UI --> OFF_WRIST_DEEP_SLEEP : Tháo đồng hồ (IR proximity off)\n& không tương tác
    ACTIVE_UI --> ALERT_SOS : Hotkey giữ >= 5s (hoặc 3x nhanh)\nhoặc HR/SpO2 vượt ngưỡng nguy hiểm

    OFF_WRIST_DEEP_SLEEP --> ACTIVE_UI : Wake-on-Motion (LIS2DW12 INT1)\nhoặc nhấn Hotkey

    SLEEP_MONITORING --> SLEEP_MONITORING : Hotkey bấm ngắn (<0.8s)\n(peek đồng hồ 15% sáng trong 5s)
    SLEEP_MONITORING --> SYNC_BATCH : Hotkey giữ 2s hoặc Peek + giữ Wake Up 1s\n(ghi TIB_END, đóng file .kxb)
    SLEEP_MONITORING --> ALERT_SOS : Hotkey >= 5s hoặc HR/SpO2 nguy hiểm\n(đặt flags.buzzer_active = 1 + 2s hồi phục)

    SYNC_BATCH --> ACTIVE_UI : HTTP 200 ACK (accepted_epochs == epoch_count)\nhoặc timeout Wi-Fi (giữ file trên LittleFS)
    ALERT_SOS --> ACTIVE_UI : Hủy cảnh báo / hoàn tất gửi MQTT QoS 1
```

---

## 3. Chiến lược Quản lý Năng lượng & Bảng Power Budget (Pin ~500 mAh)

### 3.1. Nguyên lý cốt lõi: Light Sleep + Hardware FIFO (trong phiên ngủ) & Deep Sleep (ngoài phiên ngủ)

- Trong `SLEEP_MONITORING`, **ESP32-S3 sử dụng Automatic Light Sleep** (`esp_pm_configure` với `light_sleep_enable = true`, CPU frequency scaling 80 MHz / 10 MHz) kết hợp **FreeRTOS Tickless Idle**:
  - Giữ toàn bộ trạng thái RAM, bộ lọc IIR/bandpass DSP và bộ đếm mẫu liên tục cho epoch 30 giây mà không mất 150–300 ms thời gian boot lại như Deep Sleep.
  - CPU chỉ thức dậy trong vài mili-giây mỗi 1 giây khi FIFO của `LIS2DW12` (25 mẫu @ 25 Hz) hoặc `MAX30102` (watermark FIFO) phát ngắt phần cứng.
- **Deep Sleep + RTC Memory** được sử dụng khi:
  1. Thiết bị ở trạng thái `OFF_WRIST_DEEP_SLEEP` (tháo đồng hồ — đánh thức qua chân ngắt Wake-on-Motion `INT1` của LIS2DW12 hoặc phím cứng).
  2. Lưu `BSSID`, `channel`, `IP tĩnh/DHCP lease` trong **RTC Slow Memory** để khi kết thúc phiên ngủ hoặc có cảnh báo SOS, thời gian kết nối Wi-Fi rút ngắn xuống **< 1.5 giây**.

### 3.2. Cấu hình cảm biến & Bảng ước tính dòng tiêu thụ (Sleep Mode — 10 giờ)

| Thành phần | Chế độ vận hành trong `SLEEP_MONITORING` | Dòng đỉnh | Chu kỳ hoạt động (Duty Cycle) | Dòng trung bình ước tính |
| :--- | :--- | :--- | :--- | :--- |
| **ESP32-S3** | Automatic Light Sleep (~0.5 mA) + Wake xử lý FIFO/DSP 1 lần/giây (~35 mA trong ~15 ms) | 40 mA | 1.5% active | **~1.1 mA** |
| **LIS2DW12** | Low-Power Mode 2, ODR = **25 Hz**, ±4g, FIFO 32-level (watermark = 25 → INT1 mỗi 1.0s) | 5 µA | 100% | **~0.003 mA** |
| **MAX30102** | SpO2 Mode (Red+IR), **50 Hz**, Pulse Width **69–118 µs**, AGC LED **8–12 mA**, FIFO watermark = 25 | 15 mA (xung µs) | ~1% LED + IC 0.6 mA | **~1.2 – 2.2 mA** |
| **TMP117** | **One-Shot Mode**, kích đo 1 lần / 30 giây (~15.5 ms chuyển đổi @ 135 µA, shutdown 0.15 µA) | 0.14 mA | 0.05% | **~0.001 mA** |
| **ST7789 + Touch** | Display Sleep In + Backlight OFF + Touch Sleep | 0 mA | 0% | **~0.05 mA** |
| **Buzzer** | Tắt (chỉ kêu khi có cảnh báo) | 30 mA | 0% | **0 mA** |
| **Flash (LittleFS)** | Ghi 1 page 4 KB mỗi ~64 phút (128 epochs × 32B) | 15 mA | < 0.01% | **~0.01 mA** |
| **Wi-Fi Sync** | Tắt suốt đêm; bật 1 lần cuối phiên ngủ truyền ~35 KB Binary (~3 giây @ 150 mA) | 180 mA | 0.008% (trên 10h) | **~0.015 mA** |
| **Hao hụt TPS63070 + mạch phụ** | Hiệu suất buck-boost ~88–92%, dòng tĩnh ~60 µA + điện trở pull-up I2C | — | 100% | **~0.5 – 1.0 mA** |
| **TỔNG ƯỚC TÍNH** | **Toàn hệ thống trong chế độ đo giấc ngủ** | — | — | **~2.9 – 4.4 mA** *(dự phòng biên an toàn: 8 mA)* |

- **Đánh giá thời lượng pin với Li-Po ~500 mAh (dung lượng khả dụng ~420 mAh):**
  - Ở mức trung bình thực tế ~4.5 mA → **~90 giờ** đo ngủ liên tục.
  - Ngay cả trong kịch bản xấu nhất (~10 mA, gồm bật màn hình vài lần và LED MAX30102 tăng dòng do da tối màu/đeo lỏng) → **~42 giờ**, dư sức đáp ứng yêu cầu đo xuyên đêm (8–12 giờ) kèm sử dụng ban ngày.
- **Chế độ dự phòng tiết kiệm sâu (Duty-cycled PPG):** Nếu đo thực tế trên `gerber-kxwatch_Y2` thấy MAX30102 tốn dòng cao hơn dự kiến, bật mode đo PPG **15s ON / 15s SHUTDOWN** trong mỗi epoch 30s (vẫn giữ LIS2DW12 25 Hz liên tục) để cắt thêm ~45% dòng PPG.

---

## 4. Quản lý nhiễu chéo & Cách ly nhiệt

1. **Buzzer ↔ Cảm biến sinh học:**
   - Khi `kx_alert` kích Buzzer (cảnh báo cứng hoặc bíp xác nhận), đặt cờ `flags.buzzer_active = 1` trong suốt thời gian kêu + **2 giây hồi phục**; bộ `kx_dsp` bỏ qua mẫu PPG/ACC trong cửa sổ này khi cập nhật HR/SpO2 và gắn cờ trên `kx_epoch_record_t`.
2. **Cách ly nhiệt TMP117:**
   - Không bật Wi-Fi đồng thời với chu kỳ đọc nhiệt độ da phục vụ giấc ngủ.
   - Đọc TMP117 trước khi ghi Flash hoặc bật màn hình.
   - Đầu vào ML sử dụng **độ lệch tương đối theo đêm (`ΔT_skin` và `dT/dt`)** thay vì trị tuyệt đối `°C` để miễn nhiễm với offset nhiệt môi trường/mạch.
