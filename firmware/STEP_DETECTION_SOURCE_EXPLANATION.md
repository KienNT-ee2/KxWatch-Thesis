# 🚶 Giải Thích Chi Tiết Source Code: BMI160 Step Detection

## 📋 Nội Dung Tài Liệu

1. **Cấu trúc file và các phần chính**
2. **Chi tiết từng function**
3. **Luồng thực thi khi phát hiện bước chân**
4. **Cơ chế interrupt và task scheduling**

---

## 1️⃣ PHẦN 1: KHỞI TẠONUÔI - Global Variables & Macros

### A. Header Files & Includes

```c
#include "bmi160_step_service.h"    // API công khai
#include "bmi160.h"                  // Thư viện BMI160 từ Bosch
#include "bmi160_defs.h"             // Định nghĩa registers, masks
#include "health_data.h"             // Định nghĩa health_event_t
#include "freertos/FreeRTOS.h"       // Kernel RTOS
#include "freertos/task.h"           // Task management
#include "freertos/semphr.h"         // Semaphore (interrupt sync)
#include "driver/gpio.h"             // GPIO interrupt handling
#include "driver/i2c_master.h"       // I2C communication
```

**Giải thích:**
- `bmi160.h`: Chứa API để khởi tạo, đọc/ghi register, cấu hình interrupt
- `health_data.h`: Định nghĩa cấu trúc sự kiện sức khỏe để gửi data qua queue

### B. Global Variables (Static)

```c
static const char *TAG = "bmi160_step_svc";           // Log tag
static struct bmi160_dev gs_bmi160_dev;              // BMI160 device context (Bosch library)
static SemaphoreHandle_t s_step_ready_sem = NULL;    // Semaphore từ ISR
static TaskHandle_t s_task_handle = NULL;            // Handle task phát hiện bước
static QueueHandle_t s_output_queue = NULL;          // Queue gửi event
static gpio_num_t s_int_pin;                         // GPIO chân interrupt
static volatile bool s_should_stop = false;          // Flag dừng task
static volatile uint16_t s_step_count_cache = 0;     // Cache bước chân (hiếm dùng)
static i2c_master_dev_handle_t s_i2c_dev;           // I2C device handle từ bus tổng
```

**Giải thích:**
- `gs_bmi160_dev`: Lưu context BMI160 (địa chỉ I2C, con trỏ hàm read/write, v.v...)
- `s_step_ready_sem`: Được gợi từ ISR khi phát hiện bước → thức task
- `s_output_queue`: Queue FreeRTOS để gửi event đến main.c

### C. Task Configuration & Constants

```c
#define SERVICE_TASK_STACK_SIZE 4096      // 4 KB stack (đủ cho xử lý data)
#define SERVICE_TASK_PRIORITY 5           // Độ ưu tiên trung bình
#define SEM_WAIT_TIMEOUT_MS 2000          // Timeout semaphore 2 giây
#define STEP_READ_INTERVAL_MS 1000        // Đọc bước chân mỗi 1 giây
```

**Giải thích:**
- Stack size 4 KB: Đủ để lưu trữ buffer I2C + local variables
- Priority 5: Cao hơn các task UI nhưng thấp hơn system tasks
- STEP_READ_INTERVAL_MS: Nếu không có interrupt trong 1 giây → vẫn đọc bước chân

---

## 2️⃣ PHẦN 2: I2C Communication Callbacks

### A. Hàm Đọc từ Cảm Biến: `user_i2c_read()`

