# Hardware Bring-up & Verification Checklist — `gerber-kxwatch_Y2`

Quy trình kiểm tra an toàn từng bước khi nhận 5 bo PCB (`mainBoard` 4 lớp ~37 mm + `KxWatch-Sensors` 2 lớp ~30 mm) từ JLCPCB. **Tuyệt đối không cấp pin trực tiếp trước khi hoàn tất Bước 1 & Bước 2.**

> **Ghi chú:** Khi đưa file Schematic PDF / BOM của `gerber-kxwatch_Y2` vào [`hardware/schematics/`](schematics/), bảng này sẽ được cập nhật chính xác từng chân GPIO, địa chỉ I2C và giá trị linh kiện (R/C pull-up, LED current).

---

## Bước 1 — Kiểm tra ngoại quan & Nguội (Không cấp điện)

- [ ] Soi kính lúp kiểm tra chân hàn cầu chì, cầu nối chì (solder bridge) trên các IC chân mịn: **ESP32-S3**, **TPS63070**, **MAX30102**, **LIS2DW12**, **TMP117**, connector **FPC 10-pin**.
- [ ] Đo thông mạch (chế độ diode/ohm) giữa các đường nguồn chính và `GND` trên `mainBoard` (chưa cắm cáp FPC):
  - `VBAT` ↔ `GND` (không ngắn mạch, > vài kΩ)
  - `3V3` ↔ `GND` (không ngắn mạch)
  - `1V8` (nếu có cho MAX30102) ↔ `GND`
- [ ] Đo thông mạch tương tự trên bo `KxWatch-Sensors` (chưa cắm cáp FPC).
- [ ] Cắm cáp **FPC 10-pin**, đo lại tổng trở `3V3 ↔ GND` và kiểm tra thông mạch từng chân tín hiệu (`SDA`, `SCL`, `INT_ACC`, `INT_PPG`, nguồn, `GND`) giữa 2 bo — xác nhận **không bị đảo ngược chân FPC (pin 1 ↔ pin 10)**.

---

## Bước 2 — Kiểm tra khối nguồn `TPS63070` (Nguồn DC giới hạn dòng)

- [ ] Dùng nguồn DC phòng lab đặt **3.8 V, giới hạn dòng 100 mA** (chưa lắp pin Li-Po!).
- [ ] Cấp vào ngõ `VBAT` của `mainBoard` (chưa lắp bo cảm biến):
  - Kiểm tra dòng không tải không tăng vọt bất thường.
  - Đo điện áp ngõ ra `TPS63070`: đạt **3.30 V ± 2%** (3.23 V – 3.37 V).
- [ ] Quét điện áp đầu vào từ **4.2 V xuống 3.0 V** để xác nhận chế độ **Buck-Boost** của `TPS63070` giữ ổn định 3.3 V ngay cả khi pin Li-Po gần cạn.
- [ ] Kiểm tra mạch sạc pin (USB 5V vào → kiểm tra dòng sạc và điện áp ngắt đầy ~4.20 V).

---

## Bước 3 — Bring-up `ESP32-S3` & Giao diện nạp/debug

- [ ] Kết nối USB-C / UART vào máy tính, kiểm tra máy tính nhận cổng COM/USB-JTAG của ESP32-S3.
- [ ] Nạp firmware mẫu `hello_world` (ESP-IDF v5.4.3), xác nhận log boot sạch, không bị brownout reset.
- [ ] Kiểm tra dung lượng Flash & PSRAM thực tế qua `idf.py monitor`.

---

## Bước 4 — Quét Bus I2C & Kiểm tra 3 Cảm biến (`KxWatch-Sensors`)

