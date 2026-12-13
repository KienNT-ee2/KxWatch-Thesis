# 05. Đặc tả Kiến trúc Firmware & Luồng Hoạt động Thiết bị (KxWatch)

- **Phiên bản:** v1.0 (Architecture Freeze)
- **Nền tảng mục tiêu:** `ESP32-S3-WROOM-1-N16R8` (Dual-Core Xtensa LX7, 16 MB Quad Flash, 8 MB Octal PSRAM) — **ESP-IDF v5.4.3** (`FreeRTOS`)
- **Kiến trúc đã chốt:** **Kiến trúc Lai "Dual-Plane" (Event-Driven Active FSM + FreeRTOS Producer–Consumer Pipeline)**
- **Tài liệu liên quan:**
  - Hệ thống & Power Budget: [`docs/01_architecture_and_power_budget.md`](01_architecture_and_power_budget.md)
  - Giao thức nhị phân `.kxb`: [`docs/02_binary_protocol.md`](02_binary_protocol.md)
  - Pinout & Hardware Gotchas: [`hardware/PINOUT_AND_ROADMAP.md`](../hardware/PINOUT_AND_ROADMAP.md)
  - Checklist Bring-up PCB: [`hardware/bringup_checklist.md`](../hardware/bringup_checklist.md)

---

## 1. Bối cảnh & Quyết định chọn Kiến trúc Lai "Dual-Plane"

Firmware KxWatch phải đồng thời thỏa mãn 4 ràng buộc kỹ thuật đặc thù:
1. **Ngân sách năng lượng xuyên đêm (`< 8–10 mA`, mục tiêu `~3.0–4.5 mA` trên pin Li-Po 500 mAh):** Bắt buộc dùng **Hardware FIFO** (`LIS2DW12` 25 Hz, `MAX30102` 50 Hz) kết hợp **ESP-IDF Automatic Light Sleep + FreeRTOS Tickless Idle** trong `SLEEP_MONITORING` và **Deep Sleep** khi ở `OFF_WRIST_DEEP_SLEEP`.
2. **Không mất mẫu thời gian thực trên bus chia sẻ:** 3 cảm biến (`LIS2DW12`, `MAX30102`, `TMP117`) dùng chung `I2C_NUM_0` (`GPIO4/5`), trong khi `LittleFS`, `LVGL/ST7789`, và `Wi-Fi` có độ trễ chặn lớn.
3. **Chống nhiễu chéo & ràng buộc phần cứng thực tế:** `BUZZER` (`GPIO38`) gây nhiễu PPG/ACC (cần blanking `+2s`); `TMP117` nhạy nhiệt tự sinh từ Wi-Fi/Flash/LCD; `BTN_HOTKEY` (`GPIO39`) không phải RTC GPIO; `TP_RESET_ASSERT` (`GPIO47`) đảo logic; không có IC RTC ngoài hay thạch anh 32.768 kHz ngoài (`GPIO15` dùng cho `TEMP_ALERT`).
4. **Hỗ trợ Mock/Replay Mode & nâng cấp A2 → A3:** Phải chạy được ngay trên kit dev ESP32-S3 bằng dữ liệu thật (DREAMT / PhysioNet) khi chờ PCB, và có sẵn điểm cắm mô hình ML nhúng (Phase 2 — A3).

### So sánh nhanh các phương án đã đánh giá

