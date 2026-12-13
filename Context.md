# PROJECT CONTEXT: KxWatch — Đồng hồ thông minh theo dõi sức khỏe & Phân tích giấc ngủ

> **Mục đích tài liệu:** Cung cấp bức tranh toàn cảnh về kiến trúc phần cứng, hiện trạng triển khai và mục tiêu phần mềm của đồ án **KxWatch** để phối hợp phát triển code (Firmware ESP-IDF, Thuật toán nhúng C/C++, Script phân tích Python) cùng trợ lý lập trình AI (Antigravity).

---

## 1. Tổng quan & Mục tiêu đồ án
**KxWatch** là thiết bị đeo tay (smartwatch) tự thiết kế hoàn chỉnh từ phần cứng PCB, vỏ cơ khí 3D đến firmware nhúng và thuật toán phân tích giấc ngủ.

**Mục tiêu cốt lõi:**
1. **Thu thập tín hiệu sinh học liên tục:** Nhịp tim (HR), nồng độ oxy trong máu ($\text{SpO}_2$), chuyển động/gia tốc 3 trục (IMU) và nhiệt độ da.
2. **Phân tích giấc ngủ trên thiết bị (Edge/Embedded):** Phân loại trạng thái Sleep/Wake theo từng epoch 30 giây và tính toán các chỉ số chất lượng giấc ngủ:
   - **TST** (Total Sleep Time)
   - **SOL** (Sleep Onset Latency)
   - **WASO** (Wake After Sleep Onset)
   - **SE** (Sleep Efficiency)
