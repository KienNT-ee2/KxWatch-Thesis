# BMI160 Step Detection Service - Hướng Dẫn Tích Hợp

## 1. CẤU TRÚC CÔNG NGHỆ

Thành phần chính:
- **BMI160**: Cảm biến gia tốc kế 6-DOF (3-axis accelerometer + 3-axis gyro)
- **bmi160_step_service**: Service layer xử lý phát hiện bước chân
- **health_data_queue**: Event queue để gửi dữ liệu sức khỏe (CHUNG với MAX30102)

**Flow dữ liệu:**
```
BMI160 (I2C)
    ↓
bmi160_step_service (khởi tạo, đọc step count định kỳ)
    ↓
health_data_queue (gửi HEALTH_EVENT_STEP_COUNT)
    ↓
main.c (nhận event, cập nhật UI)
```

## 2. CẤU HÌNH I2C BUS TỐI ƯU (CHỮ CÓ: TÍCH HỢP HOÀN TOÀN)

### ✅ **Cách Đúng: Sử Dụng Bus Tổng**

BMI160 Step Service **tích hợp hoàn toàn** với I2C bus tổng của hệ thống:

```
┌─────────────────────────────────┐
│   I2C Bus (I2C_NUM_0)           │  ← Bus duy nhất
│  GPIO 21 (SDA), GPIO 22 (SCL)   │
└──────┬───────────────┬──────────┘
       │               │
       ↓               ↓
┌─────────────┐ ┌─────────────┐
│   BMI160    │ │ MAX30102    │
│  Addr:0x68  │ │ Addr:0x57   │  ← 2 device trên 1 bus
└─────────────┘ └─────────────┘
```

### Bước 1: Tạo I2C Bus (một lần)

```c
#include "bmi160_step_service.h"
#include "driver/i2c_master.h"

// ─── I2C Bus Configuration (dùng cho cả MAX30102 + BMI160) ───
i2c_master_bus_config_t i2c_bus_cfg = {
    .clk_source = I2C_CLK_SRC_DEFAULT,
    .i2c_port = I2C_NUM_0,
    .scl_io_num = GPIO_NUM_22,           // SCL pin (xung clock)
    .sda_io_num = GPIO_NUM_21,           // SDA pin (dữ liệu)
    .glitch_ignore_cnt = 7,
    .flags.enable_internal_pullup = true,
};

i2c_master_bus_handle_t bus_handle = NULL;
esp_err_t ret = i2c_new_master_bus(&i2c_bus_cfg, &bus_handle);
if (ret != ESP_OK) {
    ESP_LOGE(TAG, "I2C bus creation failed!");
    return;
}
ESP_LOGI(TAG, "✓ I2C bus created successfully");
```

### Bước 2: Thêm BMI160 Device vào Bus

```c
// ─── Add BMI160 to I2C Bus ───
i2c_master_dev_handle_t bmi160_dev_handle = NULL;
i2c_device_config_t bmi160_dev_cfg = {
    .dev_addr_length = I2C_ADDR_BIT_LEN_7,
    .device_address = 0x68,              //  Cập nhật theo sơ đồ (0x68 hoặc 0x69)
    .scl_speed_hz = 400000,              // 400 kHz I2C speed
};

ret = i2c_master_bus_add_device(bus_handle, &bmi160_dev_cfg, &bmi160_dev_handle);
if (ret != ESP_OK) {
    ESP_LOGE(TAG, "Failed to add BMI160 to I2C bus!");
    return;
}
ESP_LOGI(TAG, "✓ BMI160 device added to I2C bus");
```

### Bước 3: Thêm MAX30102 Device vào Bus (tuỳ chọn)

```c
// ─── Add MAX30102 to same I2C Bus (nếu sử dụng) ───
i2c_master_dev_handle_t max30102_dev_handle = NULL;
i2c_device_config_t max_dev_cfg = {
    .dev_addr_length = I2C_ADDR_BIT_LEN_7,
    .device_address = 0x57,              // MAX30102 I2C address
    .scl_speed_hz = 400000,
};

ret = i2c_master_bus_add_device(bus_handle, &max_dev_cfg, &max30102_dev_handle);
if (ret != ESP_OK) {
    ESP_LOGE(TAG, "Failed to add MAX30102 to I2C bus!");
    return;
}
ESP_LOGI(TAG, "✓ MAX30102 device added to I2C bus");
```

### Bước 4: Khởi Tạo BMI160 Step Service

