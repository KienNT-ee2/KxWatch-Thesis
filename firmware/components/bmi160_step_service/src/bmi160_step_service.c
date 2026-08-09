#include "bmi160_step_service.h"
#include "bmi160.h"
#include "bmi160_defs.h"
#include "health_data.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "driver/i2c_master.h"

static const char *TAG = "bmi160_step_svc";

/* BMI160 device context */
static struct bmi160_dev gs_bmi160_dev;
static SemaphoreHandle_t s_step_ready_sem = NULL;
static TaskHandle_t s_task_handle = NULL;
static QueueHandle_t s_output_queue = NULL;
static gpio_num_t s_int_pin;
static volatile bool s_should_stop = false;
static volatile uint16_t s_step_count_cache = 0;
static i2c_master_dev_handle_t s_i2c_dev; /* I2C device handle cho BMI160 */

/* Task configuration */
#define SERVICE_TASK_STACK_SIZE 4096
#define SERVICE_TASK_PRIORITY 5
#define SEM_WAIT_TIMEOUT_MS 2000

/* Reading interval - đọc bước chân mỗi 1 giây */
#define STEP_READ_INTERVAL_MS 1000

/* ════════════════════════════════════════════════
 * I2C Read/Write callbacks cho BMI160 library
 * ════════════════════════════════════════════════ */

static int8_t user_i2c_read(uint8_t dev_addr, uint8_t reg_addr, uint8_t *data, uint16_t len)
{
    esp_err_t ret = i2c_master_transmit_receive(s_i2c_dev, &reg_addr, 1, data, len, 1000);
    return (ret == ESP_OK) ? BMI160_OK : BMI160_E_COM_FAIL;
}

static int8_t user_i2c_write(uint8_t dev_addr, uint8_t reg_addr, uint8_t *data, uint16_t len)
{
    /* Tạo buffer: [register_address, data...] */
    uint8_t buf[len + 1];
    buf[0] = reg_addr;
    memcpy(&buf[1], data, len);

    esp_err_t ret = i2c_master_transmit(s_i2c_dev, buf, len + 1, 1000);
    return (ret == ESP_OK) ? BMI160_OK : BMI160_E_COM_FAIL;
}

