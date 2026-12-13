# KxWatch — Bảng Pinout Phần cứng & Lộ trình Triển khai Firmware

> **Nguồn đối chiếu trực tiếp từ Schematic:**
> - Mainboard: [`KxWatch-mainboard.pdf`](../KxWatch-mainboard.pdf) (`Sheet1`, `POWER`, `MCU`, `Display`, `Sensors`, `ALERT`, BOM)
> - Sensorboard: [`KxWatch-Sensors-ver3.pdf`](../KxWatch-Sensors-ver3.pdf) (`Sensors`, `2.Alert`)

---

## 1. Tóm tắt Kiến trúc Phần cứng thực tế (từ Schematic)

| Khối | Linh kiện chính trên Schematic | Thông số kỹ thuật quan trọng cho Firmware |
| :--- | :--- | :--- |
| **MCU** | `X1`: **ESP32-S3-WROOM-1-N16R8** | **16 MB Flash (Quad)** + **8 MB PSRAM (Octal)** → `GPIO35, 36, 37` dành riêng cho PSRAM (đã để NC). |
| **Sạc Pin** | `U1`: **TP4056-42-ESOP8** + `J1` (`B2B-XH`) | `R1 (PROG) = 6.2 kΩ 1%` → $I_{\text{chg}} \approx 193.5\text{ mA}$ (~0.39C cho pin 500 mAh). `CHRG`/`STDBY` không nối MCU; `TEMP` nối GND qua `R3 = 0Ω`. |
| **Chuyển nguồn (Power-Path)** | `Q1`: **AO3401A** (P-MOS) + `D1`: **SS14** | Tự động cấp `VSYS` từ `VBUS_USB` khi cắm sạc và chuyển sang `VBat` khi rút cáp. |
| **Nguồn 3.3V Buck-Boost** | `U2`: **TPS63070RNMR** + `L1 = 1.5 µH` | `R4 = 470 kΩ`, `R9 = 150 kΩ` → $V_{\text{OUT}} = 0.8 \times (1 + 470/150) \approx 3.31\text{ V}$. `PS/SYNC` nối GND (`R8 = 0Ω`, `R5 = DNP`) → chế độ **Auto PFM/PWM** tiết kiệm điện. Bật/tắt bằng công tắc trượt `S1 (SS12D07VG4)` điều khiển `EN`. |
| **Đo Pin (Switched ADC)** | `J6` (**AO3400**) + `Q5` (**AO3401A**) + `R32/R33` | Chia áp `47 kΩ / 10 kΩ` + tụ lọc `C20 = 100 nF`, chỉ đóng mạch khi `BATADC_EN = HIGH` để triệt tiêu dòng rò khi ngủ. |
| **Màn hình & Cảm ứng** | `J3` (**FPC 18-pin**): **ST7789** (SPI) + **CST816T** (I2C) | Đèn nền cực âm `LCD_LEDK` lái qua NMOS `J7 (AO3400)` + `R28 = 22 Ω`. Chân Reset cảm ứng `TP_RST` đi qua NMOS đảo `J8 (AO3400)`. |
| **Cảm biến PPG** | `U1` (`Component_1`, module 8-pin **MAX30102/105**) | Nối trên I2C Bus 0 (`SENS_SDA/SCL`), ngắt `PPG_INT`. Cấp nguồn trực tiếp từ `3V3_SENS`. |
| **Gia tốc kế (IMU)** | `U2`: **LIS2DW12TR** | `CS = 3V3_SENS` (I2C mode), `SDO/SA0 = 3V3_SENS` → địa chỉ I2C **`0x19`**. Dùng ngắt `INT1` (`ACC_INT1`). |
| **Nhiệt độ da** | `U3`: **TMP117AIDRVT** | `ADD0 = GND` → địa chỉ I2C **`0x48`**. Chân `ALERT` có pull-up `R5 = 10 kΩ` lên `3V3_SENS`. |
| **Cảnh báo & Phím cứng** | Mainboard: `S4` (`HOTKEY`), `J5` (`J_IN`)<br>Sensorboard: `J3` → `FB1` + `Q1 (AO3400)` + `D1 (SS14)` → `J2` | Nút `HOTKEY` có lọc RC cứng (`R35=10k`, `C23=0.1µF`, `R36=100Ω`). Mạch lái Buzzer nằm trên **Sensorboard**, nhận `VDD33` + `BUZZER` từ Mainboard `J5` qua dây 2-pin vào `J3`. |
| **USB-C (Nạp & Debug)** | `J2`: **USB4105GFA** + `U3`: **USBLC6-2SC6** (ESD) | Native USB (`GPIO19/20`, trở nối tiếp `R18/R19 = 22 Ω`, `CC1/CC2 = 5.1 kΩ`). **Không có UART0 rời** ra header. |

