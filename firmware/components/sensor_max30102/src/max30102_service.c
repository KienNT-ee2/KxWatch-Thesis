// components/max30102/max30102_service.c
#include "max30102_service.h"
#include "max30102_hal.h"
#include "max30102_algorithm.h"
#include "driver_max30102.h"
#include "health_data.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "max30102_svc";

static max30102_handle_t gs_handle; /* vendor handle, 228 byte */
static SemaphoreHandle_t s_data_ready_sem = NULL;
static TaskHandle_t s_task_handle = NULL;
static QueueHandle_t s_output_queue = NULL;
static gpio_num_t s_int_pin;
static volatile bool s_should_stop = false;
static volatile bool s_fifo_full_flag = false;

// Không dùng logic 60s nữa

/* Window accumulator — static vì phải sống qua nhiều lần task
 * thức/ngủ (≈31 lần đọc FIFO mới đầy 1 window), khác với buffer
 * scratch của algorithm (chỉ sống trong 1 lần gọi rồi pop ngay). */
static uint32_t s_window_red[ALGO_BUFFER_SIZE];
static uint32_t s_window_ir[ALGO_BUFFER_SIZE];
static uint16_t s_window_idx = 0;

/* algo_calculate() dùng ~9KB stack thực tế (ac_red 4000B + ac_ir 4000B +
 * peaks 1000B). Cộng overhead FreeRTOS + call depth HAL/I2C + margin an toàn. */
#define SERVICE_TASK_STACK_SIZE 8192
#define SERVICE_TASK_PRIORITY 6
#define SEM_WAIT_TIMEOUT_MS 2000 /* không có ngắt 2s → cảnh báo, không panic */

/* ════════════════════════════════════════════════
 * ISR — chỉ gõ cửa, đúng nguyên tắc đã thống nhất
 * ════════════════════════════════════════════════ */
static void IRAM_ATTR gpio_isr_handler(void *arg)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_data_ready_sem, &woken);
    portYIELD_FROM_ISR(woken);
}

/* ════════════════════════════════════════════════
 * Event callback nội bộ — nhận LOẠI ngắt từ vendor driver.
 * Khác ISR ở trên: hàm này chạy ở context task (không phải ISR
 * thật, đã xác nhận ở Bước 4) nên ESP_LOGx ở đây an toàn.
 * ════════════════════════════════════════════════ */

static void service_event_callback(uint8_t type)
{
    switch (type)
    {
    case MAX30102_INTERRUPT_STATUS_ALC_OVF:
        /* Ambient light bão hoà — hay gặp khi đeo ngoài nắng.
         * Không panic, chỉ log; confidence của thuật toán Bước 5
         * sẽ tự phản ánh nếu dữ liệu thực sự bị ảnh hưởng. */
        ESP_LOGW(TAG, "Ambient light overflow (ALC_OVF)");
        break;
    case MAX30102_INTERRUPT_STATUS_DIE_TEMP_RDY:
        ESP_LOGD(TAG, "Die temp ready");
        break;
    case MAX30102_INTERRUPT_STATUS_FIFO_FULL:
        s_fifo_full_flag = true;
        break;
    case MAX30102_INTERRUPT_STATUS_PPG_RDY:
        ESP_LOGD(TAG, "PPG sample ready");
        break;
    default:
        break;
    }
}

/* ════════════════════════════════════════════════
 * Window đầy → chạy thuật toán → map → push queue
 * ════════════════════════════════════════════════ */
static void process_full_window(void)
{
    algo_result_t result;

    /* Bản stack — task này đã được cấp 20KB stack riêng cho việc này.
     * Tránh malloc/free lặp lại mỗi 10s suốt đời thiết bị 24/7. */
    algo_calculate(s_window_red, s_window_ir, &result);

    // Tính trung bình kênh IR (DC) để phát hiện cổ tay (ngưỡng 50,000)
    uint32_t ir_mean = 0;
    for(int i = 0; i < ALGO_BUFFER_SIZE; i++) {
        ir_mean += s_window_ir[i];
    }
    ir_mean /= ALGO_BUFFER_SIZE;
    bool wrist_detected = (ir_mean > 50000); // RAW log của người dùng ~1.4M khi chạm

    health_event_t ev = {
        .type = HEALTH_EVENT_VITALS,
        .timestamp_ms = esp_timer_get_time() / 1000,
    };
    
    if (wrist_detected) {
        ev.data.vitals.heart_rate = result.heart_rate;
        ev.data.vitals.spo2 = result.spo2;
        ev.data.vitals.confidence = result.confidence;
    } else {
        ev.data.vitals.heart_rate = 0;
        ev.data.vitals.spo2 = 0;
        ev.data.vitals.confidence = 0;
    }
    ev.data.vitals.wrist_detected = wrist_detected;

    if (xQueueSend(s_output_queue, &ev, pdMS_TO_TICKS(100)) != pdTRUE) {
        ESP_LOGW(TAG, "Queue đầy, drop vitals event");
    } else {
        ESP_LOGI(TAG, "HR=%u SpO2=%u%% conf=%u R=%.3f (Wrist: %d, IR: %lu)",
                 result.heart_rate, result.spo2,
                 result.confidence, result.r_ratio, wrist_detected, ir_mean);
    }

    /* Tumbling window: reset về 0. Mẫu dư (nếu len đọc cuối vượt biên)
     * bị bỏ — trade-off đơn giản hoá có chủ đích cho bản đầu tiên. */
    s_window_idx = 0;
}

