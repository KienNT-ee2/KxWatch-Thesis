#include "kx_pipeline.h"

#include <inttypes.h>
#include <limits.h>
#include <stdatomic.h>

#include "board_pins.h"
#include "driver/gpio.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "kx_board.h"
#include "kx_events.h"
#include "kx_lis2dw12.h"
#include "kx_max30102.h"
#include "kx_mock_source.h"
#include "kx_sys_fsm.h"
#include "kx_tmp117.h"

static const char *TAG = "kx_acq";

#define NOTIFY_BIT_PPG           (1UL << 0)
#define NOTIFY_BIT_ACC           (1UL << 1)
#define NOTIFY_BIT_TEMP_TRIG     (1UL << 2)
#define NOTIFY_BIT_TEMP_READ     (1UL << 3)
#define NOTIFY_BIT_MODE_SLEEP    (1UL << 4)
#define NOTIFY_BIT_MODE_ACTIVE   (1UL << 5)
#define NOTIFY_BIT_MODE_DEEP     (1UL << 6)
#define NOTIFY_BIT_PPG_POLL      (1UL << 7)
#define NOTIFY_BIT_SESSION_START (1UL << 8)
#define NOTIFY_BIT_ISOLATE_CYCLE (1UL << 9)
#define NOTIFY_BIT_MEAS_MODE     (1UL << 10)
#define NOTIFY_BIT_TEMP_POLL     (1UL << 11)
#define NOTIFY_BIT_WEAR_PROBE    (1UL << 12)

static TaskHandle_t s_acq_task = NULL;
static QueueHandle_t s_sensor_queue = NULL;
static esp_pm_lock_handle_t s_apb_lock = NULL;
static _Atomic int s_meas_mode = KX_MEAS_MODE_NORMAL;

void kx_pipeline_set_meas_mode(kx_meas_mode_t mode) {
    int prev = atomic_exchange(&s_meas_mode, (int)mode);
    if (prev != (int)mode && s_acq_task != NULL) {
        xTaskNotify(s_acq_task, NOTIFY_BIT_MEAS_MODE, eSetBits);
    }
}

kx_meas_mode_t kx_pipeline_get_meas_mode(void) {
    return (kx_meas_mode_t)atomic_load(&s_meas_mode);
}

static _Atomic uint8_t s_pub_led_red_pa = 0x3CU;
static _Atomic uint8_t s_pub_led_ir_pa  = 0x3CU;

void kx_pipeline_get_led_pa(uint8_t *out_red, uint8_t *out_ir) {
    if (out_red != NULL) *out_red = atomic_load(&s_pub_led_red_pa);
    if (out_ir != NULL)  *out_ir  = atomic_load(&s_pub_led_ir_pa);
}

#if CONFIG_KX_MOCK_MODE
static esp_timer_handle_t s_mock_tick_timer = NULL;
static uint32_t s_mock_halfsec_ticks = 0;

bool kx_pipeline_has_acc_sensor(void)  { return true; }
bool kx_pipeline_has_ppg_sensor(void)  { return true; }
bool kx_pipeline_has_temp_sensor(void) { return true; }

static void mock_tick_cb(void *arg) {
    (void)arg;
    if (s_acq_task == NULL) return;
    s_mock_halfsec_ticks++;
    kx_meas_mode_t mm = (kx_meas_mode_t)atomic_load(&s_meas_mode);
    uint32_t bits = 0;
    if (mm == KX_MEAS_MODE_TEMP) {
        bits |= NOTIFY_BIT_TEMP_READ; /* Fast live temperature in dedicated TEMP mode */
        if ((s_mock_halfsec_ticks % 4U) == 0U) {
            bits |= NOTIFY_BIT_WEAR_PROBE; /* 0.5 Hz low-duty IR wearing probe */
        }
    } else {
        bits = NOTIFY_BIT_PPG; /* 50 Hz FIFO watermark=25 -> every 0.5 s */
        if ((s_mock_halfsec_ticks % 2U) == 0U) {
            bits |= NOTIFY_BIT_ACC; /* 25 Hz FIFO watermark=25 -> every 1.0 s */
        }
    }
    if (bits != 0U) {
        xTaskNotify(s_acq_task, bits, eSetBits);
    }
}
#else
static _Atomic bool s_has_acc = false;
static _Atomic bool s_has_ppg = false;
static _Atomic bool s_has_temp = false;
static esp_timer_handle_t s_ppg_fallback_timer = NULL;
static esp_timer_handle_t s_temp_poll_timer = NULL;
static esp_timer_handle_t s_wear_probe_timer = NULL;
static bool s_ppg_fallback_logged = false;
static bool s_ppg_paused_for_temp = false;

/* Dual-Channel MAX30102 AGC state (owned exclusively by sensor_acq_task on I2C0) */
#define PPG_AGC_IDLE_PA          0x3CU  /* ~12.0 mA standby proximity level */
#define PPG_AGC_MIN_PA           0x10U  /* ~3.2 mA floor (prevents fingertip saturation) */
#define PPG_AGC_MAX_PA_ACTIVE    0xA0U  /* ~32.0 mA ceiling for wrist reflectance in ACTIVE_UI / HR */
#define PPG_AGC_MAX_PA_SPO2      0xB0U  /* ~35.2 mA ceiling in dedicated SpO2 mode for strong Red SNR */
#define PPG_AGC_MAX_PA_SLEEP     0x78U  /* ~24.0 mA ceiling in SLEEP_MONITORING (battery budget) */
#define PPG_AGC_SAT_RAW          245000UL
#define PPG_AGC_WEAR_RAW         15000UL