| Phương án | Tham chiếu | Đánh giá cho KxWatch | Quyết định |
| :--- | :--- | :--- | :---: |
| **PA1:** Polling / Superloop (kiểu Đồ án 2 cũ) | Firmware cũ `main.c`, Watchy (E-Ink) | `vTaskDelay(10ms)` phá vỡ Tickless Idle (> 25–40 mA), dễ tràn FIFO khi ghi Flash/Wi-Fi | Loại |
| **PA2:** FreeRTOS Pipeline + FSM tập trung | **InfiniTime**, **ESP-IDF PM Guide** | Rất khớp ESP-IDF, tối ưu pin tốt, phù hợp tiến độ 6 tuần; cần kỷ luật ownership tránh biến toàn cục | Kế thừa Data Plane |
| **PA3:** Active Object + HSM thuần | **Miro Samek (QP/C, FreeACT)** | Độ tin cậy cao, không race condition; nhưng kéo full framework QP/C vào ESP-IDF bị over-engineering | Kế thừa triết lý Control Plane |
| **PA4:** Pub/Sub Message Bus thuần | **ZSWatch (Zephyr ZBUS)**, `esp_event` | Giảm phụ thuộc tốt nhưng không phù hợp truyền dữ liệu thô 75 mẫu/s qua bus chung | Kế thừa `esp_event` cho sự kiện hệ thống |
| **Đề xuất: Kiến trúc Lai "Dual-Plane"** | **PA2 + tinh hoa PA3 & PA4** | Tách rạch ròi **Data Plane** (Pipeline tốc độ cao, Single-Owner Bus) và **Control Plane** (Active FSM + `esp_event` + PM Lock tập trung) | **CHỌN** |

---

## 2. Kiến trúc Tổng thể Dual-Plane

```mermaid
flowchart TB
    subgraph ISR["Hardware Interrupts (ISR < 5 µs)"]
        I_ACC["GPIO7: ACC_INT1 (RTC)\nLIS2DW12 FIFO 1.0s / Motion"]
        I_PPG["GPIO6: PPG_INT (RTC)\nMAX30102 FIFO 0.5s"]
        I_TMP["GPIO15: TEMP_ALERT (RTC)\nTMP117 One-Shot"]
        I_BTN["GPIO39: BTN_HOTKEY\nShort / 2s / 5s (Light Sleep only)"]
        I_TP["GPIO8: TP_INT (RTC)\nCST816T Touch"]
    end

    subgraph DATA["DATA PLANE (Core 0 — Producer-Consumer Pipeline, Zero-Mutex I2C0)"]
        ACQ["sensor_acq_task (Prio 7)\nSingle-Owner I2C_NUM_0\nhoặc Mock/Replay Source"]
        DSP["dsp_epoch_task (Prio 5)\nLọc PPG/ACC, Blanking +2s,\nTạo kx_epoch_record_t (30s)\n+ Hook A3 ML (Phase 2)"]
        SYNC["storage_sync_task (Prio 4)\nĐệm 8 epochs -> LittleFS (.kxb)\nWi-Fi Fast-Reconnect -> HTTP/MQTT"]
        ACQ -->|"Queue: kx_sensor_batch_t"| DSP
        DSP -->|"Queue: kx_epoch_record_t (32B)"| SYNC
    end

    subgraph CTRL["CONTROL PLANE (Core 0 — Event-Driven Active FSM)"]
        FSM["sys_fsm_task (Prio 6)\nActive FSM 5 trạng thái\nSở hữu esp_pm_lock, Buzzer, BAT_ADC, kx_time"]
        EVT(("esp_event_loop\nKX_EVT_* Pub/Sub"))
        FSM <--> EVT
    end

    subgraph UI["UI PLANE (Core 1 — Single-Owner SPI2 + I2C1)"]
        UIT["ui_task (Prio 3)\nLVGL + ST7789 + CST816T\nSLEEP: dừng timer, block portMAX_DELAY"]
    end

    I_ACC & I_PPG & I_TMP -->|"xTaskNotifyFromISR (bitmask)"| ACQ
    I_BTN -->|"Debounce Timer -> Queue"| FSM
    I_TP -->|"Wake / Read"| UIT

    DSP -.->|"KX_EVT_EPOCH_READY / ALERT / OFF_WRIST"| EVT
    FSM -->|"Lệnh SYNC_BATCH / ALERT_SOS"| SYNC
    FSM -->|"ACTIVE / PEEK 5s / SLEEP"| UIT
```

### Ba nguyên tắc thiết kế bất biến (Architectural Invariants)
1. **Single-Owner Hardware Bus (Không tranh chấp, không cần mutex chéo task):**
   - `I2C_NUM_0` (`GPIO4/5`) chỉ thuộc quyền truy cập của `sensor_acq_task`.
   - `SPI2` (`ST7789`) và `I2C_NUM_1` (`CST816T`) chỉ thuộc quyền truy cập của `ui_task`.
   - `LittleFS` và `Wi-Fi/HTTP/MQTT` chỉ thuộc quyền truy cập của `storage_sync_task`.
   - `esp_pm_lock`, `BUZZER (GPIO38)`, `BAT_ADC (GPIO1/2)` chỉ do `sys_fsm_task` điều phối.
