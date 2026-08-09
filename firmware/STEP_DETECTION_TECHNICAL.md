/**
 * ╔════════════════════════════════════════════════════════════════════════╗
 * ║    BMI160 Step Detection - Technical Deep Dive & Tuning Guide         ║
 * ╚════════════════════════════════════════════════════════════════════════╝
 *
 * File: STEP_DETECTION_TECHNICAL.md
 * 
 * Nội dung:
 * 1. Nguyên lý hoạt động của BMI160 step detection
 * 2. Cấu hình & tối ưu hóa
 * 3. Xử lý sự cố
 * 4. Chỉ số hiệu suất
 *
 */

## 1. NGUYÊN LÝ HOẠT ĐỘNG

### 1.1 Cảm biến BMI160

BMI160 là một **IMU (Inertial Measurement Unit)** 6-DOF:
- **3-axis Accelerometer** (gia tốc kế): đo gia tốc tuyến tính
- **3-axis Gyroscope** (con quay hồi chuyển): đo vận tốc góc

```
┌─────────────────────────────┐
│     BMI160 IMU Sensor       │
├─────────────────────────────┤
│ Accel:  ±2g, 4g, 8g, 16g   │  (selectable)
│ Gyro:   ±125, 250, 500, 1000│ (selectable)
│ ODR:    100 Hz (default)    │  (Output Data Rate)
│ I2C:    0x68 or 0x69        │
└─────────────────────────────┘
```

### 1.2 Cơ chế phát hiện bước (Step Detection Mechanism)

BMI160 có **bộ vi xử lý riêng (MCU)** bên trong để phát hiện bước:

```
┌──────────────────────────────────────────────────┐
│  Accelerometer Data (3 axes) @ 100 Hz            │
└───────────┬──────────────────────────────────────┘
            │
            ↓
┌──────────────────────────────────────────────────┐
│  Built-in Step Detector Algorithm (BMI160 MCU)  │
│  • Phân tích pattern chuyển động                 │
│  • So sánh với mẫu bước chuẩn                    │
│  • Tích lũy từng "bước hoàn chỉnh"              │
└───────────┬──────────────────────────────────────┘
            │
            ↓
┌──────────────────────────────────────────────────┐
│  Step Counter (16-bit register)                  │
│  Địa chỉ: 0x78-0x79                             │
│  Phạm vi: 0 - 65535 bước                         │
└──────────────────────────────────────────────────┘
```

### 1.3 Pattern Nhận dạng Bước

BMI160 sử dụng **thuật toán tuần tự (sequence detection)**:

```
Bước chân điển hình (Gait Cycle - 1 giây):

Gia tốc (Z-axis) vs Thời gian:
│
│  ╱╲      ╱╲      ╱╲      ╱╲
│ ╱  ╲    ╱  ╲    ╱  ╲    ╱  ╲
│╱    ╲  ╱    ╲  ╱    ╲  ╱    ╲
└─────────────────────────────── Time

Các giai đoạn:
1. Stance phase: chân tiếp đất (tăng gia tốc)
2. Swing phase: chân nâng lên (giảm gia tốc)
3. Impact: chân tiếp đất lại (đỉnh gia tốc)

BMI160 phát hiện pattern này → increment step counter
```

## 2. CẤU HÌNH & TỐI ƯU HÓA

### 2.1 Chế độ phát hiện bước

BMI160 cung cấp 4 chế độ:

```c
enum bmi160_step_detect_mode {
    BMI160_STEP_DETECT_NORMAL,      // Mặc định - cân bằng
    BMI160_STEP_DETECT_SENSITIVE,   // Nhạy cảm - nhận bước nhẹ
    BMI160_STEP_DETECT_ROBUST,      // Chắc chắn - giảm sai báo
    BMI160_STEP_DETECT_DYNAMIC,     // Động - thích nghi theo hoạt động
};
```

**Khuyến nghị:**
| Trường hợp | Chế độ | Ghi chú |
|-----------|-------|--------|
| Bình thường | NORMAL | Hầu hết các hoạt động |
| Bước chậm | SENSITIVE | Yoga, đi bộ chậm |
| Chạy bộ | ROBUST | Chạy nhanh, nhảy |
| Thay đổi liên tục | DYNAMIC | Đa số hoạt động thực tế |