---

## 2. Bảng Ánh xạ Chân GPIO (`X1: ESP32-S3-WROOM-1-N16R8`)

### 2.1. Bus I2C #0 — Cụm Cảm biến (`I2C_NUM_0`, qua FPC 10-pin `J4 ↔ J1`)

| GPIO | Chân `X1` | Tên Net | Chức năng | Mức tích cực / Ghi chú phần cứng |
| :---: | :---: | :--- | :--- | :--- |
| **GPIO4** | 4 | `SENS_SDA` | I2C0 Data (`MAX30102`, `LIS2DW12`, `TMP117`) | ⚠️ `R2 = 4.7k` trên Sensorboard đang **DNP** (xem mục 4.2) |
| **GPIO5** | 5 | `SENS_SCL` | I2C0 Clock (`MAX30102`, `LIS2DW12`, `TMP117`) | ⚠️ `R1 = 4.7k` trên Sensorboard đang **DNP** (xem mục 4.2) |
| **GPIO6** | 6 | `PPG_INT` | Ngắt FIFO / Data Ready từ `MAX30102` (`U1.5`) | Open-drain, **Active LOW** (RTC GPIO). `R3 = 10k` đang **DNP** |
| **GPIO7** | 7 | `ACC_INT1` | Ngắt FIFO Watermark / Motion từ `LIS2DW12` (`U2.12`) | **RTC GPIO** (dùng đánh thức Light & Deep Sleep) |
| **GPIO15** | 8 | `TEMP_ALERT` | Ngắt Data Ready / Alert từ `TMP117` (`U3.3`) | Open-drain, **Active LOW**, pull-up ngoài `R5 = 10k` (RTC GPIO) |
| **GPIO16** | 9 | `PPG_LED_EN` | Chân dự phòng (tới `J4.10`) | **NC trên Sensorboard ver3** (`J1.10` đánh dấu X). Để input/không dùng |

### 2.2. Bus SPI Màn hình (`SPI2_HOST`) & Bus I2C #1 Cảm ứng (`I2C_NUM_1`, qua FPC 18-pin `J3`)

| GPIO | Chân `X1` | Tên Net | Chức năng | Mức tích cực / Ghi chú phần cứng |
| :---: | :---: | :--- | :--- | :--- |
| **GPIO12** | 20 | `LCD_SCLK` | SPI2 Clock cho `ST7789` (`J3.9`) | `FSPICLK` (hỗ trợ tốc độ cao tới 40–80 MHz) |
| **GPIO11** | 19 | `LCD_MOSI` | SPI2 MOSI cho `ST7789` (`J3.10`) | `FSPID` (chế độ ghi 1 chiều, `MISO = -1`) |
| **GPIO10** | 18 | `LCD_CS` | SPI2 Chip Select cho `ST7789` (`J3.8`) | **Active LOW**, pull-up ngoài `R20 = 10k` |
| **GPIO9** | 17 | `LCD_DC` | Data/Command cho `ST7789` (`J3.7`) | `0` = Command, `1` = Data |
| **GPIO14** | 22 | `LCD_RST_N` | Reset phần cứng cho `ST7789` (`J3.11`) | **Active LOW**, pull-up ngoài `R25 = 10k` |
| **GPIO48** | 25 | `BL_PWM` | Điều khiển đèn nền (`J7` AO3400 → `R28=22Ω` → `LCD_LEDK`) | **Active HIGH** (LEDC PWM; pull-down `R29 = 100k`, `R26 = 100Ω`) |
| **GPIO17** | 10 | `TP_SDA` | I2C1 Data cho cảm ứng `CST816T` (`J3.14`) | Pull-up ngoài `R22 = 4.7k` lên `TP_VDD` |
| **GPIO18** | 11 | `TP_SCL` | I2C1 Clock cho cảm ứng `CST816T` (`J3.13`) | Pull-up ngoài `R21 = 4.7k` lên `TP_VDD` |
| **GPIO8** | 12 | `TP_INT` | Ngắt chạm từ `CST816T` (`J3.16`) | **Active LOW**, pull-up ngoài `R24 = 10k` (RTC GPIO) |
| **GPIO47** | 24 | `TP_RESET_ASSERT` | Reset cảm ứng qua NMOS đảo `J8 (AO3400)` → `TP_RST` | ⚠️ **ĐẢO LOGIC — Active HIGH để Reset!** (`1` = Reset, `0` = Run) |

