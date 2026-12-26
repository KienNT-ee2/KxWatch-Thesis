#include "kx_buzzer_hotkey.h"

#include <stdatomic.h>
#include <stdbool.h>

#include "board_pins.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "kx_board.h"

static const char *TAG = "kx_buz_key";

#define BUZ_LEDC_TIMER      LEDC_TIMER_1
#define BUZ_LEDC_MODE       LEDC_LOW_SPEED_MODE
#define BUZ_LEDC_CHANNEL    LEDC_CHANNEL_1

#if CONFIG_KX_MOCK_MODE
/* On bare ESP32-S3-N16R8 dev kit, use physical BOOT button (GPIO0) as Hotkey! */
#define ACTIVE_HOTKEY_PIN   KX_PIN_BOOT_BTN
#else
#define ACTIVE_HOTKEY_PIN   KX_PIN_BTN_HOTKEY
#endif

static bool s_buzzer_inited = false;
static kx_hotkey_cb_t s_cb = NULL;
static void *s_cb_ctx = NULL;
/* FreeRTOS timer is ISR-safe via xTimerStartFromISR() — unlike esp_timer_start_periodic()! */
static TimerHandle_t s_poll_timer = NULL;

static bool s_pressed = false;
static int64_t s_press_start_us = 0;
static bool s_hold5_fired = false;
static uint8_t s_click_count = 0;
static int64_t s_last_release_us = 0;
static volatile bool s_isr_edge_pending = false;
static volatile int64_t s_isr_edge_us = 0;
static atomic_uint_fast32_t s_hotkey_isr_cnt = 0;