static uint8_t s_led_red_pa = PPG_AGC_IDLE_PA;
static uint8_t s_led_ir_pa  = PPG_AGC_IDLE_PA;
static uint8_t s_agc_cooldown = 0;
static uint8_t s_agc_oob_cnt = 0;
static uint8_t s_agc_off_cnt = 0;
static bool    s_acq_sleep_mode = false;
/* Debug isolation mode: 0 = NORMAL, 1 = PPG_SHDN (LEDs off), 2 = ALL_I2C0_PAUSED */
static uint8_t s_isolate_mode = 0;

static uint8_t compute_channel_agc_pa(uint8_t cur_pa, uint32_t mean_dc, uint32_t max_raw,
                                      uint32_t lo_dc, uint32_t hi_dc, uint32_t target_dc,
                                      uint8_t max_pa, bool *urgent) {
    if (max_raw >= PPG_AGC_SAT_RAW) {
        *urgent = true;
        uint32_t next = ((uint32_t)cur_pa * 55U) / 100U;
        if (next < PPG_AGC_MIN_PA) next = PPG_AGC_MIN_PA;
        return (uint8_t)next;
    }
    if (mean_dc < 45000UL || mean_dc > 230000UL) {
        *urgent = true;
    }
    if (mean_dc < lo_dc || mean_dc > hi_dc) {
        uint32_t safe_dc = (mean_dc < 5000UL) ? 5000UL : mean_dc;
        float ratio = (float)target_dc / (float)safe_dc;
        if (ratio > 2.2f) ratio = 2.2f;
        if (ratio < 0.45f) ratio = 0.45f;
        int next = (int)((float)cur_pa * ratio + 0.5f);
        if (next < (int)PPG_AGC_MIN_PA) next = (int)PPG_AGC_MIN_PA;
        if (next > (int)max_pa) next = (int)max_pa;
        return (uint8_t)next;
    }
    return cur_pa;
}

static void run_ppg_dual_agc(const kx_ppg_sample_t *samples, uint16_t count) {
    if (samples == NULL || count == 0U) return;
    if (s_agc_cooldown > 0U) {
        s_agc_cooldown--;
        return;
    }

    uint64_t sum_red = 0, sum_ir = 0;
    uint32_t max_red = 0, max_ir = 0;
    for (uint16_t i = 0; i < count; i++) {
        uint32_t r = samples[i].red;
        uint32_t ir = samples[i].ir;
        sum_red += r;
        sum_ir += ir;
        if (r > max_red) max_red = r;
        if (ir > max_ir) max_ir = ir;
    }
    uint32_t mean_red = (uint32_t)(sum_red / count);
    uint32_t mean_ir  = (uint32_t)(sum_ir / count);

    /* Off-wrist: return gently to proximity standby LED current after 2s */
    if (mean_ir < PPG_AGC_WEAR_RAW && max_ir < PPG_AGC_WEAR_RAW) {
        s_agc_oob_cnt = 0U;
        if (s_agc_off_cnt < 4U) {
            s_agc_off_cnt++;
        } else if (s_led_red_pa != PPG_AGC_IDLE_PA || s_led_ir_pa != PPG_AGC_IDLE_PA) {
            if (kx_max30102_set_led_pa(PPG_AGC_IDLE_PA, PPG_AGC_IDLE_PA) == ESP_OK) {
                s_led_red_pa = PPG_AGC_IDLE_PA;
                s_led_ir_pa  = PPG_AGC_IDLE_PA;
                atomic_store(&s_pub_led_red_pa, s_led_red_pa);
                atomic_store(&s_pub_led_ir_pa, s_led_ir_pa);
                s_agc_cooldown = 2U;
            }
        }
        return;
    }
    s_agc_off_cnt = 0U;

    kx_meas_mode_t mm = (kx_meas_mode_t)atomic_load(&s_meas_mode);
    /* Active/HR/SpO2: raise wrist DC floor (75k -> 115k, target 155k/165k) so weak wrist PPG
     * gets ~2x stronger AC amplitude instead of stalling at 0x3C (12 mA).
     * Sleep mode keeps conservative 90k..205k / target 125k to preserve overnight battery budget. */
    uint32_t lo_dc     = s_acq_sleep_mode ? 90000UL  : 115000UL;
    uint32_t hi_dc     = s_acq_sleep_mode ? 205000UL : 215000UL;
    uint32_t target_dc = s_acq_sleep_mode ? 125000UL : ((mm == KX_MEAS_MODE_SPO2) ? 165000UL : 155000UL);
    uint8_t max_pa = s_acq_sleep_mode ? PPG_AGC_MAX_PA_SLEEP
                                      : ((mm == KX_MEAS_MODE_SPO2) ? PPG_AGC_MAX_PA_SPO2 : PPG_AGC_MAX_PA_ACTIVE);
    bool urgent = false;
    uint8_t next_red = compute_channel_agc_pa(s_led_red_pa, mean_red, max_red, lo_dc, hi_dc, target_dc, max_pa, &urgent);
    uint8_t next_ir  = compute_channel_agc_pa(s_led_ir_pa,  mean_ir,  max_ir,  lo_dc, hi_dc, target_dc, max_pa, &urgent);

    bool red_chg = (next_red != s_led_red_pa) &&
                   (next_red > s_led_red_pa ? (next_red - s_led_red_pa) : (s_led_red_pa - next_red)) >= 3U;
    bool ir_chg  = (next_ir != s_led_ir_pa) &&
                   (next_ir > s_led_ir_pa ? (next_ir - s_led_ir_pa) : (s_led_ir_pa - next_ir)) >= 3U;

    if (!red_chg && !ir_chg) {
        s_agc_oob_cnt = 0U;
        return;
    }

    if (!urgent) {
        s_agc_oob_cnt++;
        if (s_agc_oob_cnt < 2U) {
            return; /* Require 2 consecutive out-of-band batches (~1s) for non-urgent adjustments */
        }
    }
    s_agc_oob_cnt = 0U;

    if (!red_chg) next_red = s_led_red_pa;
    if (!ir_chg)  next_ir  = s_led_ir_pa;
    if (kx_max30102_set_led_pa(next_red, next_ir) == ESP_OK) {
        ESP_LOGI(TAG, "PPG AGC: LED Red 0x%02X->0x%02X (DC=%" PRIu32 ") | IR 0x%02X->0x%02X (DC=%" PRIu32 ")",
                 s_led_red_pa, next_red, mean_red, s_led_ir_pa, next_ir, mean_ir);
        s_led_red_pa = next_red;
        s_led_ir_pa  = next_ir;
        atomic_store(&s_pub_led_red_pa, s_led_red_pa);
        atomic_store(&s_pub_led_ir_pa, s_led_ir_pa);
        s_agc_cooldown = 2U; /* Allow 1.0s settling before next AGC evaluation */
    }
}