2. **Tickless-Safe Sleeping (Không bao giờ polling trong `SLEEP_MONITORING`):**
   - Mọi task trong chế độ ngủ phải chờ trên `xTaskNotifyWait(..., portMAX_DELAY)` hoặc `xQueueReceive(..., portMAX_DELAY)`.
   - `ui_task` phải dừng LVGL timer và block vô hạn khi màn hình tắt; tuyệt đối không chạy `vTaskDelay(10ms)` như mã nguồn Đồ án 2 cũ.
3. **Buzzer & Thermal Isolation:**
   - Khi `sys_fsm_task` kích Buzzer, cập nhật ngay biến atomic `g_buzzer_blank_until_us = esp_timer_get_time() + 2000000LL` (cộng thời lượng kêu); `dsp_epoch_task` kiểm tra biến này để bỏ qua mẫu bị nhiễu và dựng cờ `KX_FLAG_BUZZER_ACTIVE`.
   - `TMP117` (One-Shot) được kích ở giây thứ 28 và đọc ở giây thứ 29 của mỗi epoch — luôn **trước** khi ghi Flash, bật màn hình hay bật Wi-Fi.

---

## 3. Phân bổ FreeRTOS Tasks, Core, Priority & PM Lock

| Task | Core | Priority | Stack | Tài nguyên sở hữu | Cơ chế chờ / thức | Chiến lược `esp_pm_lock` |
| :--- | :---: | :---: | :---: | :--- | :--- | :--- |
| **`sensor_acq_task`** | Core 0 | **7** *(cao nhất)* | 4 KB | `I2C_NUM_0` (hoặc `kx_mock_source`) | `xTaskNotifyWait(portMAX_DELAY)` từ ISR `GPIO6/7/15` | Chỉ giữ `ESP_PM_APB_FREQ_MAX` trong ~5–10 ms đọc burst I2C rồi nhả ngay |
| **`sys_fsm_task`** | Core 0 | **6** | 4 KB | FSM, `BUZZER`, `BAT_ADC`, `kx_time`, `esp_pm` | `xQueueReceive(portMAX_DELAY)` từ `esp_event` / Timer / Hotkey | Giữ `NO_LIGHT_SLEEP` khi ở `ACTIVE_UI`, `PEEK_5S`, `ALERT_SOS`, `SYNC_BATCH`; **nhả sạch** khi ở `SLEEP_MONITORING` |
| **`dsp_epoch_task`** | Core 0 | **5** | 6–8 KB *(dư cho A3 ML)* | Trạng thái bộ lọc DSP, tích lũy epoch 30s | `xQueueReceive(portMAX_DELAY)` từ `sensor_acq_task` | Không giữ lock (chạy gọn ~5–10 ms ngay sau khi nhận batch) |
| **`storage_sync_task`** | Core 0 | **4** | 6 KB *(HTTP/MQTT)* | `LittleFS`, `Wi-Fi`, `HTTP`, `MQTT` | `xQueueReceive(portMAX_DELAY)` từ DSP & lệnh từ FSM | Chỉ giữ `CPU_FREQ_MAX` + `NO_LIGHT_SLEEP` lúc flush Flash hoặc bật Wi-Fi |
| **`ui_task`** | **Core 1** | **3** | 8 KB *(LVGL)* | `SPI2` (`ST7789`), `I2C1` (`CST816T`), `BL_PWM` | `ACTIVE_UI`: `lv_timer_handler()` + `TP_INT`. `SLEEP_MONITORING`: `ulTaskNotifyTake(portMAX_DELAY)` | Do `sys_fsm_task` cấp khi màn hình bật |

