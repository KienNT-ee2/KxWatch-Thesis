/**
 * ╔═══════════════════════════════════════════════════════════════════════╗
 * ║           HƯỚNG DẪN TÍCH HỢP BMI160 STEP DETECTION SERVICE          ║
 * ╚═══════════════════════════════════════════════════════════════════════╝
 *
 * File: INTEGRATION_GUIDE.md
 * Mô tả: Cách sử dụng bmi160_step_service trong dự án wearable của bạn
 *
 */

## 1. CẤU TRÚC CÔNG NGHỆ

Thành phần chính:
- **BMI160**: Cảm biến gia tốc kế 6-DOF (3-axis accelerometer + 3-axis gyro)
- **bmi160_step_service**: Service layer xử lý phát hiện bước chân
- **health_data_queue**: Event queue để gửi dữ liệu sức khỏe

Flow dữ liệu:
```
BMI160 (I2C)
    ↓
bmi160_step_service (khởi tạo, đọc step count định kỳ)
    ↓
health_data_queue (gửi HEALTH_EVENT_STEP_COUNT)
    ↓
main.c (nhận event, cập nhật UI)
```

## 2. CẤP NHẬT main.c

### 2.1 Thêm include headers

```c
#include "bmi160_step_service.h"
#include "i2c_master.h"  // ESP-IDF driver
```

### 2.2 Cấu hình I2C bus

```c
// ─── I2C Bus Configuration (BMI160 + MAX30102 dùng chung) ───
i2c_master_bus_config_t i2c_bus_cfg = {
    .clk_source = I2C_CLK_SRC_DEFAULT,
    .i2c_port = I2C_NUM_0,
    .scl_io_num = GPIO_NUM_22,        // SDA pin
    .sda_io_num = GPIO_NUM_21,        // SCL pin
    .glitch_ignore_cnt = 7,
    .flags.enable_internal_pullup = true,
};

i2c_master_bus_handle_t bus_handle = NULL;
esp_err_t ret = i2c_new_master_bus(&i2c_bus_cfg, &bus_handle);
if (ret != ESP_OK) {
    ESP_LOGE(TAG, "I2C bus creation failed!");
    return;
}
```

### 2.3 Khởi tạo BMI160 Step Service

```c
// ─── BMI160 Step Detection Service ───
i2c_master_dev_handle_t bmi160_dev_handle = NULL;
i2c_device_config_t dev_cfg = {
    .dev_addr_length = I2C_ADDR_BIT_LEN_7,
    .device_address = 0x68,  // BMI160 I2C address (0x68 hoặc 0x69)
    .scl_speed_hz = 400000,  // 400 kHz I2C speed
};

ret = i2c_master_bus_add_device(bus_handle, &dev_cfg, &bmi160_dev_handle);
if (ret != ESP_OK) {
    ESP_LOGE(TAG, "Failed to add BMI160 to I2C bus!");
    return;
}

bmi160_step_service_config_t step_cfg = {
    .i2c_bus = bmi160_dev_handle,
    .int_pin = GPIO_NUM_39,            // BMI160 interrupt pin (chọn theo sơ đồ chân)
    .i2c_addr = 0x68,                  // BMI160 I2C address
    .output_queue = g_health_data_queue
};

ret = bmi160_step_service_init(&step_cfg);
if (ret != ESP_OK) {
    ESP_LOGE(TAG, "BMI160 step service init failed!");
    return;
}

// Bắt đầu dịch vụ phát hiện bước
ret = bmi160_step_service_start();
if (ret != ESP_OK) {
    ESP_LOGE(TAG, "Failed to start step detection!");
    return;
}

ESP_LOGI(TAG, "Step detection service started successfully!");
```

### 2.4 Xử lý sự kiện step count trong event loop

```c
// ─── Event Processing Loop ───
health_event_t ev;

while (1) {
    if (xQueueReceive(g_health_data_queue, &ev, portMAX_DELAY) == pdTRUE) {
        if (ev.type == HEALTH_EVENT_VITALS) {
            // Xử lý dữ liệu nhịp tim & SpO2
            uint8_t current_hr = ev.data.vitals.heart_rate;
            uint8_t current_spo2 = ev.data.vitals.spo2;
            
            ESP_LOGI(TAG, "HR: %u BPM, SpO2: %u%%", current_hr, current_spo2);
            
        } else if (ev.type == HEALTH_EVENT_STEP_COUNT) {
            // Xử lý dữ liệu bước chân ✨ MỚI
            uint32_t total_steps = ev.data.step_count;
            
            ESP_LOGI(TAG, "Total steps: %u", total_steps);
            
            // Cập nhật UI (nếu sử dụng LVGL)
            // ui_update_step_count(total_steps);
            
        } else if (ev.type == HEALTH_EVENT_BLOOD_PRESSURE) {
            // Xử lý huyết áp
            uint16_t systolic = ev.data.blood_pressure.systolic;
            uint16_t diastolic = ev.data.blood_pressure.diastolic;
        }
    }
}
```