### 2.3. Đo Pin, Tương tác người dùng, Cảnh báo & Hệ thống

| GPIO | Chân `X1` | Tên Net | Chức năng | Mức tích cực / Ghi chú phần cứng |
| :---: | :---: | :--- | :--- | :--- |
| **GPIO1** | 39 | `BAT_ADC` | Đo điện áp pin (`ADC1_CH0`) | Tỉ lệ chia áp `10k / (47k + 10k) = 0.17544`, tụ lọc `C20 = 100 nF` |
| **GPIO2** | 38 | `BATADC_EN` | Đóng/ngắt mạch chia áp đo pin (`J6` → `Q5`) | **Active HIGH** (`1` = cho phép đo, chờ ≥ 5–10 ms rồi đọc ADC, xong kéo `0`) |
| **GPIO38** | 31 | `BUZZER` | Điều khiển Buzzer (`J5.2` → `J3.2` → `Q1` AO3400) | **Active HIGH** (LEDC PWM hoặc ON/OFF; pull-down `R6 = 100k` trên Sensorboard) |
| **GPIO39** | 32 | `BTN_HOTKEY` | Nút bấm vật lý `S4 (HOTKEY)` (Sleep Toggle / SOS) | **Active LOW**, pull-up `R35 = 10k`, lọc dội `C23 = 0.1µF` + `R36 = 100Ω`. ⚠️ Không phải RTC GPIO |
| **GPIO19** | 13 | `USB_D-` | Native USB-C D- (`R19 = 22Ω` → `U3` → `J2`) | USB Serial/JTAG (nạp firmware & log) |
| **GPIO20** | 14 | `USB_D+` | Native USB-C D+ (`R18 = 22Ω` → `U3` → `J2`) | USB Serial/JTAG (nạp firmware & log) |
| **GPIO0** | 27 | `MCU_BOOT` | Nút `S2 (SW_BOOT)` vào chế độ Download | **Active LOW**, pull-up `R16 = 10k`, `C13 = 0.1µF` (Strapping pin) |
| **EN** | 3 | `MCU_EN` | Nút `S3 (SW_EN)` Reset MCU | **Active LOW**, pull-up `R15 = 10k`, `C14 = 0.1µF` + `C15 = 1µF` |

### 2.4. Các chân Không dùng (NC) & Chân Dành riêng (Reserved)

| GPIO | Chân `X1` | Trạng thái | Ghi chú |
| :---: | :---: | :--- | :--- |
| **GPIO35, 36, 37** | 28, 29, 30 | **RESERVED (Octal PSRAM)** | Tuyệt đối không cấu hình làm GPIO trên module `N16R8` |
| **GPIO43 (`TXD0`), GPIO44 (`RXD0`)** | 37, 36 | NC | Không đưa ra pad/header trên PCB |
| **GPIO3, 13, 21, 40, 41, 42, 45, 46** | 15, 21, 23, 33–35, 26, 16 | NC | Dự phòng (lưu ý `GPIO3, 45, 46` là Strapping pins) |

---

## 3. Sơ đồ Kết nối Liên bo & Bản đồ Địa chỉ I2C

### 3.1. Cáp FPC 10-pin Cảm biến (`Mainboard J4: 5034801000` ↔ `Sensorboard J1`)