### Quy tắc phân bổ bộ nhớ (`ESP32-S3-N16R8`: 512 KB Internal SRAM + 8 MB Octal PSRAM)
- **Internal RAM (`MALLOC_CAP_INTERNAL`):** Toàn bộ stack của task có thao tác Flash/LittleFS (`storage_sync_task`), ISR data, `kx_sensor_batch_t`, và SPI DMA draw buffer cho ST7789 (`MALLOC_CAP_DMA`).
- **Octal PSRAM (`MALLOC_CAP_SPIRAM`):** Buffer phụ LVGL, bộ đệm debug calibration thô (`0x04`), dữ liệu giả lập Mock/Replay PhysioNet/DREAMT và bảng cây mô hình A3 lớn (nếu cần).
- **Tuyệt đối không động chạm `GPIO35, 36, 37`** (dành riêng cho Octal PSRAM).

---

## 4. Chi tiết 4 Luồng Hoạt động Chính (Operational Flows)

### 4.1. Luồng Boot & Phục hồi sau mất điện (`BOOT` → `ACTIVE_UI`)
1. `kx_board_init()`: khởi tạo `I2C0`, `I2C1`, `SPI2`, ADC pin (`ADC_ATTEN_DB_0` hoặc `2_5`), thực hiện chuỗi reset **đảo cực tính** cho `CST816T` (`GPIO47 = 1` → 10 ms → `GPIO47 = 0` → 50 ms).
2. Kiểm tra `esp_sleep_get_wakeup_cause()`:
   - Nếu thức từ `OFF_WRIST_DEEP_SLEEP` (qua `GPIO7 ACC_INT1`): khôi phục nhanh cấu hình cảm biến và vào `ACTIVE_UI`.
   - Nếu Cold Boot / Brownout: chạy **LittleFS Crash Recovery** — quét `/littlefs/sess_*.kxb`, với file nào có `tib_end_ts == 0` (chưa đóng sạch do sập nguồn giữa đêm), tự tính lại `epoch_count = (file_size - 32) / 32`, cập nhật lại header + CRC-16 để cứu toàn bộ dữ liệu đã ghi.
3. Khởi tạo `esp_event_loop` và 5 task.

### 4.2. Luồng Đo giấc ngủ xuyên đêm (`SLEEP_MONITORING`)
1. Kích hoạt bằng Hotkey giữ 2s (`KX_TRIG_HOTKEY`) hoặc giữ nút `Sleep` trên ST7789 1s (`KX_TRIG_TOUCHSCREEN`) → bíp 100 ms + đặt `g_buzzer_blank_until_us = now + 2.1s`.
2. **Tắt UI & chống chạm nhầm:** `BL_PWM (GPIO48) = 0` → `ST7789 SLPIN (0x10)` → `CST816T Sleep` + disable `TP_INT (GPIO8)` → báo `ui_task` dừng LVGL timer và block `portMAX_DELAY`.
3. **Cấu hình cảm biến chế độ tiết kiệm điện:**
   - `LIS2DW12`: 25 Hz Low-Power Mode 2, ±4g, FIFO watermark = 25 (`ACC_INT1` mỗi **1.0s**).
   - `MAX30102`: 50 Hz Red+IR, FIFO watermark = 25 (`PPG_INT` mỗi **0.5s**). *(Dự phòng Duty-cycled PPG 15s ON / 15s SHDN nếu đo thực tế vượt dòng mục tiêu).*
   - `TMP117`: Shutdown mặc định, kích **One-Shot** ở giây thứ 28 và đọc ở giây thứ 29 mỗi epoch.
4. **Cấu hình nguồn đánh thức Light Sleep:** bật `gpio_wakeup_enable()` cho `GPIO6`, `GPIO7`, `GPIO15`, `GPIO39` → `sys_fsm_task` nhả toàn bộ PM Lock → ESP32-S3 tự động rơi vào **Automatic Light Sleep (~0.5 mA)** giữa các nhịp FIFO.
5. **Chốt epoch & lưu bền vững:**
   - Mỗi **30s**: `dsp_epoch_task` đóng gói `kx_epoch_record_t` (32B + CRC-16) đẩy sang `storage_sync_task`.
   - Mỗi **4 phút (8 epochs = 256B)**: `storage_sync_task` append xuống `/littlefs/sess_<id>.kxb` + `fsync`.
