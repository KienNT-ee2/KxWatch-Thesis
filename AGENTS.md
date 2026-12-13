---
description: Ngữ cảnh kiến trúc đã chốt và quy tắc bắt buộc khi phát triển dự án KxWatch (ESP32-S3 Firmware, Protocol, ML & Backend)
---

# KxWatch — Project Rules & Frozen Architecture Context

> Tệp này được tự động nạp ở mọi đoạn chat mới để đảm bảo tính nhất quán tuyệt đối về kiến trúc phần cứng, firmware, giao thức và thuật toán. Khi cần chi tiết sâu, đọc các tài liệu gốc tại `docs/` và `hardware/`.

## 1. Bản đồ Tài liệu Đặc tả (Single Source of Truth)
- **Kiến trúc hệ thống & Power Budget:** `docs/01_architecture_and_power_budget.md`
- **Giao thức nhị phân `.kxb` (32B) & Sync:** `docs/02_binary_protocol.md`
- **Pipeline ML/DL Sleep/Wake (30s epoch):** `docs/03_ml_sleep_wake_spec.md`
- **Sleep Health Engine (RU-SATED, CSD, PSQI):** `docs/04_sleep_scoring_and_validation_spec.md`
- **Kiến trúc Firmware Lai "Dual-Plane" & Timestamp 3 tầng:** `docs/05_firmware_architecture.md`
- **Pinout Schematic & Hardware Gotchas:** `hardware/PINOUT_AND_ROADMAP.md`
- **Checklist Bring-up PCB:** `hardware/bringup_checklist.md`

---

## 2. Phần cứng Mục tiêu & Ràng buộc Bắt buộc (`gerber-kxwatch_Y2`)
- **MCU:** `ESP32-S3-WROOM-1-N16R8` (16 MB Quad Flash, 8 MB Octal PSRAM) — **ESP-IDF v5.4.3** (`FreeRTOS`).
  - **CẤM cấu hình `GPIO35, 36, 37`** (dành riêng cho Octal PSRAM).
  - **Console/Flash:** Chỉ có **Native USB-C (`GPIO19/20`, USB Serial/JTAG)**; không có UART0 ngoài.
- **Bus `I2C_NUM_0` (`GPIO4=SDA`, `GPIO5=SCL`):** Dùng chung 3 cảm biến qua cáp FPC 10-pin:
  - `LIS2DW12` (`0x19`, 25 Hz LP Mode 2, FIFO watermark 25 → `GPIO7 ACC_INT1` [RTC GPIO])
  - `MAX30102` (`0x57`, 50 Hz Red+IR, FIFO watermark 25 → `GPIO6 PPG_INT` [RTC GPIO])
  - `TMP117` (`0x48`, One-Shot 1/30s → `GPIO15 TEMP_ALERT` [RTC GPIO])
- **Hiển thị & Cảm ứng:** `SPI2` cho `ST7789` (`SCLK=12, MOSI=11, CS=10, DC=9, RST=14, BL_PWM=48`); `I2C_NUM_1` (`GPIO17=SDA, GPIO18=SCL, TP_INT=8`) cho `CST816T` (`0x15`).
- **Hardware Gotchas TUYỆT ĐỐI KHÔNG QUÊN:**
  1. **`TP_RESET_ASSERT (GPIO47)` ĐẢO LOGIC:** qua NMOS `J8` → `1` = Reset, `0` = Run (`1` 10 ms → `0` 50 ms mới init I2C1).
  2. **`BTN_HOTKEY (GPIO39)` KHÔNG PHẢI RTC GPIO:** Wake được Light Sleep (`gpio_wakeup_enable`), **KHÔNG** wake được Deep Sleep (`EXT0/EXT1` chỉ hỗ trợ `GPIO0–GPIO21` → trong `OFF_WRIST_DEEP_SLEEP` bắt buộc dùng `GPIO7 ACC_INT1` Wake-on-Motion).
  3. **Đo Pin (`GPIO1=BAT_ADC`, `GPIO2=BATADC_EN`):** Kéo `GPIO2 = 1` → chờ ≥ 10 ms → đọc trung bình `GPIO1` (`ADC_ATTEN_DB_0` hoặc `2_5`, $V_{\text{Bat}} = V_{\text{ADC}} \times 5.7$) → kéo `GPIO2 = 0` để triệt dòng rò.
  4. **Không có RTC ngoài & không có thạch anh 32.768 kHz ngoài** (vì `GPIO15` dùng cho `TEMP_ALERT`).
  5. **Mã nguồn cũ `firmware/main/main.c` (Đồ án 2)** là cho ESP32 thường + GC9A01 + BMI160; mọi code mới phải viết theo kiến trúc ESP32-S3 bên dưới.

---

## 3. Kiến trúc Firmware Đã Chốt: Kiến trúc Lai "Dual-Plane" (4 Tầng, 5 Tasks)

### 3.1. Nguyên tắc bất biến
1. **Single-Owner Hardware Bus (Zero-Mutex chéo task):**
   - `I2C_NUM_0` → chỉ `sensor_acq_task` truy cập (kèm cơ chế I2C Bus Recovery nếu NACK/timeout).
   - `SPI2` + `I2C_NUM_1` → chỉ `ui_task` truy cập.
   - `LittleFS` + `Wi-Fi/HTTP/MQTT` → chỉ `storage_sync_task` truy cập.
   - `esp_pm_lock`, `BUZZER (GPIO38)`, `BAT_ADC`, `kx_time` → chỉ `sys_fsm_task` quản lý.