```c
// ─── BMI160 Step Detection Service (sử dụng device handle từ bus) ───
bmi160_step_service_config_t step_cfg = {
    .i2c_dev = bmi160_dev_handle,        /* ✓ Device handle từ bus tổng */
    .int_pin = GPIO_NUM_39,              /* ⚠️ Cập nhật: chân INT của BMI160 */
    .output_queue = g_health_data_queue
};

ret = bmi160_step_service_init(&step_cfg);
if (ret != ESP_OK) {
    ESP_LOGE(TAG, "BMI160 step service init failed!");
    return;
}

ret = bmi160_step_service_start();
if (ret != ESP_OK) {
    ESP_LOGE(TAG, "Failed to start step detection!");
    return;
}

ESP_LOGI(TAG, "✓ Step detection service started successfully!");
```

### Bước 5: Xử Lý Sự Kiện Step Count

```c
// ─── Event Processing Loop ───
health_event_t ev;

while (1) {
    if (xQueueReceive(g_health_data_queue, &ev, portMAX_DELAY) == pdTRUE) {
        
        if (ev.type == HEALTH_EVENT_VITALS) {
            // Từ MAX30102: nhịp tim & SpO2
            uint8_t hr = ev.data.vitals.heart_rate;
            uint8_t spo2 = ev.data.vitals.spo2;
            ESP_LOGI(TAG, "❤️  HR: %u BPM | 🫁 SpO2: %u%%", hr, spo2);
        }
        
        else if (ev.type == HEALTH_EVENT_STEP_COUNT) {
            // Từ BMI160: bước chân ✨
            uint32_t total_steps = ev.data.step_count;
            ESP_LOGI(TAG, "🚶 Bước chân: %u", total_steps);
            
            // Cập nhật UI
            // ui_update_step_count(total_steps);
        }
        
        else if (ev.type == HEALTH_EVENT_BLOOD_PRESSURE) {
            // Huyết áp (nếu có)
            uint16_t sys = ev.data.blood_pressure.systolic;
            uint16_t dia = ev.data.blood_pressure.diastolic;
        }
    }
}
```

## 3. CẬP NHẬT CHÂN GPIO & ĐỊA CHỈ I2C

Hãy kiểm tra sơ đồ mạch của bạn và cập nhật:

### I2C Pins:
- **SDA (GPIO_NUM_21)**: Đường dữ liệu I2C
- **SCL (GPIO_NUM_22)**: Đường xung I2C

### BMI160 Pins:
- **Interrupt Pin (GPIO_NUM_39)**: Chân INT của BMI160 (phát hiện bước)
- **I2C Address**: 0x68 (nếu SDO kết GND) hoặc 0x69 (nếu SDO kết VCC)

### Ví dụ Cập Nhật:
```c
// Nếu BMI160 ở chân khác:
.int_pin = GPIO_NUM_35,        // Thay GPIO_NUM_39

// Nếu địa chỉ I2C khác:
.device_address = 0x69,        // Thay 0x68
```

## 4. LỢI ÍCH CỦA TÍCH HỢP BUS

| Tính Năng | Lợi Ích |
|-----------|---------|
| **Bus Chung** | Tiết kiệm GPIO pins (chỉ cần 2 chân SCL/SDA) |
| **Nhiều Devices** | MAX30102, BMI160, và các cảm biến khác trên 1 bus |
| **Quản Lý Tập Trung** | Xử lý collision tự động ở lớp I2C driver |
| **Hiệu Năng** | Không cần khởi tạo I2C lặp lại cho mỗi device |
| **Linh Hoạt** | Dễ dàng thêm/bớt device mà không sửa bus |

## 5. TROUBLESHOOTING

### Q: BMI160 không phát hiện bước
**A:**
1. Kiểm tra I2C communication: `i2c_master_probe(bus_handle, 0x68, 100)`
2. Xác nhận device handle được truyền đúng
3. Kiểm tra accelerometer: đọc raw data từ BMI160
4. Thử chế độ SENSITIVE trong code

### Q: Lỗi "I2C bus creation failed"
**A:**
1. Kiểm tra GPIO pins (21, 22) có trùng không
2. Xác nhận I2C_NUM_0 chưa được sử dụng
3. Kiểm tra điện áp cấp (3.3V)

### Q: MAX30102 hoặc BMI160 không hoạt động
**A:**
1. Kiểm tra địa chỉ I2C đúng không
2. Sử dụng I2C Scanner để scan các device
3. Kiểm tra pull-up resistors (thường 4.7kΩ)

## 6. CÓ THỂ XEM

- [main_example_with_step_detection.c](main/main_example_with_step_detection.c) - Ví dụ đầy đủ
- [STEP_DETECTION_TECHNICAL.md](STEP_DETECTION_TECHNICAL.md) - Kiến thức kỹ thuật sâu

---

**Tóm Tắt:** Hệ thống BMI160 Step Detection **HOÀN TOÀN TÍCH HỢP** với I2C bus tổng. Bạn chỉ cần:
1. ✅ Tạo 1 I2C bus
2. ✅ Thêm BMI160 device vào bus
3. ✅ Khởi tạo service với device handle
4. ✅ Xử lý event trong main loop

Ngày: 2026-06-29