```c
static int8_t user_i2c_read(uint8_t reg_addr, uint8_t *data, uint16_t len, void *intf_ptr)
{
    /* intf_ptr lưu trữ device handle (từ bus tổng) */
    i2c_master_dev_handle_t dev = (i2c_master_dev_handle_t)intf_ptr;
    
    // Gọi ESP-IDF I2C API để đọc
    esp_err_t ret = i2c_master_transmit_receive(
        dev,           // Device handle từ bus tổng
        &reg_addr,     // Gửi: địa chỉ register
        1,             // Độ dài địa chỉ = 1 byte
        data,          // Nhận: dữ liệu từ register
        len,           // Độ dài dữ liệu cần đọc
        1000           // Timeout 1000 ms
    );
    
    // Trả về mã lỗi BMI160 library
    return (ret == ESP_OK) ? BMI160_OK : BMI160_E_COM_FAIL;
}
```

**Luồng đọc:**
```
1. Bmi160 library gọi callback này → user_i2c_read()
2. Gửi địa chỉ register lên BMI160
3. BMI160 trả về dữ liệu
4. Trả về status (BMI160_OK hoặc lỗi)
```

**Ví dụ: Đọc register bước chân (0x78-0x79)**
```
Gọi: bmi160_read_step_counter(&step_count, &gs_bmi160_dev)
    ↓
Callback: user_i2c_read(0x78, data_buf, 2, dev_handle)
    ↓
I2C Bus: Gửi [0x78] → Nhận 2 bytes dữ liệu
    ↓
Trả về: step_count = 12345
```

### B. Hàm Ghi vào Cảm Biến: `user_i2c_write()`

```c
static int8_t user_i2c_write(uint8_t reg_addr, const uint8_t *data, uint16_t len, void *intf_ptr)
{
    i2c_master_dev_handle_t dev = (i2c_master_dev_handle_t)intf_ptr;
    
    /* Tạo buffer: [register_address, data...] */
    // Ví dụ: nếu ghi 2 bytes vào register 0x7A
    // buf = [0x7A, byte1, byte2]
    uint8_t buf[len + 1];
    buf[0] = reg_addr;                    // Byte đầu = địa chỉ register
    memcpy(&buf[1], data, len);           // Copy dữ liệu vào sau
    
    // Gửi toàn bộ buffer lên BMI160
    esp_err_t ret = i2c_master_transmit(dev, buf, len + 1, 1000);
    
    return (ret == ESP_OK) ? BMI160_OK : BMI160_E_COM_FAIL;
}
```

**Ví dụ: Ghi cấu hình step counter**
```
Gọi: bmi160_set_step_counter(1, &gs_bmi160_dev)
    ↓
Callback: user_i2c_write(0x7A, config_data, 2, dev_handle)
    ↓
Buffer ghi: [0x7A, config_byte1, config_byte2]
    ↓
I2C Bus: Gửi 3 bytes → BMI160 lưu vào register
```

### C. Hàm Delay: `user_delay_ms()`

```c
static void user_delay_ms(uint32_t ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}
```

**Giải thích:**
- BMI160 library cần delay khi cấu hình
- Không dùng `sleep()` vì có thể block các task khác
- `vTaskDelay()` cho phép FreeRTOS schedule task khác

---

## 3️⃣ PHẦN 3: INTERRUPT HANDLING - ISR

### A. GPIO Interrupt Service Routine

```c
static void IRAM_ATTR gpio_isr_handler(void *arg)
{
    BaseType_t woken = pdFALSE;
    
    if (s_step_ready_sem) {
        // Gợi semaphore từ ISR context
        xSemaphoreGiveFromISR(s_step_ready_sem, &woken);
        
        // Nếu có task đang chờ semaphore → wake it up
        portYIELD_FROM_ISR(woken);
    }
}
```

**Cơ chế Interrupt:**

```
┌────────────────────────────────────┐
│    Người dùng bước chân             │
└────────────────────────────────────┘
               ↓
BMI160 phát hiện pattern bước
    ↓
Tạo interrupt pulse trên GPIO (0 → 1)
    ↓
ESP32 GPIO ISR triggered
    ↓
gpio_isr_handler() được gọi
    ↓
xSemaphoreGiveFromISR()  ← Tạo signal
    ↓
step_detection_task() thức dậy (nếu đang chờ)
```