bool kx_pipeline_has_acc_sensor(void)  { return atomic_load(&s_has_acc); }
bool kx_pipeline_has_ppg_sensor(void)  { return atomic_load(&s_has_ppg); }
bool kx_pipeline_has_temp_sensor(void) { return atomic_load(&s_has_temp); }

static void IRAM_ATTR ppg_isr_handler(void *arg) {
    (void)arg;
    /* Disable pin interrupt until sensor_acq_task drains FIFO (prevents level-ISR storm in Light Sleep) */
    gpio_intr_disable(KX_PIN_PPG_INT);
    BaseType_t hp_woken = pdFALSE;
    if (s_acq_task) {
        xTaskNotifyFromISR(s_acq_task, NOTIFY_BIT_PPG, eSetBits, &hp_woken);
    }
    if (hp_woken == pdTRUE) portYIELD_FROM_ISR();
}

static void IRAM_ATTR acc_isr_handler(void *arg) {
    (void)arg;
    gpio_intr_disable(KX_PIN_ACC_INT1);
    BaseType_t hp_woken = pdFALSE;
    if (s_acq_task) {
        xTaskNotifyFromISR(s_acq_task, NOTIFY_BIT_ACC, eSetBits, &hp_woken);
    }
    if (hp_woken == pdTRUE) portYIELD_FROM_ISR();
}

static void IRAM_ATTR temp_isr_handler(void *arg) {
    (void)arg;
    gpio_intr_disable(KX_PIN_TEMP_ALERT);
    BaseType_t hp_woken = pdFALSE;
    if (s_acq_task) {
        xTaskNotifyFromISR(s_acq_task, NOTIFY_BIT_TEMP_READ, eSetBits, &hp_woken);
    }
    if (hp_woken == pdTRUE) portYIELD_FROM_ISR();
}

/**
 * One-shot watchdog fallback timer for MAX30102 FIFO drain when GPIO6 (PPG_INT) is silent
 * (e.g., FPC pin 7 or R3 pull-up open). Reset on every real PPG_INT so ZERO extra wakeups
 * occur in Light Sleep when hardware interrupt works normally.
 */
static void ppg_fallback_timer_cb(void *arg) {
    (void)arg;
    if (s_acq_task == NULL || !atomic_load(&s_has_ppg)) return;
    xTaskNotify(s_acq_task, NOTIFY_BIT_PPG_POLL, eSetBits);
}

static void arm_ppg_fallback_timer_us(uint64_t delay_us) {
    if (s_ppg_fallback_timer != NULL) {
        esp_timer_stop(s_ppg_fallback_timer);
        esp_timer_start_once(s_ppg_fallback_timer, delay_us);
    }
}

static void temp_poll_timer_cb(void *arg) {
    (void)arg;
    if (s_acq_task == NULL || !atomic_load(&s_has_temp)) return;
    xTaskNotify(s_acq_task, NOTIFY_BIT_TEMP_POLL, eSetBits);
}

static void arm_temp_poll_timer_us(uint64_t delay_us) {
    if (s_temp_poll_timer != NULL) {
        esp_timer_stop(s_temp_poll_timer);
        esp_timer_start_once(s_temp_poll_timer, delay_us);
    }
}

static void stop_temp_poll_timer(void) {
    if (s_temp_poll_timer != NULL) {
        esp_timer_stop(s_temp_poll_timer);
    }
}

static void wear_probe_timer_cb(void *arg) {
    (void)arg;
    if (s_acq_task == NULL || !atomic_load(&s_has_ppg)) return;
    xTaskNotify(s_acq_task, NOTIFY_BIT_WEAR_PROBE, eSetBits);
}

static void arm_wear_probe_timer_us(uint64_t delay_us) {
    if (s_wear_probe_timer != NULL) {
        esp_timer_stop(s_wear_probe_timer);
        esp_timer_start_once(s_wear_probe_timer, delay_us);
    }
}