static void user_delay_ms(uint32_t ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

/* ════════════════════════════════════════════════
 * ISR — khi phát hiện bước chân
 * ════════════════════════════════════════════════ */
static void IRAM_ATTR gpio_isr_handler(void *arg)
{
    BaseType_t woken = pdFALSE;
    if (s_step_ready_sem)
    {
        xSemaphoreGiveFromISR(s_step_ready_sem, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

/* ════════════════════════════════════════════════
 * Tác vụ đọc bước chân định kỳ
 * ════════════════════════════════════════════════ */
static void step_detection_task(void *arg)
{
    ESP_LOGI(TAG, "Step detection task started");
    uint16_t step_count = 0;

    TickType_t last_read = xTaskGetTickCount();

    while (!s_should_stop)
    {
        TickType_t now = xTaskGetTickCount();
        TickType_t elapsed = (now - last_read) * portTICK_PERIOD_MS;

        /* Đợi interrupt HOẶC timeout định kỳ */
        if (xSemaphoreTake(s_step_ready_sem, pdMS_TO_TICKS(STEP_READ_INTERVAL_MS)) == pdTRUE ||
            elapsed >= STEP_READ_INTERVAL_MS)
        {

            /* Đọc giá trị bước chân từ BMI160 */
            int8_t ret = bmi160_read_step_counter(&step_count, &gs_bmi160_dev);

            if (ret == BMI160_OK)
            {
                s_step_count_cache = step_count;

                /* Gửi event lên hàng đợi */
                health_event_t ev = {
                    .type = HEALTH_EVENT_STEP_COUNT,
                    .timestamp_ms = esp_timer_get_time() / 1000,
                    .data.step_count = step_count};

                if (xQueueSend(s_output_queue, &ev, pdMS_TO_TICKS(100)) == pdTRUE)
                {
                    ESP_LOGD(TAG, "Step count: %u", step_count);
                }
                else
                {
                    ESP_LOGW(TAG, "Queue đầy, drop step event");
                }

                last_read = now;
            }
            else
            {
                ESP_LOGE(TAG, "Failed to read step counter, ret: %d", ret);
            }
        }
    }

    ESP_LOGI(TAG, "Step detection task stopped");
    vTaskDelete(NULL);
}

esp_err_t bmi160_step_service_init(const bmi160_step_service_config_t *config)
{
    if (!config || !config->output_queue)
    {
        ESP_LOGE(TAG, "Invalid config");
        return ESP_ERR_INVALID_ARG;
    }

    s_output_queue = config->output_queue;
    s_int_pin = config->int_pin;
    s_i2c_dev = config->i2c_dev;  /* Lưu device handle từ bus tổng */

    /* Tạo semaphore cho interrupt */
    s_step_ready_sem = xSemaphoreCreateBinary();
    if (!s_step_ready_sem)
    {
        ESP_LOGE(TAG, "Failed to create semaphore");
        return ESP_ERR_NO_MEM;
    }

    /* ─── Khởi tạo BMI160 ─── */
    /* Cấu hình I2C interface - sử dụng device handle từ bus tổng */
    gs_bmi160_dev.intf = BMI160_I2C_INTF;
    gs_bmi160_dev.id = 0x68; /* Not directly used since callbacks use s_i2c_dev */
    gs_bmi160_dev.read = user_i2c_read;
    gs_bmi160_dev.write = user_i2c_write;
    gs_bmi160_dev.delay_ms = user_delay_ms;

    /* Khởi tạo sensor */
    int8_t ret = bmi160_init(&gs_bmi160_dev);
    if (ret != BMI160_OK)
    {
        ESP_LOGE(TAG, "BMI160 init failed: %d", ret);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "BMI160 initialized successfully");

    /* ─── Cấu hình Power Mode ─── */
    gs_bmi160_dev.accel_cfg.power = BMI160_ACCEL_NORMAL_MODE;
    gs_bmi160_dev.accel_cfg.odr = BMI160_ACCEL_ODR_100HZ;
    gs_bmi160_dev.accel_cfg.bw = BMI160_ACCEL_BW_NORMAL_AVG4;
    gs_bmi160_dev.accel_cfg.range = BMI160_ACCEL_RANGE_2G;

    /* Cấu hình Gyro (Suspend mode vì chỉ đếm bước chân) */
    gs_bmi160_dev.gyro_cfg.power = BMI160_GYRO_SUSPEND_MODE;
    gs_bmi160_dev.gyro_cfg.odr = BMI160_GYRO_ODR_100HZ;
    gs_bmi160_dev.gyro_cfg.bw = BMI160_GYRO_BW_NORMAL_MODE;
    gs_bmi160_dev.gyro_cfg.range = BMI160_GYRO_RANGE_2000_DPS;


    ret = bmi160_set_sens_conf(&gs_bmi160_dev);
    if (ret != BMI160_OK)
    {
        ESP_LOGE(TAG, "Failed to set sensor config: %d", ret);
        return ESP_FAIL;
    }

    /* ─── Cấu hình Step Detection Interrupt ─── */
    struct bmi160_int_settg int_config;
    memset(&int_config, 0, sizeof(int_config));

    int_config.int_type = BMI160_STEP_DETECT_INT; /* Type: Step detection */

    int_config.int_type_cfg.acc_step_detect_int.step_detector_en = 1; //step detector func
    // Cấu hình chế độ nhạy (SENSITIVE) để nhận diện bước chân tốt hơn khi đi nhẹ
    int_config.int_type_cfg.acc_step_detect_int.step_detector_mode = BMI160_STEP_DETECT_SENSITIVE;
    int_config.int_channel = BMI160_INT_CHANNEL_1;

    int_config.int_pin_settg.output_en = 1;       /* Enable interrupt output */
    int_config.int_pin_settg.output_mode = 0;     /* Push-pull */
    int_config.int_pin_settg.output_type = 1;     /* 1 = Active high */
    int_config.int_pin_settg.edge_ctrl = 1;       /* 1 = Edge triggered */
    int_config.fifo_full_int_en = 0;

    ret = bmi160_set_int_config(&int_config, &gs_bmi160_dev);
    if (ret != BMI160_OK)
    {
        ESP_LOGE(TAG, "Failed to configure step detection interrupt: %d", ret);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "Step detection interrupt configured");

    /* ─── Bật Step Counter ─── 
     * LƯU Ý: Phải gọi hàm này SAU bmi160_set_int_config
     * Vì bmi160_set_int_config sẽ ghi đè thanh ghi STEP_CONF_1 và vô tình tắt step counter.
     */
    ret = bmi160_set_step_counter(1, &gs_bmi160_dev); /* 1 = enable */
    if (ret != BMI160_OK)
    {
        ESP_LOGE(TAG, "Failed to enable step counter: %d", ret);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "Step counter enabled");

    /* ─── Cấu hình GPIO interrupt ─── */
    if (s_int_pin != GPIO_NUM_NC)
    {
        gpio_config_t io_conf = {
            .pin_bit_mask = (1ULL << s_int_pin),
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_POSEDGE};

        gpio_config(&io_conf);
        gpio_install_isr_service(0);
        gpio_isr_handler_add(s_int_pin, gpio_isr_handler, NULL);

        ESP_LOGI(TAG, "GPIO interrupt configured on pin %d", s_int_pin);
    }

    ESP_LOGI(TAG, "BMI160 step service initialized successfully");
    return ESP_OK;
}

esp_err_t bmi160_step_service_start(void)
{
    if (s_task_handle != NULL)
    {
        ESP_LOGW(TAG, "Step detection task already running");
        return ESP_ERR_INVALID_STATE;
    }

    s_should_stop = false;

    BaseType_t task_ret = xTaskCreate(
        step_detection_task,
        "bmi160_step",
        SERVICE_TASK_STACK_SIZE,
        NULL,
        SERVICE_TASK_PRIORITY,
        &s_task_handle);

    if (task_ret != pdPASS)
    {
        ESP_LOGE(TAG, "Failed to create task");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "Step detection service started");
    return ESP_OK;
}

esp_err_t bmi160_step_service_stop(void)
{
    if (s_task_handle == NULL)
    {
        ESP_LOGW(TAG, "Step detection task not running");
        return ESP_ERR_INVALID_STATE;
    }

    s_should_stop = true;

    /* Đợi tác vụ kết thúc (với timeout) */
    int retry = 50; /* 50 * 100ms = 5 giây */
    while (s_task_handle != NULL && retry > 0)
    {
        vTaskDelay(pdMS_TO_TICKS(100));
        retry--;
    }

    if (s_task_handle != NULL)
    {
        ESP_LOGW(TAG, "Task didn't stop gracefully, forcing delete");
        vTaskDelete(s_task_handle);
        s_task_handle = NULL;
    }

    ESP_LOGI(TAG, "Step detection service stopped");
    return ESP_OK;
}

esp_err_t bmi160_step_service_get_step_count(uint16_t *step_count)
{
    if (!step_count)
    {
        return ESP_ERR_INVALID_ARG;
    }

    int8_t ret = bmi160_read_step_counter(step_count, &gs_bmi160_dev);
    return (ret == BMI160_OK) ? ESP_OK : ESP_FAIL;
}

esp_err_t bmi160_step_service_reset_step_count(void)
{
    /* BMI160 không có API riêng để reset step counter,
     * ta cần đọc rồi ghi lại giá trị 0 vào register */
    uint8_t step_reset = 0;
    int8_t ret = bmi160_set_regs(BMI160_INT_STEP_CNT_0_ADDR, &step_reset, 2, &gs_bmi160_dev);

    return (ret == BMI160_OK) ? ESP_OK : ESP_FAIL;
}