| Chân | Mainboard `J4` | Sensorboard `J1` | GPIO ESP32-S3 | Ghi chú |
| :---: | :--- | :--- | :---: | :--- |
| **1** | `3V3_SENS_IN` (`VDD33`) | `3V3_SENS_IN` → `R4 (0Ω)` → `3V3_SENS` | — | Nguồn 3.3V cho cả 3 cảm biến |
| **2** | `GND` | `GND` | — | Mass chống nhiễu |
| **3** | `SENS_SDA` | `SENS_SDA` | `GPIO4` | Dữ liệu I2C0 |
| **4** | `GND` | `GND` | — | Kẹp giữa SDA và SCL chống nhiễu chéo |
| **5** | `SENS_SCL` | `SENS_SCL` | `GPIO5` | Xung nhịp I2C0 |
| **6** | `GND` | `GND` | — | Mass chống nhiễu |
| **7** | `PPG_INT` | `PPG_INT` (`U1.5`) | `GPIO6` | Ngắt MAX30102 |
| **8** | `ACC_INT1` | `ACC_INT1` (`U2.12`) | `GPIO7` | Ngắt LIS2DW12 |
| **9** | `TEMP_ALERT` | `TEMP_ALERT` (`U3.3`) | `GPIO15` | Ngắt TMP117 |
| **10** | `PPG_LED_EN` | **NC (`X`)** | `GPIO16` | Không kết nối trên Sensorboard ver3 |
| **P1, P2** | `GND` | `GND` | — | Vỏ giữ cơ khí / Shield |

### 3.2. Kết nối Buzzer (`Mainboard J5` ↔ `Sensorboard J3` → `J2`)

| Chân | Mainboard `J5 (J_IN)` | Sensorboard `J3 (J_IN)` | Tác dụng trên Sensorboard |
| :---: | :--- | :--- | :--- |
| **1** | `VDD33` (`3V3_BUZ`) | `VDD33` → `FB1 (600Ω@100MHz)` → `C7 (22µF) + C8 (100nF)` → `J2.1` | Cấp nguồn dương có lọc nhiễu hạt ferit cho Buzzer |
| **2** | `BUZZER` (`GPIO38`) | `R6 (100k)` + `R7 (100Ω)` → Gate `Q1 (AO3400)` → Drain `J2.2` (+ `D1 SS14` dập xung) | Điều khiển đóng/ngắt cực âm Buzzer |

### 3.3. Bản đồ Địa chỉ I2C 7-bit (đã chốt theo Strapping phần cứng)

| Bus I2C | Thiết bị | Chân Strapping trên Schematic | Địa chỉ 7-bit | Thanh ghi kiểm tra (Bring-up) |
| :--- | :--- | :--- | :---: | :--- |
| **I2C0** (`GPIO4/5`) | **LIS2DW12TR** (`U2`) | `CS = 3V3`, `SDO/SA0 = 3V3` | **`0x19`** | `WHO_AM_I (0x0F)` == **`0x44`** |
| **I2C0** (`GPIO4/5`) | **TMP117AIDRVT** (`U3`) | `ADD0 = GND` | **`0x48`** | `DEVICE_ID (0x0F)` == **`0x0117`** |
| **I2C0** (`GPIO4/5`) | **MAX30102/105** (`U1`) | Cố định | **`0x57`** | `PART_ID (0xFF)` == **`0x15`** |
| **I2C1** (`GPIO17/18`) | **CST816T** (`J3`) | Cố định | **`0x15`** | `ChipID (0xA7)` == **`0xB4`/`0xB5`/`0xB6`** (đọc sau khi chạm hoặc sau Reset) |

---

## 4. Các Lưu ý Kỹ thuật Quan trọng (Hardware Gotchas cần xử lý trong Firmware & Bring-up)

1. **Đảo logic chân Reset cảm ứng `TP_RESET_ASSERT` (`GPIO47`):**
   - Mạch dùng NMOS `J8 (AO3400)` kéo `TP_RST` xuống GND khi `GPIO47 = HIGH`, và kéo lên `TP_VDD` qua `R23 = 10k` khi `GPIO47 = LOW`.
   - **Hệ quả:** `GPIO47 = 1` → **Giữ CST816T trong trạng thái Reset**; `GPIO47 = 0` → **CST816T hoạt động**. Nếu dùng driver mặc định active-low mà không đổi cực tính (`rst_level = 1`), cảm ứng sẽ bị khóa Reset vĩnh viễn và không thấy trên I2C1.
   - Quy trình Reset chuẩn: `GPIO47 = 1` (chờ 10 ms) → `GPIO47 = 0` (chờ 50 ms) → mới quét/khởi tạo I2C1.