3. **Lưu trữ xuyên đêm & Đồng bộ:** Ghi log liên tục 8–10 tiếng vào bộ nhớ Flash không mất dữ liệu, hỗ trợ xuất dữ liệu lên PC/App để vẽ biểu đồ **Hypnogram** và đối chứng.
4. **Đánh giá thực nghiệm:** So sánh độ chính xác với thiết bị tham chiếu (MAE, RMSE, Bland-Altman, Accuracy, F1-score, Cohen's Kappa).

---

## 2. Kiến trúc Phần cứng (Hardware Architecture)
Hệ thống sử dụng thiết kế **tách 2 bo mạch** kết nối qua cáp **FPC 10-pin (pitch 0.5 mm)** nhằm tối ưu không gian vỏ 3 mảnh in 3D và giảm nhiễu:

### A. Mainboard (PCB 4 lớp)
- **MCU:** `ESP32-S3-WROOM-1`
- **Quản lý nguồn:** IC Buck-Boost `TPS63070` (ổn định rail `3.3V`), mạch sạc pin cho pin **LiPo 500 mAh**, mạch đọc điện áp pin qua ADC.
- **Hiển thị & Tương tác:**
  - Màn hình TFT `ST7789` (giao tiếp SPI) + điều khiển đèn nền (Backlight).
  - Cảm ứng điện dung `CST816T` (giao tiếp I2C + chân ngắt INT).
  - Buzzer cảnh báo + Nút bấm vật lý (Hotkey).

### B. Sensorboard (PCB 2 lớp — tiếp xúc cổ tay)
- **PPG (HR/$\text{SpO}_2$):** `MAX30102` / `MAX30105` (I2C + INT).
- **Gia tốc kế (IMU):** `LIS2DW12` (I2C + INT).
- **Nhiệt độ da:** `TMP117` (I2C, đặt tối ưu tiếp xúc da).

---

## 3. Hiện trạng dự án (Current Status)
- **Đã hoàn thành:** Thiết kế Schematic, Layout PCB (Mainboard 4 lớp, Sensorboard 2 lớp) và đã đặt gia công mạch. Đã có mô hình thuật toán giấc ngủ offline (đánh giá trên các tập dữ liệu **PhysioNet Sleep-Accel**, **DREAMT 2.2.0**, **MESA**).
- **Giai đoạn hiện tại:** **Đang chờ PCB gia công về.**
- **Chiến lược hiện tại:** Đẩy mạnh hoàn thiện 100% khung Firmware ESP-IDF, bộ Firmware Bring-up, port thuật toán sang C/C++ nhúng và bộ script phân tích Python trước khi nhận mạch.

---

## 4. Kiến trúc Phần mềm & Yêu cầu Coding (Dành cho Antigravity)
- **Framework:** `ESP-IDF v5.4.3` (C/C++), sử dụng `FreeRTOS`, target **`esp32s3` (`ESP32-S3-WROOM-1-N16R8`)**.
- **Kiến trúc Firmware đã chốt (Chi tiết tại [`docs/05_firmware_architecture.md`](docs/05_firmware_architecture.md)):** **Kiến trúc Lai "Dual-Plane" (Event-Driven Active FSM + FreeRTOS Producer–Consumer Pipeline)** với 4 tầng phụ thuộc 1 chiều:
  1. **Tách biệt phần cứng (`kx_board/board_pins.h`):** Toàn bộ định nghĩa GPIO, I2C0/I2C1, SPI2, ADC pin (`BATADC_EN` + delay 10 ms), cực tính đảo `TP_RESET_ASSERT` (`GPIO47`) tập trung tại lớp HAL.
  2. **Single-Owner Bus & 5 FreeRTOS Tasks không nghẽn (Tickless-Safe):**
     - `sensor_acq_task` (Core 0, Prio 7): Sở hữu độc quyền `I2C_NUM_0` (hoặc `kx_mock_source`), nhận `xTaskNotifyFromISR` từ `ACC_INT1`/`PPG_INT`/`TEMP_ALERT`, đọc FIFO đẩy batch vào Queue.
     - `sys_fsm_task` (Core 0, Prio 6): Active FSM trung tâm (`ACTIVE_UI`, `SLEEP_MONITORING`, `SYNC_BATCH`, `ALERT_SOS`, `OFF_WRIST_DEEP_SLEEP`), quản lý tập trung `esp_pm_lock`, `BUZZER` (+2s blanking), `BAT_ADC`, `kx_time` và bus sự kiện `esp_event_loop`.
     - `dsp_epoch_task` (Core 0, Prio 5): Lọc PPG/ACC, trích xuất vector đặc trưng 30s (`kx_epoch_record_t`, 32B + CRC-16), chừa hook nâng cấp A3 on-device ML.
     - `storage_sync_task` (Core 0, Prio 4): Đệm 8 epochs (256B) ghi `LittleFS` (`.kxb` + Crash Recovery), đồng bộ Wi-Fi Fast-Reconnect HTTP Binary + MQTT QoS 1.
     - `ui_task` (Core 1, Prio 3): Sở hữu độc quyền `SPI2` (`ST7789`) + `I2C_NUM_1` (`CST816T`) + LVGL; khi vào `SLEEP_MONITORING` **dừng timer LVGL và block vô hạn (`portMAX_DELAY`)** để Automatic Light Sleep hoạt động.
  3. **Timestamp 3 tầng không cần RTC ngoài / thạch anh 32 kHz:** Dùng `CONFIG_RTC_CLK_SRC_INT_8MD256=y` + hiệu chuẩn `rtc_clk_cal()` mỗi 15 phút; dùng `esp_timer_get_time()` cắt nhịp 30s và `time(NULL)` gắn nhãn UTC (cấm `settimeofday()` giữa phiên ngủ); gửi `X-Device-Now-UTC` để Backend khử trôi tuyến tính hoặc bù offset nếu `KX_HDR_FLAG_TIME_UNSYNCED=1`, và cập nhật lại giờ từ `"server_utc"` trong JSON ACK.
  4. **Hỗ trợ chế độ giả lập (`CONFIG_KX_MOCK_MODE`):** Cho phép biên dịch với dữ liệu PPG/IMU mẫu (từ PhysioNet/DREAMT) để test toàn bộ pipeline trên kit dev ESP32-S3 khi chưa có bo cảm biến thật.
  5. **Tầng 3 thuần C (`kx_protocol`, `kx_dsp`, `kx_sleep_algo`):** Không phụ thuộc ESP-IDF để chạy unit test trực tiếp trên PC bằng `gcc`.

---

## 5. Danh sách công việc cần phối hợp code ngay lúc này
1. Tạo cấu trúc dự án ESP-IDF 4 tầng theo [`docs/05_firmware_architecture.md`](docs/05_firmware_architecture.md) (`kx_board`, `kx_drivers`, `kx_mock_source`, `kx_protocol`, `kx_dsp`, `kx_sleep_algo`, `kx_sys_fsm`, `kx_pipeline`, `kx_storage_sync`, `kx_ui`, `kx_bringup`).
2. Viết **Firmware Bring-up** (`CONFIG_KX_BRINGUP_MODE`) độc lập qua USB Serial/JTAG (I2C0/I2C1 scanner, test màu ST7789, test tọa độ CST816T với reset đảo `GPIO47`, test Buzzer, đọc ADC pin qua `BATADC_EN`).
3. Xây dựng khung **Dual-Plane FreeRTOS (5 Tasks + `esp_event` + `kx_time`)** kèm `CONFIG_KX_MOCK_MODE` chạy trên kit ESP32-S3-N16R8.
4. Port module trích xuất đặc trưng 30s (`kx_dsp`) và phân loại Sleep/Wake + tính chỉ số (**TST, SOL, WASO, SE**) sang C chuẩn tối ưu bộ nhớ cho ESP32-S3.
5. Hoàn thiện script Python / Backend decoder đọc file `.kxb` (hỗ trợ bù trôi `X-Device-Now-UTC` & `KX_HDR_FLAG_TIME_UNSYNCED`), vẽ **Hypnogram** và tính các chỉ số đánh giá (**MAE, RMSE, Bland-Altman, Cohen's Kappa**).