6. **Chế độ Peek khi đang ngủ:** Bấm ngắn `BTN_HOTKEY` (< 0.8s) → `sys_fsm_task` cấp PM Lock 5s, đánh thức `ui_task` hiện giờ + icon ngủ (độ sáng 15%, cho phép giữ `Wake Up` 1s để kết thúc) → hết 5s tự tắt màn hình và ngủ tiếp.

### 4.3. Luồng Đồng bộ (`SYNC_BATCH`) & Cảnh báo tức thời (`ALERT_SOS`)
- **`SYNC_BATCH` (khi nhận `TIB_END`):**
  1. Flush toàn bộ epoch còn trong RAM xuống `.kxb`, đo pin cuối phiên (`GPIO2 = 1` → đợi 10 ms → đọc `GPIO1` → `GPIO2 = 0`), cập nhật 32 byte header đầu file (`tib_end_ts`, `epoch_count`, `end_trigger`, `battery_end_pct`, `crc16`).
  2. Giữ PM Lock → bật Wi-Fi (sử dụng `BSSID`/`channel` lưu trong `RTC_DATA_ATTR` để kết nối nhanh `< 1.5s`).
  3. Gửi `POST /api/v1/sessions/binary` kèm header `X-Device-ID`, `X-Session-ID`, và **`X-Device-Now-UTC`**.
  4. Nhận `HTTP 200` với `accepted_epochs == epoch_count` → cập nhật giờ từ trường `"server_utc"` → đánh dấu file đã đồng bộ / xóa vòng đệm → tắt hẳn Wi-Fi (`esp_wifi_stop()`) → về `ACTIVE_UI`. Nếu lỗi mạng, giữ nguyên file trên LittleFS để thử lại lần sau.
- **`ALERT_SOS` (Hotkey giữ ≥ 5s / bấm 3x nhanh, hoặc HR/SpO2 nguy hiểm liên tục ≥ 10–15s khi `ppg_sqi >= 60` & `WEARING == 1`):**
  - Đặt `g_buzzer_blank_until_us` → kêu Buzzer → bật Wi-Fi gửi `kx_alert_packet_t` (24B) qua **MQTT QoS 1** (`kxwatch/<device_id>/alert`) → nhận PUBACK → tắt Wi-Fi.

### 4.4. Luồng Tháo đồng hồ (`OFF_WRIST_DEEP_SLEEP`)
- Khi ở `ACTIVE_UI`, không tương tác và IR proximity của `MAX30102` báo tháo tay liên tục > 60s:
  - Đưa `MAX30102` vào `SHDN`, tắt `TMP117`, tắt `ST7789` & `CST816T`, kéo `BATADC_EN = 0`.
  - Chuyển `LIS2DW12` sang **Wake-on-Motion** (12.5 Hz LP Mode 1, ~1.6 µA) xuất ngắt trên `GPIO7 (ACC_INT1)`.
  - Kích hoạt `esp_sleep_enable_ext1_wakeup(1ULL << GPIO_NUM_7, ...)` *(không gán `GPIO39` vì không phải RTC GPIO)* → `esp_deep_sleep_start()`.

---

## 5. Chiến lược Timestamp 3 Tầng (Không có RTC ngoài / Không có thạch anh 32 kHz)

Vì ESP32-S3 trên KxWatch dùng **RTC nội bằng dao động RC**, đồng hồ hệ thống vẫn giữ xuyên qua Light/Deep Sleep nhưng cần xử lý mất giờ khi tắt công tắc `S1` và chống trôi nhiệt xuyên đêm:

### 5.1. Tách rạch ròi 2 nguồn thời gian trong code
- **`esp_timer_get_time()` (Monotonic µs):** Dùng để cắt nhịp epoch đúng 30s (`(now_us - start_mono_us) >= (epoch_idx + 1) * 30000000LL`), tính IBI (ms), debounce Hotkey, cửa sổ Buzzer blanking +2s.
- **`time(NULL)` (Wall-clock Unix UTC):** Chỉ dùng ghi `session_id`, `tib_start_ts`, `tib_end_ts`, `epoch_ts = session_start_wall_s + epoch_idx * 30U`, `alert_ts`. **Tuyệt đối không gọi `settimeofday()` khi đang trong phiên `SLEEP_MONITORING`.**