static void stop_wear_probe_timer(void) {
    if (s_wear_probe_timer != NULL) {
        esp_timer_stop(s_wear_probe_timer);
    }
}

/**
 * Apply hardware sensor isolation for dedicated UI Tab 2 measurement modes.
 * Always executed inside sensor_acq_task (Single-Owner I2C0).
 */
static void apply_meas_mode_hw(kx_meas_mode_t mode) {
    if (s_acq_sleep_mode || s_isolate_mode != 0U) {
        return;
    }

    if (mode == KX_MEAS_MODE_TEMP) {
        ESP_LOGI(TAG, "MeasMode -> BODY_TEMP (TMP117 4Hz AVG8/250ms, MAX30102 SHDN + Low-Duty IR Wear Probe)");
        s_ppg_paused_for_temp = true;
        if (s_ppg_fallback_timer != NULL) {
            esp_timer_stop(s_ppg_fallback_timer);
        }
        if (atomic_load(&s_has_ppg)) {
            gpio_intr_disable(KX_PIN_PPG_INT);
            (void)kx_max30102_set_shutdown(true);
            /* Run first IR proximity check promptly (40 ms) to verify wrist contact */
            arm_wear_probe_timer_us(40000ULL);
        }
        if (atomic_load(&s_has_temp)) {
            (void)kx_tmp117_start_continuous(KX_TMP117_AVG_8, KX_TMP117_CONV_250MS);
            gpio_intr_enable(KX_PIN_TEMP_ALERT);
            /* AVG_8 completes in ~125 ms -> poll first reading right away at 150 ms */
            arm_temp_poll_timer_us(150000ULL);
        }
    } else {
        stop_temp_poll_timer();
        stop_wear_probe_timer();
        if (atomic_load(&s_has_temp)) {
            (void)kx_tmp117_shutdown();
        }
        if (s_ppg_paused_for_temp) {
            s_ppg_paused_for_temp = false;
            if (atomic_load(&s_has_ppg)) {
                (void)kx_max30102_config_sleep_fifo(s_led_red_pa, s_led_ir_pa);
                s_agc_cooldown = 1U;
                gpio_intr_enable(KX_PIN_PPG_INT);
                arm_ppg_fallback_timer_us(1500000ULL);
            }
        }
        if (mode == KX_MEAS_MODE_SPO2) {
            ESP_LOGI(TAG, "MeasMode -> LIVE_SPO2 (High-SNR balanced Red/IR AGC target=155k, TMP117 SHDN)");
            s_agc_cooldown = 0U;
            s_agc_oob_cnt = 1U; /* React quickly on next PPG batch */
        } else if (mode == KX_MEAS_MODE_HR) {
            ESP_LOGI(TAG, "MeasMode -> LIVE_HR (MAX30102 + LIS2DW12 active, TMP117 SHDN)");
        } else {
            ESP_LOGI(TAG, "MeasMode -> NORMAL");
        }
    }
}

static void configure_sensor_light_sleep_wakeup(bool enable) {
#if CONFIG_KX_PM_LIGHT_SLEEP
    if (atomic_load(&s_has_ppg)) {
        if (enable) {
            gpio_wakeup_enable(KX_PIN_PPG_INT, GPIO_INTR_LOW_LEVEL);
        } else {
            gpio_wakeup_disable(KX_PIN_PPG_INT);
            gpio_set_intr_type(KX_PIN_PPG_INT, GPIO_INTR_NEGEDGE);
        }
        gpio_intr_enable(KX_PIN_PPG_INT);
    }
    if (atomic_load(&s_has_acc)) {
        if (enable) {
            gpio_wakeup_enable(KX_PIN_ACC_INT1, GPIO_INTR_HIGH_LEVEL);
        } else {
            gpio_wakeup_disable(KX_PIN_ACC_INT1);
            gpio_set_intr_type(KX_PIN_ACC_INT1, GPIO_INTR_POSEDGE);
        }
        gpio_intr_enable(KX_PIN_ACC_INT1);
    }
    if (atomic_load(&s_has_temp)) {
        if (enable) {
            gpio_wakeup_enable(KX_PIN_TEMP_ALERT, GPIO_INTR_LOW_LEVEL);
        } else {
            gpio_wakeup_disable(KX_PIN_TEMP_ALERT);
            gpio_set_intr_type(KX_PIN_TEMP_ALERT, GPIO_INTR_NEGEDGE);
        }
        gpio_intr_enable(KX_PIN_TEMP_ALERT);
    }
#else
    (void)enable;
#endif
}