2. **Điện trở Pull-up `R1`, `R2`, `R3` trên Sensorboard ver3 đang để `DNP`:**
   - Trên Mainboard không có pull-up cho `SENS_SDA`/`SENS_SCL`/`PPG_INT`, và trên Sensorboard `R1 (4.7k)`, `R2 (4.7k)`, `R3 (10k)` đang đánh dấu `DNP` (giả định mượn pull-up có sẵn trên module `U1` MAX30102).
   - **Cần kiểm tra khi nhận mạch:**
     - Nếu chưa hàn module `U1` mà test riêng `LIS2DW12` + `TMP117`: bus I2C0 sẽ **không có pull-up ngoài** (tạm bật pull-up nội ESP32-S3 chỉ ổn ở 100 kHz, nên hàn sẵn `R1, R2 = 4.7k` và `R3 = 10k` nếu module không có).
     - Nhiều module MAX30102 bán sẵn kéo pull-up I2C lên **1.8V** thay vì **3.3V** (do LDO 1.8V trên module). Với ngưỡng $V_{IH}$ của ESP32-S3 (0.75 × 3.3V ≈ 2.47V), pull-up 1.8V có thể gây lỗi NACK/treo bus! Cần đo điện áp nghỉ trên `SENS_SDA`/`SENS_SCL` bằng đồng hồ vạn năng ngay ở bước Bring-up; nếu chỉ thấy ~1.8V thì gỡ pull-up trên module PPG và hàn `R1, R2 = 4.7k` lên `3V3_SENS`.

3. **Công thức & Thời gian ổn định khi đọc Pin (`GPIO1` & `GPIO2`):**
   - Tỉ số chia áp: $V_{\text{ADC}} = V_{\text{Bat}} \times \frac{10}{47 + 10} \approx 0.17544 \times V_{\text{Bat}}$.
   - Dải điện áp vào `GPIO1`: từ **0.526 V** ($V_{\text{Bat}} = 3.0\text{ V}$) đến **0.737 V** ($V_{\text{Bat}} = 4.2\text{ V}$).
   - **Cấu hình ADC tối ưu:** Dùng `ADC_ATTEN_DB_0` (dải đo ~0–950 mV) hoặc `ADC_ATTEN_DB_2_5` (~0–1250 mV) kết hợp `esp_adc_cal` / `adc_cali_create_scheme_curve_fitting` để đạt độ phân giải cao nhất.
   - **Thời gian trễ RC:** $R_{\text{eq}} = 47\text{k} \parallel 10\text{k} \approx 8.25\text{ k}\Omega$, $C_{20} = 100\text{ nF} \Rightarrow \tau \approx 0.825\text{ ms}$. Trình tự đọc đúng: `GPIO2 = 1` → `vTaskDelay(pdMS_TO_TICKS(10))` → đọc trung bình 8–16 mẫu `GPIO1` → `GPIO2 = 0` → tính $V_{\text{Bat}} = V_{\text{ADC}} \times 5.7$.

4. **Nạp Firmware & Console Log bắt buộc qua Native USB-C (`GPIO19/20`):**
   - `TXD0/RXD0` không kéo ra chân ngoài. Cần thiết lập trong `sdkconfig.defaults`:
     - `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`
     - `CONFIG_ESP_CONSOLE_SECONDARY_NONE=y`
   - Nếu firmware bị crash hoặc vào Sleep khiến USB mất kết nối, giữ `S2 (SW_BOOT)` + bấm `S3 (SW_EN)` để ép vào ROM Download Mode.

5. **Giới hạn RTC GPIO cho nút `BTN_HOTKEY` (`GPIO39`) khi vào Deep Sleep:**
   - Trên ESP32-S3, chỉ **`GPIO0–GPIO21`** là RTC GPIO hỗ trợ `EXT0/EXT1` đánh thức từ **Deep Sleep**. `GPIO39` **không** thuộc nhóm này.
   - **Giải pháp Firmware:**
     - Ở trạng thái `SLEEP_MONITORING` (**Light Sleep**): `GPIO39` đánh thức bình thường bằng `gpio_wakeup_enable()`.
     - Ở trạng thái `OFF_WRIST_DEEP_SLEEP` (**Deep Sleep**): Dùng `GPIO7 (ACC_INT1)` cấu hình **Wake-up on Motion (LIS2DW12)** (và/hoặc `GPIO8 TP_INT`) làm nguồn đánh thức `EXT1` khi người dùng cầm/đeo lại đồng hồ.

