# 02. Đặc tả Giao thức Nhị phân (Binary Protocol) & Đồng bộ Dữ liệu (KxWatch)

- **Phiên bản giao thức:** `PROTO_VER = 0x01`
- **Thứ tự byte (Endianness):** **Little-Endian** (khớp trực tiếp với ESP32-S3 Xtensa LX7 và Python `struct` prefix `<`).
- **Kiểm tra toàn vẹn:** **CRC-16/CCITT-FALSE** (`poly = 0x1021`, `init = 0xFFFF`, `xorout = 0x0000`).

---

## 1. Tổng quan các loại gói tin

| Loại gói (`msg_type`) | Kích thước cố định | Kênh truyền | Mục đích |
| :--- | :--- | :--- | :--- |
| `0x01` — `kx_session_header_t` | **32 bytes** | HTTP POST / MQTT Batch | Siêu dữ liệu đầu phiên ngủ (ID phiên, `TIB_START`, `TIB_END`, nguồn bấm nút, phiên bản firmware, số lượng epoch) |
| `0x02` — `kx_epoch_record_t` | **32 bytes / epoch** | HTTP POST / MQTT Batch | Vector đặc trưng trích xuất mỗi epoch **30 giây** (HR, HRV, SpO2, Skin Temp, ACC, SQI, cờ trạng thái) |
| `0x03` — `kx_alert_packet_t` | **24 bytes** | MQTT Realtime (QoS 1) | Cảnh báo tức thời: SOS Hotkey, HR/SpO2 vượt ngưỡng, pin yếu |
| `0x04` — `kx_raw_calib_frame_t` | **20 bytes / mẫu** *(Debug only)* | USB Serial / Wi-Fi Lab | Chế độ Debug/Calibration dùng khi đối chiếu tín hiệu thô với Garmin Forerunner 165 |

**Hiệu quả dung lượng:** Một đêm ngủ 8 giờ = 960 epochs × 32 bytes + 32 bytes header = **30,752 bytes (~30.0 KB)** — nhỏ hơn **~10–15 lần** so với JSON tương đương (~350–450 KB), rút ngắn thời gian bật Wi-Fi xuống dưới 3 giây.

---

## 2. Đặc tả chi tiết từng cấu trúc (Byte-Level Spec)

### 2.1. Header phiên ngủ — `kx_session_header_t` (32 bytes)

```c
#define KX_MAGIC_SESSION  0x4B58  // "KX"
#define KX_PROTO_VERSION  0x01

// Bitmask cho trường header_flags (byte [29])
#define KX_HDR_FLAG_TIME_UNSYNCED  (1U << 0) // 1 = Phiên bắt đầu khi chưa có giờ UTC (timestamp tương đối từ lúc boot)
#define KX_HDR_FLAG_CRASH_RECOVER  (1U << 1) // 1 = Header được khôi phục sau reset/mất nguồn đột ngột

typedef enum {
    KX_TRIG_UNKNOWN     = 0,
    KX_TRIG_HOTKEY      = 1,  // Nhấn giữ phím cứng 2s
    KX_TRIG_TOUCHSCREEN = 2,  // Nút Sleep/Wake trên ST7789
    KX_TRIG_APP_REMOTE  = 3,  // Kích hoạt từ Flutter App
    KX_TRIG_AUTO_DETECT = 4   // Fallback tự động phát hiện
} kx_tib_trigger_t;

typedef struct __attribute__((packed)) {
    uint16_t magic;            // [0..1]   0x4B58 ("KX")
    uint8_t  proto_ver;        // [2]      0x01
    uint8_t  msg_type;         // [3]      0x01 (SESSION_HEADER)
    uint32_t device_id;        // [4..7]   4 byte cuối MAC ESP32-S3
    uint32_t session_id;       // [8..11]  Unix timestamp lúc tạo phiên
    uint32_t tib_start_ts;     // [12..15] Mốc Time in Bed bắt đầu (Unix UTC, giây)
    uint32_t tib_end_ts;       // [16..19] Mốc Time in Bed kết thúc (0 nếu chưa kết thúc)
    uint16_t epoch_count;      // [20..21] Tổng số bản ghi kx_epoch_record_t kèm theo
    uint8_t  epoch_sec;        // [22]     Độ dài epoch = 30 (giây)
    uint8_t  start_trigger;    // [23]     kx_tib_trigger_t lúc bắt đầu
    uint8_t  end_trigger;      // [24]     kx_tib_trigger_t lúc kết thúc
    uint8_t  battery_start_pct;// [25]     % pin đầu phiên (0..100)
    uint8_t  battery_end_pct;  // [26]     % pin cuối phiên (0..100)
    uint8_t  fw_ver_major;     // [27]     Phiên bản firmware major
    uint8_t  fw_ver_minor;     // [28]     Phiên bản firmware minor
    uint8_t  header_flags;     // [29]     Bitmask KX_HDR_FLAG_* (giữ nguyên kích thước 32B)
    uint16_t crc16;            // [30..31] CRC-16/CCITT-FALSE tính trên bytes [0..29]
} kx_session_header_t;         // sizeof == 32 bytes
```