### 5.2. Giữ giờ & chống trôi 3 tầng
1. **Tầng 1 — Đồng bộ mốc tuyệt đối (Đa kênh):**
   - **Chính:** Lấy `"server_utc"` trả kèm ngay trong JSON ACK của `POST /api/v1/sessions/binary` (0 ms mở kết nối thêm).
   - **Phụ:** `esp_sntp` khi kết nối Wi-Fi ở `ACTIVE_UI`, hoặc lệnh MQTT `cmd` (`{"cmd": "set_time", "utc": ...}`) từ Flutter App, hoặc lệnh USB Serial khi calibration với Garmin.
2. **Tầng 2 — Giảm trôi RC nội + Bù trôi 2 đầu (Two-Point Drift Rescaling):**
   - Trong `sdkconfig.defaults`: bật `CONFIG_RTC_CLK_SRC_INT_8MD256=y` và `CONFIG_RTC_CLK_CAL_CYCLES=3072` (ổn định nhiệt hơn RC 136 kHz, chỉ tăng ~5 µA).
   - Trong `SLEEP_MONITORING`: cứ mỗi **15 phút** (ngay trong lúc CPU đang sẵn thức đọc FIFO bằng thạch anh 40 MHz), hiệu chuẩn lại hệ số RC theo nhiệt độ cổ tay thực tế:
     ```c
     uint32_t cal = rtc_clk_cal(RTC_CAL_RTC_MUX, 2048);
     if (cal != 0) esp_clk_slowclk_cal_set(cal);
     ```
   - Khi `SYNC_BATCH`: gửi kèm HTTP header **`X-Device-Now-UTC`** (giá trị `time(NULL)` ngay lúc gửi, trước khi cập nhật `server_utc`). Backend tính độ trôi $\Delta_{\text{drift}} = T_{\text{server}} - T_{\text{dev}}$ và **nội suy tuyến tính lại toàn bộ `epoch_ts`** → sai số đối chiếu với Garmin Forerunner 165 giảm xuống **< 1–2 giây/đêm**.
3. **Tầng 3 — Dự phòng Offline (Cold-Boot chưa kịp có Wi-Fi):**
   - Nếu `time(NULL) < 1700000000` lúc bấm `TIB_START`: vẫn cho phép ghi phiên ngủ bình thường bằng thời gian tương đối từ lúc boot, đồng thời dựng bit **`KX_HDR_FLAG_TIME_UNSYNCED` (bit 0 của `header_flags`, byte `[29]` trong `kx_session_header_t`)**.
   - Sáng hôm sau khi `SYNC_BATCH`, Backend nhận `X-Device-Now-UTC`, tính $\text{offset} = T_{\text{server}} - T_{\text{dev}}$ và dịch ngược toàn bộ `tib_start_ts`, `tib_end_ts`, `epoch_ts` về giờ UTC chuẩn. (Nếu thiết bị mất nguồn trước khi kịp sync, neo lại theo `t_wake,CSD` trên Flutter App).

---

## 6. Cấu trúc Thư mục Firmware 4 Tầng (`firmware/`)

Thiết kế phụ thuộc 1 chiều (tầng trên gọi tầng dưới, tầng 3 viết bằng **C thuần không phụ thuộc ESP-IDF** để chạy unit test trên PC bằng `gcc`):