static void init_hw_sensors_single_owner(void) {
    i2c_master_bus_handle_t bus = kx_board_i2c0_get_bus();
    if (bus == NULL) {
        ESP_LOGE(TAG, "I2C0 bus handle is NULL");
        return;
    }

    esp_err_t e1 = kx_lis2dw12_init(bus);
    esp_err_t e2 = kx_max30102_init(bus);
    esp_err_t e3 = kx_tmp117_init(bus);

    bool has_acc  = (e1 == ESP_OK);
    bool has_ppg  = (e2 == ESP_OK);
    bool has_temp = (e3 == ESP_OK);

    atomic_store(&s_has_acc, has_acc);
    atomic_store(&s_has_ppg, has_ppg);
    atomic_store(&s_has_temp, has_temp);
    kx_sys_fsm_set_acc_present(has_acc);

    ESP_LOGI(TAG, "I2C0 sensors init: LIS2DW12=%s | MAX30102=%s | TMP117=%s",
             has_acc ? "OK" : "ABSENT (bypassed)",
             has_ppg ? "OK" : "ABSENT (bypassed)",
             has_temp ? "OK" : "ABSENT (bypassed)");

    if (!has_acc) {
        ESP_LOGW(TAG, "LIS2DW12 not detected -> running in PPG+TEMP degraded mode (ACC=0, EXT1 Deep Sleep disabled)");
    }

    /* In ACTIVE_UI: ACC FIFO watermark=12 (~0.48s @ 25Hz) aligns with 0.5s PPG for responsive ACC fusion.
     * In SLEEP_MONITORING: switches to watermark=25 (1.0s @ 25Hz) to minimize Light Sleep wakeups. */
    if (has_acc)  kx_lis2dw12_config_sleep_fifo(12);
    if (has_ppg) {
        s_led_red_pa = PPG_AGC_IDLE_PA;
        s_led_ir_pa  = PPG_AGC_IDLE_PA;
        atomic_store(&s_pub_led_red_pa, s_led_red_pa);
        atomic_store(&s_pub_led_ir_pa, s_led_ir_pa);
        kx_max30102_config_sleep_fifo(s_led_red_pa, s_led_ir_pa);
    }

    esp_err_t isr_err = kx_board_ensure_gpio_isr_service();
    if (isr_err != ESP_OK) {
        ESP_LOGW(TAG, "kx_board_ensure_gpio_isr_service returned %s", esp_err_to_name(isr_err));
    }

    /* Configure interrupts ONLY for sensors that initialized successfully */
    if (has_ppg) {
        gpio_config_t int_ppg = {
            .pin_bit_mask = (1ULL << KX_PIN_PPG_INT),
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
            .intr_type = GPIO_INTR_NEGEDGE,
        };
        gpio_config(&int_ppg);
        gpio_isr_handler_add(KX_PIN_PPG_INT, ppg_isr_handler, NULL);

        /* Start one-shot 1500 ms fallback FIFO drain timer in case GPIO6 PPG_INT does not fire */
        esp_timer_create_args_t t_args = {
            .callback = ppg_fallback_timer_cb,
            .name = "kx_ppg_poll",
        };
        if (esp_timer_create(&t_args, &s_ppg_fallback_timer) == ESP_OK) {
            arm_ppg_fallback_timer_us(1500000ULL);
        }

        esp_timer_create_args_t wp_args = {
            .callback = wear_probe_timer_cb,
            .name = "kx_wear_prb",
        };
        (void)esp_timer_create(&wp_args, &s_wear_probe_timer);
    }

    if (has_temp) {
        gpio_config_t int_temp = {
            .pin_bit_mask = (1ULL << KX_PIN_TEMP_ALERT),
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
            .intr_type = GPIO_INTR_NEGEDGE,
        };
        gpio_config(&int_temp);
        gpio_isr_handler_add(KX_PIN_TEMP_ALERT, temp_isr_handler, NULL);

        esp_timer_create_args_t tt_args = {
            .callback = temp_poll_timer_cb,
            .name = "kx_tmp_poll",
        };
        (void)esp_timer_create(&tt_args, &s_temp_poll_timer);
    }

    if (has_acc) {
        gpio_config_t int_high = {
            .pin_bit_mask = (1ULL << KX_PIN_ACC_INT1),
            .mode = GPIO_MODE_INPUT,
            .pull_down_en = GPIO_PULLDOWN_ENABLE,
            .intr_type = GPIO_INTR_POSEDGE,
        };
        gpio_config(&int_high);
        gpio_isr_handler_add(KX_PIN_ACC_INT1, acc_isr_handler, NULL);
    }
}
#endif

QueueHandle_t kx_pipeline_get_sensor_queue(void) {
    return s_sensor_queue;
}

void kx_pipeline_request_temp_trigger(void) {
    if (s_acq_task != NULL) {
        xTaskNotify(s_acq_task, NOTIFY_BIT_TEMP_TRIG, eSetBits);
    }
}

void kx_pipeline_request_temp_read(void) {
    if (s_acq_task != NULL) {
        xTaskNotify(s_acq_task, NOTIFY_BIT_TEMP_READ, eSetBits);
    }
}

static void on_state_changed(void *handler_arg, esp_event_base_t base,
                             int32_t id, void *event_data) {
    (void)handler_arg;
    (void)base;
    if (s_acq_task == NULL) return;
    if (id == KX_EVT_SESSION_START) {
        xTaskNotify(s_acq_task, NOTIFY_BIT_SESSION_START, eSetBits);
        return;
    }
    if (id == KX_EVT_SENSOR_ISOLATE_CYCLE) {
        xTaskNotify(s_acq_task, NOTIFY_BIT_ISOLATE_CYCLE, eSetBits);
        return;
    }
    if (event_data == NULL) return;
    const kx_state_change_evt_t *evt = (const kx_state_change_evt_t *)event_data;
    if (evt->new_state == KX_STATE_SLEEP_MONITORING) {
        xTaskNotify(s_acq_task, NOTIFY_BIT_MODE_SLEEP, eSetBits);
    } else if (evt->new_state == KX_STATE_OFF_WRIST_DEEP_SLEEP) {
        xTaskNotify(s_acq_task, NOTIFY_BIT_MODE_DEEP, eSetBits);
    } else if (evt->old_state == KX_STATE_SLEEP_MONITORING || evt->new_state == KX_STATE_ACTIVE_UI) {
        xTaskNotify(s_acq_task, NOTIFY_BIT_MODE_ACTIVE, eSetBits);
    }
}