**Lợi ích:**
- Không polling (không lãng phí CPU)
- Phát hiện bước ngay lập tức
- Task chỉ tỉnh dậy khi cần thiết

### B. Cấu Hình GPIO Interrupt (trong `bmi160_step_service_init()`)

```c
if (s_int_pin != GPIO_NUM_NC) {
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << s_int_pin),  // Chân interrupt
        .mode = GPIO_MODE_INPUT,               // Input mode
        .pull_up_en = GPIO_PULLUP_ENABLE,      // Bật pull-up
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_POSEDGE         // Trigger khi 0→1
    };
    
    gpio_config(&io_conf);                     // Áp dụng cấu hình
    gpio_install_isr_service(0);               // Cài ISR service chung
    gpio_isr_handler_add(s_int_pin, gpio_isr_handler, NULL);  // Gán handler
}
```

**Giải thích:**
- `GPIO_INTR_POSEDGE`: Kích hoạt khi chân từ LOW → HIGH
- `pull_up_en`: Khi không có interrupt, pin ở mức cao (do resistor)
- Cho phép nhận nhiều bước liên tiếp

---

## 4️⃣ PHẦN 4: MAIN TASK - Luồng Phát Hiện Bước

### A. Task Function: `step_detection_task()`

```c
static void step_detection_task(void *arg)
{
    ESP_LOGI(TAG, "Step detection task started");
    uint16_t step_count = 0;
    TickType_t last_read = xTaskGetTickCount();  // Lưu thời điểm đọc cuối
    
    while (!s_should_stop) {  // Vòng lặp chính
        TickType_t now = xTaskGetTickCount();
        TickType_t elapsed = (now - last_read) * portTICK_PERIOD_MS;
        
        // Đợi interrupt hoặc timeout định kỳ
        if (xSemaphoreTake(s_step_ready_sem, pdMS_TO_TICKS(STEP_READ_INTERVAL_MS)) == pdTRUE ||
            elapsed >= STEP_READ_INTERVAL_MS) {
            
            // Đọc giá trị bước chân từ BMI160
            int8_t ret = bmi160_read_step_counter(&step_count, &gs_bmi160_dev);
            
            if (ret == BMI160_OK) {
                // ✓ Đọc thành công
                s_step_count_cache = step_count;
                
                // Tạo sự kiện sức khỏe
                health_event_t ev = {
                    .type = HEALTH_EVENT_STEP_COUNT,
                    .timestamp_ms = esp_timer_get_time() / 1000,
                    .data.step_count = step_count
                };
                
                // Gửi vào queue
                if (xQueueSend(s_output_queue, &ev, pdMS_TO_TICKS(100)) == pdTRUE) {
                    ESP_LOGD(TAG, "Step count: %u", step_count);
                } else {
                    ESP_LOGW(TAG, "Queue đầy, drop step event");
                }
                
                last_read = now;  // Cập nhật thời điểm đọc
            } else {
                // ✗ Lỗi đọc
                ESP_LOGE(TAG, "Failed to read step counter, ret: %d", ret);
            }
        }
    }
    
    ESP_LOGI(TAG, "Step detection task stopped");
    vTaskDelete(NULL);  // Xóa task khi kết thúc
}
```

**Luồng hoạt động Chi Tiết:**

```
TRƯỜNG HỢP 1: Có Interrupt (Người dùng bước chân)
┌─────────────────────────────────────┐
│ Task đang chờ xSemaphoreTake()      │
└─────────────────────────────────────┘
               ↓
    GPIO Interrupt → ISR gợi semaphore
               ↓
    xSemaphoreTake() trả về pdTRUE ngay
               ↓
    Đọc step_count từ BMI160 register
               ↓
    Gửi event vào health_data_queue
               ↓
    main.c nhận event và cập nhật UI

TRƯỜNG HỢP 2: Không Có Interrupt (1 giây chưa có bước)
┌─────────────────────────────────────┐
│ Task chờ tối đa 1 giây               │
│ (STEP_READ_INTERVAL_MS = 1000)      │
└─────────────────────────────────────┘
               ↓
    Timeout sau 1 giây
               ↓
    xSemaphoreTake() trả về pdFALSE
               ↓
    Kiểm tra elapsed time >= 1000ms
               ↓
    Vẫn đọc step_count (periodic reading)
               ↓
    Gửi event (ngay cả không có bước mới)
```