6. **Kiểm tra cáp FPC 10-pin & dây Buzzer trước khi cấp điện:**
   - Chân `1..10` trên `Mainboard J4` và `Sensorboard J1` đánh số trùng khớp 1–1; cần chọn đúng loại cáp FPC (cùng mặt tiếp xúc Type A hay đảo mặt Type D tùy chiều gắn socket trên 2 bo) và đo thông mạch `3V3_SENS_IN` ↔ `3V3_SENS`, `GND` ↔ `GND` trước khi cấp nguồn.
   - Khi nối dây 2-pin `Mainboard J5` ↔ `Sensorboard J3`, kiểm tra đúng cực tính Pin 1 (`VDD33`) và Pin 2 (`BUZZER`) để tránh chập `VDD33` xuống chân `GPIO38`.

7. **Khác biệt lớn so với Firmware Đồ án 2 hiện tại trong `firmware/`:**
   - Mã nguồn hiện có trong `firmware/main/main.c` đang dùng cho **ESP32 thường** + màn hình **GC9A01** + cảm biến **BMI160** (chân SPI `18/23/19/5`, I2C `21/22`).
   - Toàn bộ phần cứng KxWatch mới chuyển sang **ESP32-S3-N16R8** + **ST7789** + **CST816T** + **LIS2DW12** + **TMP117** + **MAX30102**, do đó cần xây dựng lớp trừu tượng phần cứng (`kx_board`) và bộ driver mới sạch sẽ ngay từ đầu.

---

## 5. Hướng Triển khai Tiếp theo (Kế hoạch Hành động Chi tiết)

Trong thời gian chờ PCB gia công về, chiến lược là hoàn thiện **100% khung Firmware ESP-IDF cho ESP32-S3**, **Firmware Bring-up**, **chế độ Mock/Replay** và **bộ thuật toán/script kiểm chứng** để ngay khi có mạch là nạp chạy được luôn:

### Giai đoạn 1 — Chuẩn hóa Cấu hình Bo mạch & Dự án ESP-IDF (`esp32s3`)
- [ ] Tạo component `firmware/components/kx_board/` chứa **`board_pins.h`** (định nghĩa duy nhất toàn bộ GPIO, I2C addr, SPI config, tỉ lệ chia áp ADC, cực tính đảo `TP_RESET_ASSERT`) và hàm khởi tạo bus `kx_board_init()`.
- [ ] Cập nhật cấu hình build ESP-IDF cho target **`esp32s3`**:
  - `sdkconfig.defaults`: Flash 16 MB, Octal PSRAM 8 MB, USB Serial/JTAG console, bảng phân vùng `partitions.csv` (có phân vùng **LittleFS** ≥ 4 MB để lưu log `.kxb` xuyên đêm).
  - Thêm cờ Kconfig **`CONFIG_KX_MOCK_MODE`** để biên dịch chế độ giả lập trên kit dev ESP32-S3 khi chưa có bo cảm biến thật.

### Giai đoạn 2 — Xây dựng Firmware Bring-up Độc lập (`bringup_app` hoặc chế độ `CONFIG_KX_BRINGUP_MODE`)
Viết chương trình kiểm tra tương tác qua Serial Console (USB-JTAG) bám sát từng bước trong [`hardware/bringup_checklist.md`](bringup_checklist.md):
1. **Test Power & ADC Pin:** Bật `GPIO2 (BATADC_EN)` → đợi 10 ms → đọc `GPIO1 (BAT_ADC)` → in $V_{\text{ADC}}$, $V_{\text{Bat}}$ và % pin → tắt `GPIO2`.
2. **I2C Scanner (2 Bus riêng biệt):**
   - Quét **I2C0 (`GPIO4/5`)** ở 100 kHz & 400 kHz → xác minh `LIS2DW12 (0x19, WHO_AM_I=0x44)`, `TMP117 (0x48, ID=0x0117)`, `MAX30102 (0x57, PART_ID=0x15)`.
   - Thực hiện chuỗi Reset đảo cực tính `GPIO47` → quét **I2C1 (`GPIO17/18`)** → xác minh `CST816T (0x15)`.
3. **Test Màn hình ST7789 + Đèn nền:** Quét màu R/G/B/W, kiểm tra hướng xoay (portrait/landscape), ramp LEDC PWM `GPIO48` từ 0% → 100%.
4. **Test Cảm ứng CST816T:** Bắt ngắt `GPIO8 (TP_INT)`, in tọa độ `(x, y)` và cử chỉ chạm.
5. **Test Cảm biến Raw + Ngắt:** Đọc gia tốc 3 trục `LIS2DW12` (kiểm tra $\|a\| \approx 1.0\text{ g}$), nhiệt độ `TMP117` (°C), sóng PPG Red/IR `MAX30102`, đếm xung ngắt `GPIO6/7/15`.
6. **Test Buzzer & Hotkey:** Bắt nhấn ngắn / giữ 2s / giữ 5s trên `GPIO39`; phát âm thanh PWM (2.7 kHz / 4 kHz) trên `GPIO38` để kiểm tra độ gợn nguồn & nhiễu cảm biến.