/* ════════════════════════════════════════════════
 * TASK — chờ ngắt, đọc FIFO, gom window, tính, push
 * ════════════════════════════════════════════════ */
static void service_task(void *pv)
{
    uint32_t fifo_red[32];
    uint32_t fifo_ir[32];

    while (1)
    {
        if (s_should_stop)
            break;

        BaseType_t got = xSemaphoreTake(s_data_ready_sem,
                                        pdMS_TO_TICKS(SEM_WAIT_TIMEOUT_MS));
        if (s_should_stop)
            break;

        if (got == pdTRUE) {
            /* Hardware Debounce: Cảm biến MAX30102 giữ chân INT ở mức THẤP (0)
             * cho tới khi bị xóa ngắt. Nếu chân INT báo mức CAO (1) ngay sau khi
             * task tỉnh dậy, chứng tỏ đây là tín hiệu rác (crosstalk) từ I2C. */
            if (gpio_get_level(s_int_pin) == 1) {
                continue;
            }
        }

        if (got != pdTRUE)
        {
            ESP_LOGW(TAG, "Không có ngắt trong %dms — kiểm tra INT pin / ngón tay",
                     SEM_WAIT_TIMEOUT_MS);
            max30102_irq_handler(&gs_handle);
            continue;
        }

        s_fifo_full_flag = false;
        max30102_irq_handler(&gs_handle);

        if (!s_fifo_full_flag) {
            continue;
        }

        uint8_t len = 32;
        uint8_t res = max30102_read(&gs_handle, fifo_red, fifo_ir, &len);
        if (res != 0 || len == 0)
        {
            ESP_LOGW(TAG, "max30102_read lỗi (res=%u len=%u)", res, len);
            continue;
        }

        /* ----- XUẤT DỮ LIỆU THÔ (RAW DATA) ĐỂ VẼ ĐỒ THỊ -----
         * Bỏ comment (xóa dấu //) vòng lặp dưới đây để in dữ liệu thô ra Terminal.
         * Bạn có thể lưu log lại thành file .txt rồi dùng Python/Excel để vẽ đồ thị.
         */
        for(int i = 0; i < len; i++) {
            printf("RAW,%lu,%lu\n", (unsigned long)fifo_red[i], (unsigned long)fifo_ir[i]);
        }
        /* -------------------------------------------------- */

        uint16_t space_left = ALGO_BUFFER_SIZE - s_window_idx;

        if (len <= space_left)
        {
            memcpy(&s_window_red[s_window_idx], fifo_red, len * sizeof(uint32_t));
            memcpy(&s_window_ir[s_window_idx], fifo_ir, len * sizeof(uint32_t));
            s_window_idx += len;

            if (s_window_idx >= ALGO_BUFFER_SIZE)
            {
                process_full_window();
            }
        }
        else
        {
            // Điền đầy phần còn thiếu của window hiện tại
            memcpy(&s_window_red[s_window_idx], fifo_red, space_left * sizeof(uint32_t));
            memcpy(&s_window_ir[s_window_idx], fifo_ir, space_left * sizeof(uint32_t));
            
            s_window_idx += space_left;
            process_full_window(); // Bên trong hàm này s_window_idx sẽ được reset về 0

            // Copy phần dư (remainder) sang window mới
            uint16_t remainder = len - space_left;
            memcpy(&s_window_red[s_window_idx], &fifo_red[space_left], remainder * sizeof(uint32_t));
            memcpy(&s_window_ir[s_window_idx], &fifo_ir[space_left], remainder * sizeof(uint32_t));
            s_window_idx += remainder;
        }
    }

    max30102_deinit(&gs_handle);
    s_task_handle = NULL;
    vTaskDelete(NULL);
}

/* ════════════════════════════════════════════════
 * PUBLIC API
 * ════════════════════════════════════════════════ */