**Tại sao cần cả 2 cơ chế (interrupt + polling)?**

| Cơ Chế | Ưu Điểm | Nhược Điểm |
|--------|---------|-----------|
| **Interrupt** | Phát hiện ngay tức thì | Có thể miss nếu BMI160 không tạo interrupt |
| **Polling** | Đảm bảo đọc định kỳ | Tiêu tốn CPU, chậm hơn |
| **Cả 2** | Vừa nhanh vừa đáng tin cậy | Phức tạp hơn |

---

## 5️⃣ PHẦN 5: KHỞI TẠO - `bmi160_step_service_init()`

### A. Kiểm Tra Input

```c
if (!config || !config->output_queue) {
    ESP_LOGE(TAG, "Invalid config");
    return ESP_ERR_INVALID_ARG;  // Lỗi: config hoặc queue = NULL
}

s_output_queue = config->output_queue;
s_int_pin = config->int_pin;
s_i2c_dev = config->i2c_dev;  // Device handle từ bus tổng
```

### B. Tạo Semaphore (để ISR gợi)

```c
s_step_ready_sem = xSemaphoreCreateBinary();
if (!s_step_ready_sem) {
    ESP_LOGE(TAG, "Failed to create semaphore");
    return ESP_ERR_NO_MEM;
}
```

### C. Cấu Hình I2C Interface (cho BMI160 library)

```c
gs_bmi160_dev.intf = BMI160_I2C_INTF;                   // Giao thức I2C
gs_bmi160_dev.intf_ptr = (void *)s_i2c_dev;            // Device handle
gs_bmi160_dev.read = user_i2c_read;                    // Con trỏ hàm đọc
gs_bmi160_dev.write = user_i2c_write;                  // Con trỏ hàm ghi
gs_bmi160_dev.delay_ms = user_delay_ms;                // Con trỏ hàm delay
```

**Giải thích:**
- BMI160 library là generic (không biết về ESP32)
- Truyền con trỏ hàm để library gọi → callback pattern

### D. Khởi Tạo Cảm Biến

```c
int8_t ret = bmi160_init(&gs_bmi160_dev);
if (ret != BMI160_OK) {
    ESP_LOGE(TAG, "BMI160 init failed: %d", ret);
    return ESP_FAIL;
}
```

**Bên trong `bmi160_init()`:**
```
1. Gọi user_i2c_read() để đọc chip ID (0x00) = 0xD1 (xác nhận BMI160)
2. Reset cảm biến
3. Chọi internal MCU để khởi động step counter
```

### E. Cấu Hình Gia Tốc Kế

```c
gs_bmi160_dev.accel_cfg.power = BMI160_ACCEL_NORMAL_MODE;  // Chế độ bình thường
gs_bmi160_dev.accel_cfg.odr = BMI160_ACCEL_ODR_100HZ;      // 100 lần/giây
gs_bmi160_dev.accel_cfg.bw = BMI160_ACCEL_BW_NORMAL_MODE;  // Bandwidth bình thường
gs_bmi160_dev.accel_cfg.range = BMI160_ACCEL_RANGE_2G;     // ±2g (cho bước chân)

ret = bmi160_set_sens_conf(&gs_bmi160_dev);
```

**Giải thích:**
- **ODR 100 Hz**: Tần số bước ≈ 1-3 Hz, cần ít nhất 2x = 100 Hz là vừa
- **Range ±2g**: Gia tốc bước chân bình thường < 1g, 2g là an toàn
- **Normal Mode**: Chế độ cân bằng tiêu thụ điện & độ nhạy