### Giai đoạn 3 — Kiến trúc Firmware Lai "Dual-Plane" 4 Tầng (`components/`)
Triển khai bám sát đặc tả kiến trúc đã chốt tại [`docs/05_firmware_architecture.md`](../docs/05_firmware_architecture.md):
- **Tầng 1 (HAL):** `kx_board/` (`board_pins.h`, khởi tạo `I2C0`/`I2C1`/`SPI2`, `board_tp_reset()` đảo cực tính `GPIO47`, `board_battery_read_mv()` đóng/ngắt `GPIO2`).
- **Tầng 2 (Drivers & Mock):**
  - `kx_drivers/`: `lis2dw12` (25 Hz LP + FIFO 32 + Motion Wake-up), `max30102` (50 Hz FIFO + `SHDN`), `tmp117` (One-Shot 1/30s), `st7789` + `cst816t`, `buzzer_hotkey`.
  - `kx_mock_source/`: Phát dữ liệu PhysioNet/DREAMT cùng interface với cảm biến thật khi bật `CONFIG_KX_MOCK_MODE`.
- **Tầng 3 (Pure C — không phụ thuộc ESP-IDF, unit-test trên PC bằng `gcc`):**
  - `kx_protocol/` (32B header/epoch + `KX_HDR_FLAG_TIME_UNSYNCED` + CRC-16), `kx_dsp/` (lọc + trích xuất đặc trưng 30s), `kx_sleep_algo/` (Phase 2 A3 ML + TST/SOL/WASO/SE).
- **Tầng 4 (Application Services — 5 FreeRTOS Tasks, Single-Owner Bus):**
  - `kx_sys_fsm/`: `sys_fsm_task` (Core 0, Prio 6) quản lý Active FSM 5 trạng thái, `esp_event_loop`, `esp_pm_lock`, `BUZZER` (+2s blanking) và `kx_time` (chiến lược Timestamp 3 tầng với `INT_8MD256` + `rtc_clk_cal()` mỗi 15 phút).
  - `kx_pipeline/`: `sensor_acq_task` (Core 0, Prio 7 — Single-Owner `I2C_NUM_0`) → `dsp_epoch_task` (Core 0, Prio 5).
  - `kx_storage_sync/`: `storage_sync_task` (Core 0, Prio 4 — đệm 8 epochs vào LittleFS `.kxb`, Crash Recovery, Wi-Fi Fast-Reconnect HTTP Binary + `X-Device-Now-UTC` + MQTT QoS 1).
  - `kx_ui/`: `ui_task` (Core 1, Prio 3 — Single-Owner `SPI2`/`I2C1`, LVGL; dừng timer và block `portMAX_DELAY` khi vào `SLEEP_MONITORING`).
  - `kx_bringup/`: Menu kiểm thử tương tác qua USB-JTAG theo [`hardware/bringup_checklist.md`](bringup_checklist.md).

### Giai đoạn 4 — Port Thuật toán Nhúng & Bộ Script Kiểm chứng Python
- [ ] Xây dựng component `kx_sleep_algo/` bằng C chuẩn (không phụ thuộc ESP-IDF để chạy unit test ngay trên PC bằng `gcc` và chạy trên ESP32-S3):
  - Phân loại Sleep/Wake theo epoch 30s (kèm hậu xử lý làm mượt chuỗi thời gian).
  - Tính các chỉ số chất lượng giấc ngủ: **TST, SOL, WASO, SE**.
- [ ] Hỗ trợ **Mock/Replay Mode** nạp trực tiếp đoạn dữ liệu thật từ **PhysioNet Sleep-Accel / DREAMT 2.2.0** để xác minh khớp kết quả giữa bản C trên ESP32-S3 và bản Python trong `sleep_engine/` / `ml/`.
- [ ] Hoàn thiện script Python đọc file log `.kxb` xuất từ KxWatch, vẽ biểu đồ **Hypnogram** và xuất bảng chỉ số đối chứng (**MAE, RMSE, Bland-Altman, Accuracy, F1-score, Cohen's Kappa**).