```text
firmware/
├── main/
│   ├── main.c                     # Điều hướng giữa CONFIG_KX_BRINGUP_MODE và App chính
│   └── Kconfig.projbuild          # CONFIG_KX_BRINGUP_MODE, CONFIG_KX_MOCK_MODE,
│                                  # CONFIG_KX_PM_LIGHT_SLEEP, CONFIG_KX_ENABLE_A3_ML
├── partitions.csv                 # NVS, phy_init, factory (4MB), littlefs (4MB+)
├── sdkconfig.defaults             # esp32s3, 16MB Flash, 8MB Octal PSRAM, INT_8MD256, Tickless Idle
└── components/
    ├── kx_board/                  # [Tầng 1 - HAL] board_pins.h, I2C0/I2C1/SPI2, board_tp_reset(), board_battery_read_mv()
    ├── kx_drivers/                # [Tầng 2 - Drivers] lis2dw12, max30102, tmp117, st7789, cst816t, buzzer_hotkey
    ├── kx_mock_source/            # [Tầng 2 - Mock] Phát dữ liệu PhysioNet/DREAMT cùng interface với sensor thật
    ├── kx_protocol/               # [Tầng 3 - Pure C] kx_session_header_t, kx_epoch_record_t, kx_alert_packet_t, CRC-16
    ├── kx_dsp/                    # [Tầng 3 - Pure C] Lọc ACC/PPG, ENMO/MAD/Z-angle, IBI/RMSSD, SpO2, SQI
    ├── kx_sleep_algo/             # [Tầng 3 - Pure C] (Phase 2 - A3) LightGBM/RF C inference + TST/SOL/WASO/SE
    ├── kx_sys_fsm/                # [Tầng 4 - App] Active FSM, esp_event, PM Lock, kx_time (3 tầng timestamp)
    ├── kx_pipeline/               # [Tầng 4 - App] sensor_acq_task, dsp_epoch_task
    ├── kx_storage_sync/           # [Tầng 4 - App] LittleFS .kxb, Crash Recovery, Wi-Fi Fast-Reconnect, HTTP/MQTT
    ├── kx_ui/                     # [Tầng 4 - App] ui_task + LVGL (Watchface, Sleep confirm, Peek 15%, SOS)
    └── kx_bringup/                # [Tầng 4 - Bring-up] CLI test từng khối theo hardware/bringup_checklist.md
```

### Lưu ý vận hành & Debug đặc thù
- **USB Serial/JTAG vs Light Sleep:** Mạch chỉ có Native USB (`GPIO19/20`), không có UART0 ngoài. Khi bật Light Sleep cổng USB-JTAG có thể ngắt kết nối; do đó sử dụng cờ `CONFIG_KX_PM_LIGHT_SLEEP=n` khi debug log trên bàn và bật `=y` khi đo Power Profiling / chạy pin xuyên đêm.
- **I2C0 Bus Recovery:** Nếu `sensor_acq_task` gặp lỗi NACK/timeout trên `I2C_NUM_0` (ví dụ sự cố pull-up 1.8V của module MAX30102), tự động reset bus + đánh dấu `KX_FLAG_HR_VALID = 0` thay vì treo watchdog reset đồng hồ.

---

## 7. Tài liệu & Dự án Tham khảo

1. **Espressif Systems**, *ESP-IDF Programming Guide (ESP32-S3): Power Management, Sleep Modes, System Time & Event Loop Library (`esp_event`)*.
2. **Samek, M.** (2008). *Practical UML Statecharts in C/C++: Event-Driven Programming for Embedded Systems* (2nd ed.). Newnes / Elsevier (Active Object, Run-to-Completion, FreeACT / QP).
3. **InfiniTime Project** — Open-source PineTime smartwatch firmware (`FreeRTOS + LVGL + Tickless Idle`, `github.com/InfiniTimeOrg/InfiniTime`).
4. **ZSWatch Project** — Open-source Zephyr RTOS smartwatch firmware (`LVGL + ZBUS Pub/Sub`, `github.com/ZSWatch/ZSWatch`).
5. **Watchy Project** — Open-source ESP32 E-Ink smartwatch firmware (`github.com/sqfmi/Watchy`).
6. **MDPI Sensors / PMC (2026)**, *"An ESP32-S3 Multimodal Wearable Sensor Platform with Embedded XGBoost for Focal-to-Bilateral Tonic–Clonic Seizure Detection and IoT Alerting"*.
7. **Walch, O., Huang, Y., Forger, D., & Goldstein, C.** (2019). *Sleep stage prediction with raw acceleration and photoplethysmography heart rate data derived from a consumer wearable device*. *SLEEP*, 42(12).