2. **Tickless-Safe Sleeping (Mục tiêu < 8–10 mA, thực tế ~3–4.5 mA trong `SLEEP_MONITORING`):**
   - Không polling `vTaskDelay(10ms)` khi ngủ. Khi vào `SLEEP_MONITORING`, `ui_task` phải tắt `BL_PWM`, gửi `ST7789 SLPIN (0x10)`, ngủ `CST816T` + tắt `TP_INT`, **dừng LVGL timer và block `portMAX_DELAY`**.
   - Dùng `CONFIG_KX_PM_LIGHT_SLEEP` để tắt Light Sleep khi đang debug log qua USB-JTAG và bật khi đo pin/chạy thật.
3. **Chống nhiễu chéo & Cách ly nhiệt:**
   - Khi kích Buzzer, đặt atomic `g_buzzer_blank_until_us = esp_timer_get_time() + 2000000LL` (cộng thời gian kêu); `dsp_epoch_task` bỏ qua mẫu PPG/ACC trong cửa sổ này và bật `KX_FLAG_BUZZER_ACTIVE`.
   - `TMP117` kích One-Shot ở giây 28, đọc ở giây 29 của mỗi epoch — luôn trước khi ghi Flash / bật LCD / bật Wi-Fi.

### 3.2. Bảng phân bổ 5 FreeRTOS Tasks
- `sensor_acq_task` (**Core 0, Prio 7**, 4 KB): Nhận `xTaskNotifyFromISR` từ `GPIO6/7/15`, đọc burst FIFO `LIS2DW12`/`MAX30102`/`TMP117` (hoặc `kx_mock_source` khi `CONFIG_KX_MOCK_MODE=1`) → đẩy `kx_sensor_batch_t` qua Queue.
- `sys_fsm_task` (**Core 0, Prio 6**, 4 KB): Active FSM 5 trạng thái (`ACTIVE_UI`, `SLEEP_MONITORING`, `SYNC_BATCH`, `ALERT_SOS`, `OFF_WRIST_DEEP_SLEEP`), phát/nhận `esp_event_loop`, quản lý `esp_pm_lock`, Hotkey, Buzzer, Pin, `kx_time`.
- `dsp_epoch_task` (**Core 0, Prio 5**, 6–8 KB): Lọc PPG/ACC, tính đặc trưng 30s → đóng gói `kx_epoch_record_t` (32B + CRC-16), chừa hook nâng cấp Phase 2 (A3 on-device ML).
- `storage_sync_task` (**Core 0, Prio 4**, 6 KB): Đệm 8 epochs (256B = 4 phút) → append `/littlefs/sess_<id>.kxb` (có Boot Crash Recovery), Wi-Fi Fast-Reconnect (`RTC_DATA_ATTR` BSSID/channel) → `POST /api/v1/sessions/binary` & MQTT QoS 1.
- `ui_task` (**Core 1, Prio 3**, 8 KB): LVGL + ST7789 + CST816T; hỗ trợ Peek 5s (độ sáng 15%) khi bấm ngắn Hotkey trong lúc ngủ.

### 3.3. Cấu trúc 4 tầng Component (`firmware/components/`)
- **Tầng 1 (HAL):** `kx_board/` (`board_pins.h`, `board_tp_reset()`, `board_battery_read_mv()`)
- **Tầng 2 (Drivers & Mock):** `kx_drivers/`, `kx_mock_source/`
- **Tầng 3 (Pure C — KHÔNG phụ thuộc ESP-IDF, unit-test được trên PC bằng `gcc`):** `kx_protocol/`, `kx_dsp/`, `kx_sleep_algo/`
- **Tầng 4 (Application & Bring-up):** `kx_sys_fsm/`, `kx_pipeline/`, `kx_storage_sync/`, `kx_ui/`, `kx_bringup/`

---

## 4. Quy tắc Timestamp 3 Tầng (RTC nội ESP32-S3, không RTC ngoài)
1. **Tách 2 đồng hồ:**
   - `esp_timer_get_time()` (monotonic µs): dùng cắt nhịp đúng **30.000.000 µs** mỗi epoch, tính IBI (ms), debounce nút, cửa sổ Buzzer +2s, Peek 5s.
   - `time(NULL)` (Unix UTC): dùng gắn `session_id`, `tib_start_ts`, `tib_end_ts`, `epoch_ts = session_start_wall_s + epoch_idx * 30U`. **CẤM gọi `settimeofday()` giữa phiên `SLEEP_MONITORING`.**
2. **Giảm trôi RC nội & Bù trôi 2 đầu:**
   - Cấu hình `CONFIG_RTC_CLK_SRC_INT_8MD256=y` + `CONFIG_RTC_CLK_CAL_CYCLES=3072`.
   - Hiệu chuẩn định kỳ mỗi **15 phút** trong `SLEEP_MONITORING` lúc CPU đang thức đọc FIFO: `rtc_clk_cal(RTC_CAL_RTC_MUX, 2048)` → `esp_clk_slowclk_cal_set(cal)`.
   - Khi `SYNC_BATCH`: gửi kèm HTTP header **`X-Device-Now-UTC`** (`time(NULL)` lúc gửi) để Backend khử trôi tuyến tính toàn phiên; cập nhật lại giờ thiết bị từ `"server_utc"` trong JSON ACK (không cần mở UDP SNTP riêng).
3. **Offline Fallback:** Nếu `time(NULL) < 1700000000` lúc `TIB_START`, vẫn ghi phiên bình thường bằng thời gian tương đối và bật cờ **`KX_HDR_FLAG_TIME_UNSYNCED`** (bit 0 của `header_flags`, byte `[29]` trong `kx_session_header_t`) để Backend dịch ngược offset khi sync.