static void sensor_acq_task(void *arg) {
    (void)arg;
    ESP_LOGI(TAG, "sensor_acq_task running on Core %d (Prio %u) | Mode=%s",
             xPortGetCoreID(), (unsigned)uxTaskPriorityGet(NULL),
#if CONFIG_KX_MOCK_MODE
             "MOCK_SOURCE"
#else
             "I2C_NUM_0_HW"
#endif
    );

#if CONFIG_KX_MOCK_MODE
    kx_mock_source_init();
    esp_timer_create_args_t t_args = {.callback = mock_tick_cb, .name = "kx_mock_500ms"};
    esp_timer_create(&t_args, &s_mock_tick_timer);
    esp_timer_start_periodic(s_mock_tick_timer, 500000LL); /* 0.5 s FIFO cadence */
#else
    init_hw_sensors_single_owner();
#endif

    kx_sensor_batch_t batch = {0};
    uint32_t bits = 0;

    while (1) {
        /* Strictly Tickless-Safe: blocks indefinitely until hardware ISR or fallback timer fires */
        if (xTaskNotifyWait(0, ULONG_MAX, &bits, portMAX_DELAY) != pdTRUE) {
            continue;
        }

#if CONFIG_PM_ENABLE
        if (s_apb_lock != NULL) esp_pm_lock_acquire(s_apb_lock);
#endif

        if (bits & NOTIFY_BIT_SESSION_START) {
            atomic_store(&s_meas_mode, (int)KX_MEAS_MODE_NORMAL);
#if CONFIG_KX_MOCK_MODE
            kx_mock_source_reset_session();
#else
            s_acq_sleep_mode = true;
            s_ppg_paused_for_temp = false;
            stop_temp_poll_timer();
            stop_wear_probe_timer();
            if (atomic_load(&s_has_acc))  kx_lis2dw12_config_sleep_fifo(25);
            if (atomic_load(&s_has_ppg)) {
                if (s_led_red_pa > PPG_AGC_MAX_PA_SLEEP) s_led_red_pa = PPG_AGC_MAX_PA_SLEEP;
                if (s_led_ir_pa  > PPG_AGC_MAX_PA_SLEEP) s_led_ir_pa  = PPG_AGC_MAX_PA_SLEEP;
                atomic_store(&s_pub_led_red_pa, s_led_red_pa);
                atomic_store(&s_pub_led_ir_pa, s_led_ir_pa);
                kx_max30102_config_sleep_fifo(s_led_red_pa, s_led_ir_pa);
                s_agc_cooldown = 2U;
                gpio_intr_enable(KX_PIN_PPG_INT);
                arm_ppg_fallback_timer_us(1500000ULL);
            }
            if (atomic_load(&s_has_temp)) kx_tmp117_shutdown();
#endif
        }

        if (bits & NOTIFY_BIT_MODE_SLEEP) {
            atomic_store(&s_meas_mode, (int)KX_MEAS_MODE_NORMAL);
#if !CONFIG_KX_MOCK_MODE
            s_acq_sleep_mode = true;
            if (s_ppg_paused_for_temp) {
                s_ppg_paused_for_temp = false;
                stop_temp_poll_timer();
                stop_wear_probe_timer();
                if (atomic_load(&s_has_ppg)) {
                    (void)kx_max30102_config_sleep_fifo(s_led_red_pa, s_led_ir_pa);
                }
            }
            if (atomic_load(&s_has_acc)) kx_lis2dw12_config_sleep_fifo(25);
            configure_sensor_light_sleep_wakeup(true);
#endif
        }

        if (bits & NOTIFY_BIT_MODE_ACTIVE) {
#if !CONFIG_KX_MOCK_MODE
            s_acq_sleep_mode = false;
            if (atomic_load(&s_has_acc)) kx_lis2dw12_config_sleep_fifo(12);
            configure_sensor_light_sleep_wakeup(false);
#endif
        }

        if (bits & NOTIFY_BIT_MEAS_MODE) {
#if !CONFIG_KX_MOCK_MODE
            apply_meas_mode_hw((kx_meas_mode_t)atomic_load(&s_meas_mode));
#endif
        }

        if (bits & NOTIFY_BIT_MODE_DEEP) {
            atomic_store(&s_meas_mode, (int)KX_MEAS_MODE_NORMAL);
#if !CONFIG_KX_MOCK_MODE
            s_ppg_paused_for_temp = false;
            stop_temp_poll_timer();
            stop_wear_probe_timer();
            if (s_ppg_fallback_timer != NULL) {
                esp_timer_stop(s_ppg_fallback_timer);
            }
            configure_sensor_light_sleep_wakeup(false);
            if (atomic_load(&s_has_ppg))  kx_max30102_set_shutdown(true);
            if (atomic_load(&s_has_temp)) kx_tmp117_shutdown();
            if (atomic_load(&s_has_acc))  kx_lis2dw12_config_wake_on_motion(6);
#endif
            kx_sys_fsm_ack_deep_sleep_pipeline();
        }

        if (bits & NOTIFY_BIT_ISOLATE_CYCLE) {
#if !CONFIG_KX_MOCK_MODE
            s_isolate_mode = (uint8_t)((s_isolate_mode + 1U) % 3U);
            if (s_isolate_mode == 1U) {
                stop_wear_probe_timer();
                if (s_ppg_fallback_timer != NULL) esp_timer_stop(s_ppg_fallback_timer);
                if (atomic_load(&s_has_ppg)) {
                    gpio_intr_disable(KX_PIN_PPG_INT);
                    (void)kx_max30102_set_shutdown(true);
                }
                ESP_LOGW(TAG, "[ISOLATE 1/2] MAX30102 SHUTDOWN (LEDs 0mA) | LIS2DW12 still ON -> Test touch now!");
            } else if (s_isolate_mode == 2U) {
                stop_wear_probe_timer();
                if (s_ppg_fallback_timer != NULL) esp_timer_stop(s_ppg_fallback_timer);
                if (atomic_load(&s_has_ppg)) {
                    gpio_intr_disable(KX_PIN_PPG_INT);
                    (void)kx_max30102_set_shutdown(true);
                }
                if (atomic_load(&s_has_acc)) {
                    gpio_intr_disable(KX_PIN_ACC_INT1);
                    (void)kx_lis2dw12_power_down();
                }
                if (atomic_load(&s_has_temp)) {
                    gpio_intr_disable(KX_PIN_TEMP_ALERT);
                    (void)kx_tmp117_shutdown();
                }
                ESP_LOGW(TAG, "[ISOLATE 2/2] ALL I2C0 SENSORS POWERED DOWN (I2C0 100%% silent) -> Test touch now!");
            } else {
                if (atomic_load(&s_has_acc)) {
                    (void)kx_lis2dw12_config_sleep_fifo(s_acq_sleep_mode ? 25 : 12);
                    gpio_intr_enable(KX_PIN_ACC_INT1);
                }
                if (atomic_load(&s_has_ppg)) {
                    (void)kx_max30102_config_sleep_fifo(s_led_red_pa, s_led_ir_pa);
                    gpio_intr_enable(KX_PIN_PPG_INT);
                    arm_ppg_fallback_timer_us(1500000ULL);
                }
                if (atomic_load(&s_has_temp)) {
                    gpio_intr_enable(KX_PIN_TEMP_ALERT);
                }
                ESP_LOGI(TAG, "[ISOLATE 0/2] NORMAL mode restored (all I2C0 sensors active)");
            }
#endif
        }

        if (bits & (NOTIFY_BIT_PPG | NOTIFY_BIT_PPG_POLL)) {
#if CONFIG_KX_MOCK_MODE
            if (kx_mock_source_read_ppg_batch(&batch, 25) == ESP_OK) {
                xQueueSend(s_sensor_queue, &batch, 0);
            }
#else
            if (atomic_load(&s_has_ppg) && s_isolate_mode == 0U && !s_ppg_paused_for_temp) {
                if (bits & NOTIFY_BIT_PPG) {
                    s_ppg_fallback_logged = false;
                    /* Real hardware ISR alive -> push fallback deadline out 1.5s (0 extra wakeups) */
                    arm_ppg_fallback_timer_us(1500000ULL);
                } else {
                    if (!s_ppg_fallback_logged) {
                        s_ppg_fallback_logged = true;
                        ESP_LOGW(TAG, "PPG_INT (GPIO6) silent >1.5s -> draining MAX30102 FIFO via 500ms timer fallback");
                    }
                    arm_ppg_fallback_timer_us(500000ULL);
                }
                batch.type = KX_BATCH_PPG;
                batch.timestamp_us = esp_timer_get_time();
                batch.flags = 0U;
                esp_err_t err = kx_max30102_read_fifo(batch.data.ppg, KX_MAX_BATCH_SAMPLES, &batch.count);
                if (err != ESP_OK) {
                    ESP_LOGW(TAG, "MAX30102 read error (%s) -> recovering I2C0", esp_err_to_name(err));
                    kx_board_i2c0_recover();
                } else if (batch.count > 0) {
                    if (kx_max30102_last_alc_ovf()) {
                        batch.flags |= KX_BATCH_FLAG_ALC_OVF;
                    }
                    run_ppg_dual_agc(batch.data.ppg, batch.count);
                    xQueueSend(s_sensor_queue, &batch, 0);
                }
                /* Re-enable PPG_INT ONLY after FIFO/status register has been cleared over I2C */
                gpio_intr_enable(KX_PIN_PPG_INT);
            }
#endif
        }

        if (bits & NOTIFY_BIT_ACC) {
#if CONFIG_KX_MOCK_MODE
            if (kx_mock_source_read_acc_batch(&batch, 25) == ESP_OK) {
                xQueueSend(s_sensor_queue, &batch, 0);
            }
#else
            if (atomic_load(&s_has_acc) && s_isolate_mode < 2U) {
                batch.type = KX_BATCH_ACC;
                batch.timestamp_us = esp_timer_get_time();
                esp_err_t err = kx_lis2dw12_read_fifo(batch.data.acc, KX_MAX_BATCH_SAMPLES, &batch.count);
                if (err != ESP_OK) {
                    ESP_LOGW(TAG, "LIS2DW12 read error (%s) -> recovering I2C0", esp_err_to_name(err));
                    kx_board_i2c0_recover();
                } else if (batch.count > 0) {
                    xQueueSend(s_sensor_queue, &batch, 0);
                }
                /* Re-enable ACC_INT1 ONLY after FIFO watermark has been drained over I2C */
                gpio_intr_enable(KX_PIN_ACC_INT1);
            }
#endif
        }

        if (bits & NOTIFY_BIT_TEMP_TRIG) {
#if !CONFIG_KX_MOCK_MODE
            if (atomic_load(&s_has_temp) && s_isolate_mode < 2U) {
                if (kx_tmp117_trigger_oneshot() != ESP_OK) {
                    kx_board_i2c0_recover();
                }
            }
#endif
        }

        if (bits & (NOTIFY_BIT_TEMP_READ | NOTIFY_BIT_TEMP_POLL)) {
#if CONFIG_KX_MOCK_MODE
            if (kx_mock_source_read_temp_batch(&batch) == ESP_OK) {
                xQueueSend(s_sensor_queue, &batch, 0);
            }
#else
            if (atomic_load(&s_has_temp) && s_isolate_mode < 2U) {
                float tc = 0.0f;
                if (kx_tmp117_read_temp_c(&tc) == ESP_OK) {
                    batch.type = KX_BATCH_TEMP;
                    batch.timestamp_us = esp_timer_get_time();
                    batch.count = 1;
                    batch.data.temp_c = tc;
                    xQueueSend(s_sensor_queue, &batch, 0);
                } else {
                    kx_board_i2c0_recover();
                }
                /* Re-enable TEMP_ALERT after reading TEMP_RESULT (clears Data_Ready alert) */
                gpio_intr_enable(KX_PIN_TEMP_ALERT);
                if ((kx_meas_mode_t)atomic_load(&s_meas_mode) == KX_MEAS_MODE_TEMP && !s_acq_sleep_mode) {
                    /* 4 Hz live TMP117 cadence: 450 ms watchdog when ISR alive, 250 ms fallback poll */
                    arm_temp_poll_timer_us((bits & NOTIFY_BIT_TEMP_READ) ? 450000ULL : 250000ULL);
                }
            }
#endif
        }

        if (bits & NOTIFY_BIT_WEAR_PROBE) {
#if CONFIG_KX_MOCK_MODE
            if ((kx_meas_mode_t)atomic_load(&s_meas_mode) == KX_MEAS_MODE_TEMP) {
                batch.type = KX_BATCH_WEAR_PROBE;
                batch.timestamp_us = esp_timer_get_time();
                batch.count = 1;
                batch.data.wear_ir_raw = 95000UL; /* Mock mode simulates on-wrist contact */
                xQueueSend(s_sensor_queue, &batch, 0);
            }
#else
            if ((kx_meas_mode_t)atomic_load(&s_meas_mode) == KX_MEAS_MODE_TEMP &&
                !s_acq_sleep_mode && s_isolate_mode == 0U && atomic_load(&s_has_ppg)) {
                uint32_t ir_raw = 0U;
                esp_err_t perr = kx_max30102_probe_ir_wearing(PPG_AGC_IDLE_PA, &ir_raw);
                if (perr != ESP_OK && perr != ESP_ERR_TIMEOUT) {
                    ESP_LOGW(TAG, "MAX30102 wear probe error (%s) -> recovering I2C0", esp_err_to_name(perr));
                    kx_board_i2c0_recover();
                } else if (perr == ESP_OK) {
                    batch.type = KX_BATCH_WEAR_PROBE;
                    batch.timestamp_us = esp_timer_get_time();
                    batch.count = 1;
                    batch.data.wear_ir_raw = ir_raw;
                    xQueueSend(s_sensor_queue, &batch, 0);
                }
                /* Check faster (1s) when off-wrist so putting watch on responds immediately;
                 * check every 2s when on-wrist (~0.08% effective LED duty -> ~0.02 mW heat). */
                arm_wear_probe_timer_us((ir_raw >= 20000UL) ? 2000000ULL : 1000000ULL);
            }
#endif
        }

#if CONFIG_PM_ENABLE
        if (s_apb_lock != NULL) esp_pm_lock_release(s_apb_lock);
#endif
    }
}