```
Mô tả quá trình:
Bước chân (gait cycle) = 1 giây
    ↓
Gia tốc Z-axis (vertical)
    ├─ Lúc tiếp đất: tăng (impact) → +0.8g
    ├─ Lúc nâng chân: giảm → -0.5g
    └─ Theo chu kỳ
    ↓
Gia tốc kế ở 100 Hz đọc được:
    → 100 mẫu/giây × 1 giây = 100 mẫu
    → Đủ để phát hiện pattern bước
```

### F. Bật Step Counter

```c
ret = bmi160_set_step_counter(1, &gs_bmi160_dev);  // 1 = enable
```

**Điều gì xảy ra:**
```
BMI160 internal MCU:
    ├─ Nhận dữ liệu gia tốc từ gia tốc kế
    ├─ So sánh pattern với mẫu bước chuẩn
    ├─ Nhận diện khi pattern khớp → increment counter
    └─ Lưu giá trị vào register 0x78-0x79
```

### G. Cấu Hình Interrupt Bước Chân

```c
struct bmi160_int_settg int_config;
memset(&int_config, 0, sizeof(int_config));

int_config.int_type = BMI160_STEP_DETECT_INT;          // Loại interrupt: step detection
int_config.int_pin_settg.output_en = 1;               // Bật output
int_config.int_pin_settg.output_mode = 0;             // Push-pull (không open-drain)
int_config.int_pin_settg.output_type = 0;             // Active high (0→1 khi bước)
int_config.int_pin_settg.edge_ctrl = 0;               // Level triggered
int_config.low_step_detect_int_en = 1;                // Bật low step detect

ret = bmi160_set_int_config(&int_config, &gs_bmi160_dev);
```

**Kết quả:**
```
Khi BMI160 phát hiện bước → Tạo pulse trên chân INT
    ↓
Pulse: 100 ms ~ 500 ms (tuỳ cấu hình)
    ↓
ESP32 GPIO Interrupt nhận pulse
    ↓
ISR handler được gọi
```

### H. Cấu Hình GPIO Interrupt (đã giải thích ở trên)

```c
if (s_int_pin != GPIO_NUM_NC) {
    gpio_config_t io_conf = {...};
    gpio_config(&io_conf);
    gpio_install_isr_service(0);
    gpio_isr_handler_add(s_int_pin, gpio_isr_handler, NULL);
}
```

---

## 6️⃣ PHẦN 6: START/STOP FUNCTIONS

### A. Bắt Đầu Service: `bmi160_step_service_start()`

```c
esp_err_t bmi160_step_service_start(void)
{
    if (s_task_handle != NULL) {
        ESP_LOGW(TAG, "Step detection task already running");
        return ESP_ERR_INVALID_STATE;  // Task đã chạy → lỗi
    }
    
    s_should_stop = false;  // Cho phép task chạy
    
    // Tạo task FreeRTOS
    BaseType_t task_ret = xTaskCreate(
        step_detection_task,      // Function
        "bmi160_step",            // Tên task (debug)
        SERVICE_TASK_STACK_SIZE,  // 4 KB stack
        NULL,                     // Tham số truyền vào
        SERVICE_TASK_PRIORITY,    // Priority 5
        &s_task_handle            // Lưu handle
    );
    
    if (task_ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create task");
        return ESP_ERR_NO_MEM;
    }
    
    ESP_LOGI(TAG, "Step detection service started");
    return ESP_OK;
}
```

**Khi gọi:**
- CPU tạo task mới với stack riêng
- Task vào trạng thái READY (chờ CPU schedule)
- Ngay lần schedule đầu → vào `step_detection_task()`

### B. Dừng Service: `bmi160_step_service_stop()`