- [ ] Nạp firmware `i2c_scanner` (tốc độ 100 kHz trước, sau đó nâng lên 400 kHz):
  - [ ] Phát hiện **MAX30102** (địa chỉ chuẩn `0x57`) — đọc `PART_ID (0xFF) == 0x15`.
  - [ ] Phát hiện **LIS2DW12** (địa chỉ `0x18` hoặc `0x19`) — đọc `WHO_AM_I (0x0F) == 0x44`.
  - [ ] Phát hiện **TMP117** (địa chỉ `0x48`–`0x4B`) — đọc `DEVICE_ID (0x0F) == 0x0117`.
- [ ] Kiểm tra chân ngắt phần cứng (`INT1` của LIS2DW12, `INT` của MAX30102) có kích hoạt đúng ISR trên ESP32-S3 khi FIFO chạm ngưỡng watermark.
- [ ] Kiểm tra tín hiệu thô:
  - **LIS2DW12:** Để phẳng trên bàn → ‖a‖ ≈ 1.00 g ± 0.03 g.
  - **MAX30102:** Đặt ngón tay/cổ tay lên cảm biến → thấy dạng sóng mạch PPG rõ đỉnh tâm thu/tâm trương, không bị bão hòa ADC.
  - **TMP117:** Nhiệt độ phòng khớp nhiệt kế chuẩn trong khoảng ±0.2 °C; áp cổ tay tăng dần ổn định quanh 32–35 °C.

---

## Bước 5 — Màn hình cảm ứng `ST7789`, Nút `SOS/Sleep` & `Buzzer`

- [ ] Test hiển thị `ST7789` (màu RGB, góc xoay, chỉnh PWM đèn nền 0%–100%, kiểm tra dòng khi tắt màn hình Sleep In `0x10`).
- [ ] Test cảm ứng điện dung (tọa độ chạm khớp màn hình, xác nhận vào chế độ Sleep của IC cảm ứng khi bật Sleep Mode).
- [ ] Test phím cứng Hotkey: phân biệt bấm ngắn (< 0.8s), giữ 2s (`Sleep Toggle`), giữ ≥ 5s (`SOS`), và test đánh thức ESP32-S3 từ Light Sleep / Deep Sleep.
- [ ] Test `Buzzer`: kêu rõ, đúng tần số cộng hưởng.

---

## Bước 6 — Kiểm định Nhiễu chéo, Cách ly nhiệt & Năng lượng

- [ ] **Nhiễu Buzzer ↔ Nguồn & Cảm biến:** Dùng oscilloscope đo độ gợn đường `3V3` lúc Buzzer kêu; ghi log đồng thời `LIS2DW12` và `MAX30102` để xác định biên độ nhiễu và thời gian hồi phục (xác nhận ngưỡng khóa `buzzer_active + 2s`).
- [ ] **Cách ly nhiệt `TMP117`:** Chạy `ESP32-S3` liên tục ở chế độ `SLEEP_MONITORING` (30 phút) rồi bật `Wi-Fi TX` liên tục (5 phút) trong điều kiện nhiệt độ phòng cố định → ghi nhận độ trôi nhiệt độ trên `TMP117` (mục tiêu trôi nhiệt từ `mainBoard` < 0.3 °C trong Sleep Mode).
- [ ] **Đo dòng tiêu thụ thực tế (Power Profiling):** Ghi vào bảng thực nghiệm:
  - `ACTIVE_UI` (màn hình sáng 50%): `____` mA
  - `SLEEP_MONITORING` (Light Sleep + LIS2DW12 25Hz FIFO + MAX30102 50Hz + TMP117 One-Shot, màn hình tắt): `____` mA *(Mục tiêu < 8–10 mA)*
  - `SYNC_BATCH` (Wi-Fi truyền 35 KB Binary): `____` mA trong `____` giây
  - `OFF_WRIST_DEEP_SLEEP`: `____` µA *(Mục tiêu < 150 µA)*
- [ ] **Thử nghiệm xuyên đêm thực tế:** Sạc đầy pin ~500 mAh, chạy `SLEEP_MONITORING` liên tục ≥ 10 giờ, kiểm tra % pin còn lại và kiểm tra toàn vẹn file `.kxb` trong LittleFS (0 lỗi CRC16).