- **Python `struct` format:** `<HBBIIIIHBBBBBBBBH` (32 bytes).

---

### 2.2. Bản ghi đặc trưng Epoch 30 giây — `kx_epoch_record_t` (32 bytes)

```c
// Bitmask cho trường flags (uint8_t)
#define KX_FLAG_WEARING         (1U << 0) // 1 = Đang đeo trên cổ tay (IR proximity OK)
#define KX_FLAG_BUZZER_ACTIVE   (1U << 1) // 1 = Buzzer kêu trong epoch (đánh dấu artifact)
#define KX_FLAG_MOTION_ARTIFACT (1U << 2) // 1 = Nhiễu chuyển động mạnh làm giảm tin cậy PPG
#define KX_FLAG_SLEEP_MODE      (1U << 3) // 1 = Đang trong phiên Sleep Mode (giữa TIB_START..TIB_END)
#define KX_FLAG_HR_VALID        (1U << 4) // 1 = HR/RMSSD hợp lệ (ppg_sqi >= ngưỡng)
#define KX_FLAG_SPO2_VALID      (1U << 5) // 1 = SpO2 hợp lệ
#define KX_FLAG_TEMP_VALID      (1U << 6) // 1 = TMP117 đọc thành công
#define KX_FLAG_EDGE_PRED_VALID (1U << 7) // 1 = edge_sleep_prob có giá trị (Phase 2 - A3)

typedef struct __attribute__((packed)) {
    uint32_t epoch_ts;          // [0..3]   Unix UTC timestamp đầu epoch 30s
    uint16_t hr_mean_x10;       // [4..5]   Nhịp tim TB * 10 (vd: 645 = 64.5 bpm; 0xFFFF = invalid)
    uint16_t hr_std_x10;        // [6..7]   Độ lệch chuẩn HR trong 30s * 10 (0xFFFF = invalid)
    uint16_t rmssd_ms_x10;      // [8..9]   RMSSD từ IBI * 10 (ms; 0xFFFF = invalid)
    uint16_t spo2_mean_x10;     // [10..11] SpO2 TB * 10 (vd: 978 = 97.8%; 0xFFFF = invalid)
    int16_t  temp_c_x100;       // [12..13] Nhiệt độ da TMP117 * 100 (vd: 3425 = 34.25°C; 0x7FFF = invalid)
    uint16_t acc_enmo_mg;       // [14..15] ENMO trung bình trong 30s (đơn vị mg)
    uint16_t acc_mad_mg;        // [16..17] Mean Amplitude Deviation (đơn vị mg)
    uint16_t acc_activity_cnt;  // [18..19] Activity count chuẩn hóa trong 30s
    int16_t  acc_z_angle_x10;   // [20..21] Góc nghiêng trục Z cổ tay TB * 10 (-900..+900 = -90°..+90°)
    uint16_t acc_angle_chg_x10; // [22..23] Tổng trị tuyệt đối độ lệch góc cổ tay trong 30s * 10
    uint8_t  ppg_sqi;           // [24]     Signal Quality Index (0..100)
    uint8_t  flags;             // [25]     Bitmask KX_FLAG_*
    uint8_t  edge_sleep_prob;   // [26]     (Phase 2 - A3) Xác suất ngủ 0..255 (255 = 1.0)
    uint8_t  acc_max_g_x100;    // [27]     Đỉnh biên độ gia tốc động * 100 (vd: 150 = 1.50g)
    uint16_t ibi_count;         // [28..29] Số nhịp tim (IBI) hợp lệ bắt được trong 30s
    uint16_t crc16;             // [30..31] CRC-16/CCITT-FALSE tính trên bytes [0..29]
} kx_epoch_record_t;            // sizeof == 32 bytes
```

- **Python `struct` format:** `<IHHHHhHHHhHBBBBHH` (32 bytes).
- **Quy ước giá trị thiếu (Sentinel Values):**
  - Trường `uint16_t` không hợp lệ: `0xFFFF` (65535) → Backend chuyển thành `NaN` trước khi đưa vào LightGBM/imputer.
  - Trường `int16_t` không hợp lệ: `0x7FFF` (32767) → Backend chuyển thành `NaN`.