### 2.2 Cấu hình Gia tốc Kế

Cài đặt khuyến nghị cho phát hiện bước:

```c
// Trong bmi160_step_service.c:

gs_bmi160_dev.accel_cfg.power = BMI160_ACCEL_NORMAL_MODE;  // Chế độ bình thường
gs_bmi160_dev.accel_cfg.odr = BMI160_ACCEL_ODR_100HZ;      // 100 lần/giây
gs_bmi160_dev.accel_cfg.bw = BMI160_ACCEL_BW_NORMAL_MODE;  // Bandwidth bình thường
gs_bmi160_dev.accel_cfg.range = BMI160_ACCEL_RANGE_2G;     // Phạm vi ±2g (đủ cho bước chân)

/* Giải thích:
 * ODR 100 Hz: Đủ để capture bước chân (tần số bước ≈ 1-3 Hz, cần ít nhất 2x)
 * Range ±2g:  Đủ cho bước chân bình thường (tên đó không vượt quá 1g)
 * 
 * ⚠️ Tăng ODR → tiêu thụ điện nhiều hơn
 * ⚠️ Giảm range → độ nhạy cao nhưng dễ bão hòa khi có shock
 */
```

### 2.3 Các tham số Step Detection

```c
// Các hằng số cấu hình (trong BMI160 datasheet)

#define BMI160_STEP_COUNTER_MODE             0x08   // Enable step counter
#define BMI160_STEP_DETECT_THRESHOLD_NORMAL  0x00
#define BMI160_STEP_DETECT_THRESHOLD_SENS    0x01
#define BMI160_STEP_DETECT_THRESHOLD_ROBUST  0x02
#define BMI160_STEP_DETECT_THRESHOLD_USER    0x03   // Custom

/* Ngưỡng thời gian bước tối thiểu (STEPTIME_MIN):
 * Tránh phát hiện bước khi người dùng lắc tay hoặc chuyển động bất thường
 * 
 * Range: 0x00 - 0x0F (0-1023 ms)
 * Mặc định: 0x00 (0 ms)
 * 
 * Khuyến nghị: 0x01 hoặc 0x02 (20-40 ms tối thiểu giữa các bước)
 */
```

## 3. XỬ LÝ DỮ LIỆU BƯỚC CHÂN

### 3.1 Đọc giá trị bước chân

```c
uint16_t step_count = 0;
int8_t ret = bmi160_read_step_counter(&step_count, &dev);

/* 
 * Giá trị trả về:
 * - 0-65535: số bước (được tích lũy từ khi khởi động hoặc reset)
 * - Tự động roll-over: sau 65535 → quay lại 0
 */
```

### 3.2 Tính toán bước chân trong một khoảng thời gian

```c
// Cách 1: Sử dụng delta
static uint16_t last_step_count = 0;

uint16_t current_step_count = 0;
bmi160_read_step_counter(&current_step_count, &dev);

uint16_t new_steps = current_step_count - last_step_count;

// Xử lý roll-over (nếu vượt quá 65535)
if (current_step_count < last_step_count) {
    new_steps = (65535 - last_step_count) + current_step_count;
}

last_step_count = current_step_count;

// Cách 2: Lưu trữ tổng tích lũy (từng ngày hoặc session)
static uint32_t total_steps_today = 0;
total_steps_today += new_steps;
```

### 3.3 Reset bộ đếm

```c
// BMI160 không có hàm reset trực tiếp
// Giải pháp: Ghi 0 vào register bộ đếm (0x78-0x79)

uint8_t reset_val[2] = {0x00, 0x00};
int8_t ret = bmi160_set_regs(BMI160_INT_STEP_CNT_0_ADDR, reset_val, 2, &dev);

if (ret != BMI160_OK) {
    ESP_LOGE(TAG, "Reset failed!");
}
```

## 4. TIÊU THỤ ĐIỆN NĂNG

### 4.1 Công suất tiêu thụ