```c
esp_err_t bmi160_step_service_stop(void)
{
    if (s_task_handle == NULL) {
        ESP_LOGW(TAG, "Step detection task not running");
        return ESP_ERR_INVALID_STATE;
    }
    
    s_should_stop = true;  // Signal task dừng (graceful shutdown)
    
    // Đợi task kết thúc tự nguyện (timeout 5 giây)
    int retry = 50;  // 50 × 100ms = 5 giây
    while (s_task_handle != NULL && retry > 0) {
        vTaskDelay(pdMS_TO_TICKS(100));
        retry--;
    }
    
    // Nếu task vẫn không dừng → force delete
    if (s_task_handle != NULL) {
        ESP_LOGW(TAG, "Task didn't stop gracefully, forcing delete");
        vTaskDelete(s_task_handle);
        s_task_handle = NULL;
    }
    
    ESP_LOGI(TAG, "Step detection service stopped");
    return ESP_OK;
}
```

**Luồng dừng:**
```
1. Đặt s_should_stop = true
2. Task chính (step_detection_task) kiểm tra while (!s_should_stop)
3. Thoát khỏi vòng lặp → gọi vTaskDelete(NULL) ✓ graceful
4. Nếu task "bị treo" → force delete sau 5 giây

Ưu điểm: Không force delete ngay → không gây mất dữ liệu
```

---

## 7️⃣ PHẦN 7: HELPER FUNCTIONS

### A. Lấy Bước Chân Hiện Tại

```c
esp_err_t bmi160_step_service_get_step_count(uint16_t *step_count)
{
    if (!step_count) {
        return ESP_ERR_INVALID_ARG;
    }
    
    // Đọc trực tiếp từ register BMI160
    int8_t ret = bmi160_read_step_counter(step_count, &gs_bmi160_dev);
    return (ret == BMI160_OK) ? ESP_OK : ESP_FAIL;
}
```

**Dùng khi:** UI muốn hiển thị bước chân ngay tức thì (không chờ event)

### B. Reset Bộ Đếm Bước

```c
esp_err_t bmi160_step_service_reset_step_count(void)
{
    // BMI160 không có command reset → ghi 0 vào register
    uint8_t step_reset = 0;
    int8_t ret = bmi160_set_regs(
        BMI160_INT_STEP_CNT_0_ADDR,  // Register 0x78
        &step_reset,                  // Giá trị ghi: 0
        2,                            // Ghi 2 bytes (counter là 16-bit)
        &gs_bmi160_dev
    );
    
    return (ret == BMI160_OK) ? ESP_OK : ESP_FAIL;
}
```

**Dùng khi:** Bắt đầu ngày mới, reset bộ đếm về 0

---

## 8️⃣ TỔNG THẢ LUỒNG HOẠT ĐỘNG

### Flow Chart Chi Tiết

```
┌─────────────────────────────────────┐
│  main.c gọi bmi160_step_service_init()  │
└──────────────┬──────────────────────┘
               ↓
       ✓ Khởi tạo BMI160 qua I2C
       ✓ Bật step counter
       ✓ Cấu hình interrupt
       ✓ Tạo semaphore
               ↓
┌──────────────────────────────────────┐
│  main.c gọi bmi160_step_service_start() │
└──────────────┬───────────────────────┘
               ↓
       ✓ Tạo task FreeRTOS
               ↓
┌───────────────────────────────────────────────────────────┐
│ step_detection_task() vào vòng lặp chính                  │
│ Chờ interrupt HOẶC timeout 1 giây                        │
└───────┬───────────────────────────┬───────────────────────┘
        │                           │
        ↓                           ↓
    Có INTERRUPT             Timeout 1 giây
    (Người bước chân)         (Định kỳ)
        │                           │
        ├→ ISR triggered       ├→ xSemaphoreTake()
        │  → gợi semaphore         trả về pdFALSE
        │  → task thức dậy    │   ├→ Kiểm tra elapsed >= 1000ms
        │                     │   └→ Vẫn đọc bước chân
        │                           │
        └─────────────┬─────────────┘
                      ↓
            ✓ Đọc step_count từ BMI160
            ✓ Tạo sự kiện HEALTH_EVENT_STEP_COUNT
            ✓ Gửi vào health_data_queue
                      ↓
        ┌────────────────────────────┐
        │ main.c event loop nhận     │
        │ Cập nhật UI / lưu database │
        └────────────────────────────┘
```