/* Declared in kx_dsp_epoch_task.c */
extern esp_err_t kx_dsp_epoch_task_init(void);
extern esp_err_t kx_dsp_epoch_task_start(void);

esp_err_t kx_pipeline_init(void) {
    /* Sensor queue in internal RAM (12 slots * ~272 B ~= 3.3 KB) */
    s_sensor_queue = xQueueCreate(12, sizeof(kx_sensor_batch_t));
    if (s_sensor_queue == NULL) return ESP_ERR_NO_MEM;

#if CONFIG_PM_ENABLE
    esp_pm_lock_create(ESP_PM_APB_FREQ_MAX, 0, "kx_acq_i2c0", &s_apb_lock);
#endif

    esp_event_handler_register_with(kx_events_get_loop(), KX_EVENTS, KX_EVT_STATE_CHANGED,
                                    on_state_changed, NULL);
    esp_event_handler_register_with(kx_events_get_loop(), KX_EVENTS, KX_EVT_SESSION_START,
                                    on_state_changed, NULL);
    esp_event_handler_register_with(kx_events_get_loop(), KX_EVENTS, KX_EVT_SENSOR_ISOLATE_CYCLE,
                                    on_state_changed, NULL);
    return kx_dsp_epoch_task_init();
}

esp_err_t kx_pipeline_start(void) {
    /* Core 0, Priority 7 (highest), Stack 5 KB (headroom for I2C0 recovery + logging) */
    BaseType_t ok = xTaskCreatePinnedToCore(sensor_acq_task, "sensor_acq_task", 5120, NULL, 7, &s_acq_task, 0);
    if (ok != pdPASS) return ESP_ERR_NO_MEM;
    return kx_dsp_epoch_task_start();
}