esp_err_t max30102_service_init(const max30102_service_config_t *config)
{
    if (!config || !config->bus || !config->output_queue)
    {
        ESP_LOGE(TAG, "config không hợp lệ");
        return ESP_ERR_INVALID_ARG;
    }

    s_output_queue = config->output_queue;
    s_int_pin = config->int_pin;
    s_window_idx = 0;
    s_should_stop = false;

    /*
     *  */
    if (max30102_hal_init(config->bus) != ESP_OK)
    {
        ESP_LOGE(TAG, "hal_init fail");
        return ESP_FAIL;
    }
    max30102_hal_set_event_cb(service_event_callback);

    DRIVER_MAX30102_LINK_INIT(&gs_handle, max30102_handle_t);
    DRIVER_MAX30102_LINK_IIC_INIT(&gs_handle, max30102_hal_iic_init);
    DRIVER_MAX30102_LINK_IIC_DEINIT(&gs_handle, max30102_hal_iic_deinit);
    DRIVER_MAX30102_LINK_IIC_READ(&gs_handle, max30102_hal_iic_read);
    DRIVER_MAX30102_LINK_IIC_WRITE(&gs_handle, max30102_hal_iic_write);
    DRIVER_MAX30102_LINK_DELAY_MS(&gs_handle, max30102_hal_delay_ms);
    DRIVER_MAX30102_LINK_DEBUG_PRINT(&gs_handle, max30102_hal_debug_print);
    DRIVER_MAX30102_LINK_RECEIVE_CALLBACK(&gs_handle, max30102_hal_receive_callback);

    if (max30102_init(&gs_handle) != 0)
    {
        ESP_LOGE(TAG, "max30102_init fail");
        return ESP_FAIL;
    }

    /* Verify chip
     * luôn xác nhận Part ID trước khi tin bất kỳ dữ liệu nào từ sensor. */
    uint8_t rev_id, part_id;
    if (max30102_get_id(&gs_handle, &rev_id, &part_id) != 0 || part_id != 0x15)
    {
        ESP_LOGE(TAG, "Part ID sai/đọc lỗi (got 0x%02X, expect 0x15)", part_id);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "MAX30102 OK — Part ID=0x%02X Rev=0x%02X", part_id, rev_id);

    /* Cấu hình chế độ SpO2 */
    max30102_set_fifo_sample_averaging(&gs_handle, MAX30102_SAMPLE_AVERAGING_4);
    max30102_set_fifo_roll(&gs_handle, MAX30102_BOOL_TRUE);
    max30102_set_fifo_almost_full(&gs_handle, 17);
    max30102_set_mode(&gs_handle, MAX30102_MODE_SPO2);
    max30102_set_spo2_adc_range(&gs_handle, MAX30102_SPO2_ADC_RANGE_16384);
    max30102_set_spo2_sample_rate(&gs_handle, MAX30102_SPO2_SAMPLE_RATE_100_HZ);
    max30102_set_adc_resolution(&gs_handle, MAX30102_ADC_RESOLUTION_18_BIT);
    /* Cổ tay có da dày hơn ngón tay rất nhiều, cần tăng dòng điện cấp cho LED (Pulse Amplitude) 
     * từ 0x1F (~6.4mA) lên 0x7F (~25.4mA) hoặc cao hơn để ánh sáng xuyên qua được da. */
    max30102_set_led_red_pulse_amplitude(&gs_handle, 0x7F);
    max30102_set_led_ir_pulse_amplitude(&gs_handle, 0x7F);

    /* PPG_RDY: test thành công, an toàn — nhưng tạo ngắt mỗi 10ms (100Hz).
     * TODO tối ưu điện năng: tự mở driver_max30102.h, tìm enum dạng
     * MAX30102_INTERRUPT_FIFO_AFULL_EN — nếu có, dùng nó thay PPG_RDY để
     * giảm tần suất ngắt xuống ~6Hz, đỡ tốn điện cho thiết bị đeo tay.
     */
    max30102_set_interrupt(&gs_handle, MAX30102_INTERRUPT_FIFO_FULL_EN, MAX30102_BOOL_TRUE);

    s_data_ready_sem = xSemaphoreCreateBinary();
    if (!s_data_ready_sem)
    {
        ESP_LOGE(TAG, "Tạo semaphore thất bại");
        return ESP_ERR_NO_MEM;
    }

    //cấu hình chân ngắt
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << s_int_pin),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    gpio_config(&io_conf);

    esp_err_t isr_err = gpio_install_isr_service(0);// 0 - không cáu hình
    /* ESP_ERR_INVALID_STATE = BMI160 (sau này) đã install rồi — không
     * phải lỗi, chỉ cần add_handler cho pin riêng của mình. -> sửa crash cho các sensor khác
     * nếu add thêm các sensor có ngắt sau này. */
    if (isr_err != ESP_OK && isr_err != ESP_ERR_INVALID_STATE)
    {
        ESP_LOGE(TAG, "gpio_install_isr_service: %s", esp_err_to_name(isr_err));
        return ESP_FAIL;
    }
    gpio_isr_handler_add(s_int_pin, gpio_isr_handler, NULL);

    ESP_LOGI(TAG, "max30102_service init xong");
    return ESP_OK;
}

esp_err_t max30102_service_start(void)
{
    if (s_task_handle)
    {
        ESP_LOGW(TAG, "Service đã chạy");
        return ESP_OK;
    }
    BaseType_t ok = xTaskCreate(service_task, "max30102_svc",
                                SERVICE_TASK_STACK_SIZE, NULL,
                                SERVICE_TASK_PRIORITY, &s_task_handle);
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t max30102_service_stop(void)
{
    if (!s_task_handle) 
        return ESP_OK;

    s_should_stop = true;
    xSemaphoreGive(s_data_ready_sem); /*  không chờ hết 2s */

    for (int i = 0; i < 50 && s_task_handle; i++)
    {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    gpio_isr_handler_remove(s_int_pin);
    return s_task_handle ? ESP_ERR_TIMEOUT : ESP_OK;
}