---

### 2.3. Gói cảnh báo tức thời — `kx_alert_packet_t` (24 bytes)

```c
typedef enum {
    KX_ALERT_SOS_BUTTON = 1,
    KX_ALERT_HR_HIGH    = 2,
    KX_ALERT_HR_LOW     = 3,
    KX_ALERT_SPO2_LOW   = 4,
    KX_ALERT_TEMP_HIGH  = 5,
    KX_ALERT_LOW_BAT    = 6
} kx_alert_type_t;

typedef struct __attribute__((packed)) {
    uint16_t magic;            // [0..1]   0x4B58
    uint8_t  proto_ver;        // [2]      0x01
    uint8_t  msg_type;         // [3]      0x03 (ALERT)
    uint32_t device_id;        // [4..7]
    uint32_t alert_ts;         // [8..11]  Unix UTC timestamp
    uint8_t  alert_type;       // [12]     kx_alert_type_t
    uint8_t  severity;         // [13]     1 = Warning, 2 = Critical
    uint16_t hr_x10;           // [14..15]
    uint16_t spo2_x10;         // [16..17]
    int16_t  temp_c_x100;      // [18..19]
    uint8_t  battery_pct;      // [20]
    uint8_t  reserved;         // [21]
    uint16_t crc16;            // [22..23] CRC-16/CCITT-FALSE trên [0..21]
} kx_alert_packet_t;           // sizeof == 24 bytes
```

- **Python `struct` format:** `<HBBIIBBHHhBBH` (24 bytes).

---

## 3. Luồng lưu trữ & Đồng bộ tin cậy (Store-and-Forward)

1. **Lưu cục bộ trên KxWatch (`LittleFS`):**
   - Mỗi phiên ngủ tạo 1 file nhị phân `/littlefs/sess_<session_id>.kxb` gồm `1 × kx_session_header_t` nối tiếp bởi `N × kx_epoch_record_t`.
   - RAM đệm 8 epochs (256 bytes, tương đương 4 phút) rồi ghi nối (append) xuống Flash để giảm chu kỳ xóa/ghi Flash và tiết kiệm pin.
   - Khi kết thúc phiên ngủ (`TIB_END`), cập nhật lại `tib_end_ts`, `epoch_count`, `end_trigger`, `battery_end_pct`, `crc16` ở 32 bytes đầu file.
2. **Đồng bộ lên Backend (`SYNC_BATCH`):**
   - **Endpoint HTTP chính:** `POST /api/v1/sessions/binary` với `Content-Type: application/octet-stream`, kèm các HTTP header:
     - `X-Device-ID`: 4 byte cuối MAC ESP32-S3 (hex)
     - `X-Session-ID`: `session_id` của phiên ngủ
     - `X-Device-Now-UTC`: giá trị `time(NULL)` trên ESP32-S3 ngay lúc gửi request (dùng để Backend tính độ trôi RTC nội $\Delta_{\text{drift}}$ và nội suy tuyến tính lại `epoch_ts`, hoặc bù offset toàn phiên nếu `KX_HDR_FLAG_TIME_UNSYNCED == 1`)
   - **Phản hồi ACK từ Backend (JSON nhỏ):**

```json
{"status": "ok", "session_id": 1795820400, "accepted_epochs": 960, "crc_errors": 0, "server_utc": 1795850412}
```

   - Ngay sau khi nhận `HTTP 200` + `accepted_epochs == epoch_count`: KxWatch cập nhật đồng hồ hệ thống bằng `settimeofday()` từ `server_utc` (nếu có), sau đó mới đánh dấu file là đã đồng bộ / xóa khỏi vòng đệm. Nếu rớt Wi-Fi, file vẫn nằm an toàn trong Flash (lưu tối thiểu **7–14 đêm** trên phân vùng LittleFS) và tự thử đồng bộ lại lần sau.
3. **Kênh MQTT (kế thừa Đồ án 2):**
   - `kxwatch/<device_id>/alert` (QoS 1): gửi `kx_alert_packet_t` (nhị phân 24B hoặc JSON nhẹ tương thích App cũ).
   - `kxwatch/<device_id>/status` (QoS 0, retain): pin, trạng thái `ACTIVE`/`SLEEP`/`SYNC`, thời gian đồng bộ gần nhất.
   - `kxwatch/<device_id>/cmd` (QoS 1): lệnh từ App (đồng bộ giờ NTP/UTC, cấu hình ngưỡng cảnh báo).