## 3. CẤU HÌNH BMI160

### 3.1 Thay đổi chân kết nối theo sơ đồ của bạn

Trong `bmi160_step_service.c`, cập nhật:
- I2C SDA pin (GPIO_NUM_21)
- I2C SCL pin (GPIO_NUM_22)
- Interrupt pin (GPIO_NUM_39)

### 3.2 Địa chỉ I2C

BMI160 có 2 địa chỉ I2C:
- **0x68** (nếu SDO kết nối GND)
- **0x69** (nếu SDO kết nối VCC)

Kiểm tra sơ đồ chân mạch của bạn để xác định.

## 4. CÁC HÀM CÓ SẴN

```c
// Khởi tạo dịch vụ
esp_err_t bmi160_step_service_init(const bmi160_step_service_config_t *config);

// Bắt đầu phát hiện bước
esp_err_t bmi160_step_service_start(void);

// Dừng phát hiện bước
esp_err_t bmi160_step_service_stop(void);

// Đọc bước chân hiện tại
esp_err_t bmi160_step_service_get_step_count(uint16_t *step_count);

// Reset bộ đếm bước
esp_err_t bmi160_step_service_reset_step_count(void);
```

## 5. PHÂN TÍCH DỮ LIỆU BẬC

### 5.1 Ngưỡng phát hiện

BMI160 có 3 chế độ phát hiện bước:
- **NORMAL**: Độ nhạy cân bằng
- **SENSITIVE**: Nhạy cảm hơn (dễ phát hiện bước nhưng có nhiều sai báo)
- **ROBUST**: Chắc chắn hơn (độ nhạy kém nhưng sai báo ít)

### 5.2 Tối ưu hóa độ chính xác

1. **Hiệu chuẩn**: Để thiết bị im lặng 10 giây trước khi sử dụng
2. **Vị trí**: Đeo trên cổ tay hoặc chân để phát hiện chính xác nhất
3. **Tối ưu ngưỡng**: Thử các chế độ khác nhau với hoạt động thường ngày

## 6. KHẮC PHỤC SỰ CỐ

### 6.1 "Failed to read step counter"
- Kiểm tra kết nối I2C
- Xác nhận địa chỉ I2C của BMI160 (0x68 hoặc 0x69)
- Kiểm tra điện áp cấp cho BMI160 (3.3V)

### 6.2 Không nhận được bước chân
- Kiểm tra GPIO interrupt pin
- Xác nhận chế độ nguồn của BMI160 (phải ở NORMAL MODE)
- Kiểm tra cấu hình interrupt trong `bmi160_step_service.c`

### 6.3 Số bước không chính xác
- Thay đổi chế độ phát hiện (NORMAL/SENSITIVE/ROBUST)
- Tăng khoảng thời gian đọc (STEP_READ_INTERVAL_MS)
- Hiệu chuẩn lại cảm biến

## 7. CHỈ SỐ HIỆU SUẤT

Theo Bosch Sensortec (nhà sản xuất BMI160):
- Độ chính xác: ±3% (trong điều kiện lý tưởng)
- Độ nhạy: Có thể phát hiện các bước chậm nhất từ 0.5 m/s
- Tiêu thụ điện năng: ~4 mA ở chế độ NORMAL

## 8. TÍCH HỢP NÂNG CAO

### 8.1 Tính toán lượng calo từ bước chân

```c
// Công thức gần đúng (cần cân nặng người dùng)
float calories_burned = (steps / 2000.0) * user_weight_kg * 1.0;
```

### 8.2 Mục tiêu hàng ngày

```c
#define DAILY_STEP_GOAL 10000

if (total_steps >= DAILY_STEP_GOAL) {
    // Hiển thị thông báo thành công
}
```

### 8.3 Thống kê bước chân

```c
// Lưu số bước theo giờ để phân tích đêm/ngày
hourly_steps[current_hour] += steps_delta;
```

---

**Lưu ý**: Sau khi cập nhật `main.c`, cần rebuild dự án để apply các thay đổi.
Sử dụng lệnh: `idf.py build` hoặc bấm Ctrl+Shift+B trong VS Code.

---

Tác giả: GitHub Copilot
Ngày: 2026-06-29