esp_err_t kx_buzzer_init(void) {
    if (s_buzzer_inited) return ESP_OK;

    ledc_timer_config_t t_cfg = {
        .speed_mode = BUZ_LEDC_MODE,
        .timer_num = BUZ_LEDC_TIMER,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .freq_hz = KX_BUZZER_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    esp_err_t err = ledc_timer_config(&t_cfg);
    if (err != ESP_OK) return err;

    ledc_channel_config_t c_cfg = {
        .gpio_num = KX_PIN_BUZZER,
        .speed_mode = BUZ_LEDC_MODE,
        .channel = BUZ_LEDC_CHANNEL,
        .timer_sel = BUZ_LEDC_TIMER,
        .duty = 0,
        .hpoint = 0,
    };
    err = ledc_channel_config(&c_cfg);
    if (err == ESP_OK) {
        /* Pause LEDC timer when silent so APB clock is not kept active in Light Sleep */
        ledc_stop(BUZ_LEDC_MODE, BUZ_LEDC_CHANNEL, 0);
        ledc_timer_pause(BUZ_LEDC_MODE, BUZ_LEDC_TIMER);
        s_buzzer_inited = true;
    }
    return err;
}

esp_err_t kx_buzzer_beep(uint32_t freq_hz, uint32_t duration_ms) {
    if (!s_buzzer_inited) {
        kx_buzzer_init();
    }
#if CONFIG_KX_MOCK_MODE
    ESP_LOGI(TAG, "[BUZZER] Beep %u Hz for %u ms (blanking window active)",
             (unsigned)freq_hz, (unsigned)duration_ms);
#endif
    ledc_timer_resume(BUZ_LEDC_MODE, BUZ_LEDC_TIMER);
    if (freq_hz > 0) {
        ledc_set_freq(BUZ_LEDC_MODE, BUZ_LEDC_TIMER, freq_hz);
    }
    ledc_set_duty(BUZ_LEDC_MODE, BUZ_LEDC_CHANNEL, 512); /* 50% duty */
    ledc_update_duty(BUZ_LEDC_MODE, BUZ_LEDC_CHANNEL);
    vTaskDelay(pdMS_TO_TICKS(duration_ms));
    ledc_stop(BUZ_LEDC_MODE, BUZ_LEDC_CHANNEL, 0);
    ledc_timer_pause(BUZ_LEDC_MODE, BUZ_LEDC_TIMER);
    return ESP_OK;
}

static void stop_poll_and_rearm_gpio_intr(void) {
    if (s_poll_timer != NULL) {
        xTimerStop(s_poll_timer, 0);
    }
    /* Re-enable GPIO interrupt only once polling ends (safe for both EDGE & Light-Sleep LEVEL) */
    gpio_intr_enable(ACTIVE_HOTKEY_PIN);
}

/* Tickless-Safe FreeRTOS timer: ONLY runs while button is held or waiting for multi-click window.
 * CRITICAL: Zero ESP_LOGI/printf calls inside Tmr Svc callback to guarantee stack safety! */
static void hotkey_timer_cb(TimerHandle_t xTimer) {
    (void)xTimer;
    int level = gpio_get_level(ACTIVE_HOTKEY_PIN);
    int64_t now = esp_timer_get_time();

    bool edge_pending = s_isr_edge_pending;
    int64_t edge_us = s_isr_edge_us;
    if (edge_pending) {
        s_isr_edge_pending = false;
    }

    if (level == 0) { /* Pressed (Active LOW) */
        if (!s_pressed) {
            s_pressed = true;
            s_press_start_us = (edge_pending && edge_us > 0 && edge_us <= now) ? edge_us : now;
            s_hold5_fired = false;
        } else {
            int64_t held_ms = (now - s_press_start_us) / 1000LL;
            /* Fire SOS immediately at 5.0 s; defer HOLD_2S until release so 5s hold never toggles sleep! */
            if (!s_hold5_fired && held_ms >= 5000) {
                s_hold5_fired = true;
                s_click_count = 0;
                if (s_cb) s_cb(KX_HOTKEY_HOLD_5S, s_cb_ctx);
            }
        }
        return;
    }

    /* Fast tap that started on ISR falling edge and already released before first 15ms poll tick */
    if (!s_pressed && edge_pending && edge_us > 0) {
        s_click_count++;
        s_last_release_us = now;
        if (s_click_count >= 3) {
            s_click_count = 0;
            stop_poll_and_rearm_gpio_intr();
            if (s_cb) s_cb(KX_HOTKEY_TRIPLE_CLICK, s_cb_ctx);
            return;
        }
    }

    /* Released */
    if (s_pressed) {
        int64_t held_ms = (now - s_press_start_us) / 1000LL;
        s_pressed = false;
        if (s_hold5_fired) {
            s_click_count = 0;
            stop_poll_and_rearm_gpio_intr();
            return;
        }
        if (held_ms >= 1500) {
            s_click_count = 0;
            stop_poll_and_rearm_gpio_intr();
            if (s_cb) s_cb(KX_HOTKEY_HOLD_2S, s_cb_ctx);
            return;
        }
        if (held_ms >= 20 && held_ms < 1000) {
            s_click_count++;
            s_last_release_us = now;
            if (s_click_count >= 3) {
                s_click_count = 0;
                stop_poll_and_rearm_gpio_intr();
                if (s_cb) s_cb(KX_HOTKEY_TRIPLE_CLICK, s_cb_ctx);
                return;
            }
        } else {
            /* Brief guard zone (1.0s..1.5s): ignore accidental ambiguous press */
            s_click_count = 0;
            stop_poll_and_rearm_gpio_intr();
            return;
        }
    }

    /* Check multi-click timeout (400 ms) */
    if (s_click_count > 0 && (now - s_last_release_us) >= 400000LL) {
        uint8_t clicks = s_click_count;
        s_click_count = 0;
        stop_poll_and_rearm_gpio_intr();
        if (clicks < 3 && s_cb) {
            s_cb(KX_HOTKEY_SHORT_PRESS, s_cb_ctx);
        }
    } else if (s_click_count == 0) {
        stop_poll_and_rearm_gpio_intr();
    }
}

static void IRAM_ATTR hotkey_isr_handler(void *arg) {
    (void)arg;
    /* Disable GPIO interrupt immediately so Light-Sleep LEVEL wakeup cannot storm ISR */
    gpio_intr_disable(ACTIVE_HOTKEY_PIN);
    atomic_fetch_add_explicit(&s_hotkey_isr_cnt, 1U, memory_order_relaxed);
    s_isr_edge_us = esp_timer_get_time();
    s_isr_edge_pending = true;
    BaseType_t hp_woken = pdFALSE;
    if (s_poll_timer != NULL) {
        if (xTimerStartFromISR(s_poll_timer, &hp_woken) != pdPASS) {
            /* Never leave Hotkey permanently locked out if timer command queue was full */
            s_isr_edge_pending = false;
            gpio_intr_enable(ACTIVE_HOTKEY_PIN);
        }
    } else {
        gpio_intr_enable(ACTIVE_HOTKEY_PIN);
    }
    if (hp_woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

esp_err_t kx_hotkey_init(kx_hotkey_cb_t cb, void *user_ctx) {
    s_cb = cb;
    s_cb_ctx = user_ctx;

    /* Explicitly detach GPIO39 from JTAG MTCK IOMUX before configuring as GPIO input */
    gpio_reset_pin(ACTIVE_HOTKEY_PIN);

    gpio_config_t btn_cfg = {
        .pin_bit_mask = (1ULL << ACTIVE_HOTKEY_PIN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    esp_err_t err = gpio_config(&btn_cfg);
    if (err != ESP_OK) return err;

    if (s_poll_timer == NULL) {
        s_poll_timer = xTimerCreate("kx_hotkey_tmr", pdMS_TO_TICKS(15), pdTRUE, NULL, hotkey_timer_cb);
        if (s_poll_timer == NULL) return ESP_ERR_NO_MEM;
    }

    err = kx_board_ensure_gpio_isr_service();
    if (err != ESP_OK) {
        return err;
    }
    err = gpio_isr_handler_add(ACTIVE_HOTKEY_PIN, hotkey_isr_handler, NULL);
    if (err == ESP_OK) {
        int idle_lvl = gpio_get_level(ACTIVE_HOTKEY_PIN);
        ESP_LOGI(TAG, "Hotkey initialized on GPIO%d (%s) | idle_level=%d (expected 1)",
                 (int)ACTIVE_HOTKEY_PIN,
#if CONFIG_KX_MOCK_MODE
                 "DevKit BOOT button in MOCK_MODE",
#else
                 "PCB BTN_HOTKEY",
#endif
                 idle_lvl);
        if (idle_lvl == 0) {
            ESP_LOGW(TAG, "WARNING: GPIO%d is LOW at boot (check S4/R35/C23 for short to GND!)",
                     (int)ACTIVE_HOTKEY_PIN);
        }
    }
    return err;
}

uint32_t kx_hotkey_get_isr_count(void) {
    return (uint32_t)atomic_load_explicit(&s_hotkey_isr_cnt, memory_order_relaxed);
}

void kx_hotkey_set_light_sleep_wakeup(bool enable) {
    if (enable) {
        gpio_wakeup_enable(ACTIVE_HOTKEY_PIN, GPIO_INTR_LOW_LEVEL);
    } else {
        gpio_wakeup_disable(ACTIVE_HOTKEY_PIN);
        gpio_set_intr_type(ACTIVE_HOTKEY_PIN, GPIO_INTR_NEGEDGE);
        if (s_poll_timer == NULL || xTimerIsTimerActive(s_poll_timer) == pdFALSE) {
            gpio_intr_enable(ACTIVE_HOTKEY_PIN);
        }
    }
}