| Chế độ | Tiêu thụ | Ghi chú |
|-------|---------|--------|
| Sleep | 5 µA | Không hoạt động |
| Accel Normal + Step | 600 µA | Chế độ khuyến nghị |
| Accel Normal + Gyro | 3.8 mA | Nếu sử dụng cả hai |
| Accel + Gyro + Step | 4.4 mA | Toàn năng lực |

**Tính toán thời lâu pin:**
```
Ví dụ: Dung lượng pin 200 mAh, tiêu thụ 600 µA
Thời lâu ≈ 200 mAh / 0.6 mA ≈ 333 giờ ≈ 14 ngày
```

### 4.2 Tiết kiệm điện

- Sử dụng ODR thấp hơn nếu có thể (50 Hz thay vì 100 Hz)
- Chỉ bật accelerometer, tắt gyroscope nếu không cần
- Sử dụng chế độ ROBUST thay vì SENSITIVE

## 5. KIỂM CHỨNG & KIỂM ĐỊNH

### 5.1 Sai số phát hiện

**Công thức độ chính xác:**
```
Accuracy = (Detected Steps / Actual Steps) × 100%

Tiêu chuẩn:
- Bước bình thường: 95-98% chính xác
- Bước chậm: 90-95% chính xác
- Chạy bộ: 95-97% chính xác
```

**Nguyên nhân sai số:**
1. Lắc tay hoặc chuyển động bất thường → báo lạ dương
2. Bước quá nhẹ → báo lạ âm
3. Chuyển động liên tục (chạy/nhảy) → khó phân biệt từng bước

### 5.2 Hiệu chuẩn cảm biến

```c
// Procedure:
1. Để thiết bị im lặch 10 giây → auto-calibration
2. Đi bộ 100 bước chậm, kiểm tra độ chính xác
3. Nếu sai > 5%, điều chỉnh threshold trong code

// Ví dụ điều chỉnh:
// Nếu báo ít: chuyển sang SENSITIVE mode
// Nếu báo nhiều: chuyển sang ROBUST mode
```

## 6. TÍCH HỢPPYTHON/DASHBOARD (tuỳ chọn)

Nếu cần gửi dữ liệu bước chân lên server:

```c
// Ví dụ gửi qua MQTT:
#include "mqtt_client.h"

void publish_step_data(uint32_t steps)
{
    char payload[64];
    snprintf(payload, sizeof(payload), "{\"steps\": %u}", steps);
    
    esp_mqtt_client_publish(client, "wearable/steps", payload, 0, 1);
}
```

## 7. FAQ & TROUBLESHOOTING

### Q1: BMI160 không phát hiện bước
**A:** 
- Kiểm tra I2C communication
- Xác nhận step counter được bật: `bmi160_set_step_counter(1, &dev)`
- Thử chế độ SENSITIVE
- Kiểm tra accelerometer working (đọc raw data)

### Q2: Phát hiện quá nhiều bước lạ
**A:**
- Sử dụng chế độ ROBUST thay vì SENSITIVE
- Tăng STEPTIME_MIN threshold
- Xác nhận cảm biến không bị rung lắc từ thiết bị khác

### Q3: Pin cảm biến được tiêu thụ nhanh
**A:**
- Giảm ODR từ 100 Hz xuống 50 Hz
- Tắt gyroscope nếu không cần
- Sử dụng chế độ LOW_POWER

### Q4: Khác biệt lớn so với đồng hồ thông minh khác
**A:**
- BMI160 chỉ đếm bước vật lý (không tính bước "ảo")
- So sánh trực tiếp trên cùng thiết bị, lúc cùng lúc
- Một số thiết bị áp dụng thuật toán xử lý hậu kỳ (smoothing)

---

## Tài liệu Tham Khảo

- **BMI160 Datasheet**: https://www.bosch-sensortec.com/bst/products/inertiacombos/bmi160
- **BMI160 Embedded Application Notes**: https://github.com/boschsensortec/BMI160_driver
- **ESP-IDF I2C Documentation**: https://docs.espressif.com/projects/esp-idf/

---

**Lưu ý**: Tài liệu này được tạo cho dự án WearableMonitorDevice
Ngày cập nhật: 2026-06-29