---

## 9️⃣ BẢNG SO SÁNH: Interrupt vs Polling

| Khía Cạnh | Interrupt | Polling | Hệ Thống Của Chúng Ta |
|----------|-----------|---------|---------------------|
| **Tốc độ phát hiện** | Ngay tức thì (<5ms) | Chậm hơn (1000ms) | Ngay tức thì + định kỳ |
| **CPU Usage** | Thấp (chỉ khi cần) | Cao (kiểm tra liên tục) | Tối ưu |
| **Độ tin cậy** | Phụ thuộc lệnh interrupt | Chắc chắn | Cực cao |
| **Phức tạp code** | Cao hơn | Đơn giản | Trung bình |

---

## 🔟 LỖI THƯỜNG GẶP & CẢI THIỆN

### Lỗi 1: BMI160 không phát hiện bước
**Nguyên nhân:**
- Cảm biến không bật chính xác
- Chế độ power sai
- Bước chân quá nhẹ (threshold cao)

**Giải pháp:**
```c
// Đổi sang chế độ SENSITIVE
int_config.int_type = BMI160_STEP_DETECT_SENSITIVE;
```

### Lỗi 2: Phát hiện quá nhiều bước "lạ"
**Nguyên nhân:**
- Chế độ quá nhạy cảm
- Cảm biến bị rung từ thiết bị khác

**Giải pháp:**
```c
// Sử dụng chế độ ROBUST
int_config.int_type = BMI160_STEP_DETECT_ROBUST;
```

### Lỗi 3: Tiêu thụ điện nhanh
**Nguyên nhân:**
- ODR quá cao (500+ Hz)
- Gyroscope bật không cần thiết

**Giải pháp:**
```c
// Giảm ODR
gs_bmi160_dev.accel_cfg.odr = BMI160_ACCEL_ODR_50HZ;  // 50 Hz thay vì 100 Hz
```

---

## 1️⃣1️⃣ KINH NGHIỆM VÀ TỐI ƯU HÓA

### Tối Ưu Hiệu Suất
- **Polling interval**: 1000 ms là hợp lý (có thể tăng lên 5000 ms nếu interrupt hoạt động tốt)
- **Stack size**: 4 KB đủ, không cần tăng vô tội vạ (tốn RAM)
- **Task priority**: 5 là cân bằng (không block UI, không miss bước chân)

### Debugging
```c
// Thêm log chi tiết khi có vấn đề
ESP_LOGD(TAG, "Step count update: %u → %u", last_step, current_step);
ESP_LOGD(TAG, "ISR triggered at: %lld ms", esp_timer_get_time() / 1000);
```

---

## Tổng Kết

**Source code này thực hiện:**
1. ✅ **Giao tiếp I2C** với BMI160 qua callbacks
2. ✅ **Interrupt-driven** phát hiện ngay tức thì
3. ✅ **Polling định kỳ** đảm bảo đáng tin cậy
4. ✅ **FreeRTOS task** xử lý không block
5. ✅ **Event queue** gửi dữ liệu an toàn tới main
6. ✅ **Graceful shutdown** dừng service an toàn

**Hệ thống là**:
- **Nhanh**: Phát hiện bước < 5ms
- **Đáng tin cậy**: Kiểm tra định kỳ, không miss dữ liệu
- **Tiết kiệm điện**: Chỉ hoạt động khi cần
- **Linh hoạt**: Dễ dàng tích hợp với MAX30102 & cảm biến khác

---

Ngày tạo: 2026-06-29
