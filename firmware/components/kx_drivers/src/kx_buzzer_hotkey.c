#include "kx_buzzer_hotkey.h"

#include <stdbool.h>

#include "board_pins.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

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
static esp_timer_handle_t s_poll_timer = NULL;

static bool s_pressed = false;
static int64_t s_press_start_us = 0;
static bool s_hold2_fired = false;
static bool s_hold5_fired = false;
static uint8_t s_click_count = 0;
static int64_t s_last_release_us = 0;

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
    if (freq_hz > 0) {
        ledc_set_freq(BUZ_LEDC_MODE, BUZ_LEDC_TIMER, freq_hz);
    }
    ledc_set_duty(BUZ_LEDC_MODE, BUZ_LEDC_CHANNEL, 512); /* 50% duty */
    ledc_update_duty(BUZ_LEDC_MODE, BUZ_LEDC_CHANNEL);
    vTaskDelay(pdMS_TO_TICKS(duration_ms));
    ledc_set_duty(BUZ_LEDC_MODE, BUZ_LEDC_CHANNEL, 0);
    ledc_update_duty(BUZ_LEDC_MODE, BUZ_LEDC_CHANNEL);
    return ESP_OK;
}

/* Tickless-Safe timer: ONLY runs while button is held or waiting for multi-click window */
static void hotkey_timer_cb(void *arg) {
    (void)arg;
    int level = gpio_get_level(ACTIVE_HOTKEY_PIN);
    int64_t now = esp_timer_get_time();

    if (level == 0) { /* Pressed (Active LOW) */
        if (!s_pressed) {
            s_pressed = true;
            s_press_start_us = now;
            s_hold2_fired = false;
            s_hold5_fired = false;
        } else {
            int64_t held_ms = (now - s_press_start_us) / 1000LL;
            if (!s_hold5_fired && held_ms >= 5000) {
                s_hold5_fired = true;
                s_click_count = 0;
                if (s_cb) s_cb(KX_HOTKEY_HOLD_5S, s_cb_ctx);
            } else if (!s_hold2_fired && held_ms >= 2000) {
                s_hold2_fired = true;
                s_click_count = 0;
                if (s_cb) s_cb(KX_HOTKEY_HOLD_2S, s_cb_ctx);
            }
        }
        return;
    }

    /* Released */
    if (s_pressed) {
        int64_t held_ms = (now - s_press_start_us) / 1000LL;
        s_pressed = false;
        if (!s_hold2_fired && !s_hold5_fired && held_ms >= 40 && held_ms < 800) {
            s_click_count++;
            s_last_release_us = now;
            if (s_click_count >= 3) {
                s_click_count = 0;
                esp_timer_stop(s_poll_timer);
                if (s_cb) s_cb(KX_HOTKEY_TRIPLE_CLICK, s_cb_ctx);
                return;
            }
        } else {
            s_click_count = 0;
            esp_timer_stop(s_poll_timer);
            return;
        }
    }

    /* Check multi-click timeout (450 ms) */
    if (s_click_count > 0 && (now - s_last_release_us) >= 450000LL) {
        uint8_t clicks = s_click_count;
        s_click_count = 0;
        esp_timer_stop(s_poll_timer);
        if (clicks < 3 && s_cb) {
            s_cb(KX_HOTKEY_SHORT_PRESS, s_cb_ctx);
        }
    } else if (s_click_count == 0) {
        esp_timer_stop(s_poll_timer);
    }
}

static void IRAM_ATTR hotkey_isr_handler(void *arg) {
    (void)arg;
    if (s_poll_timer != NULL && !esp_timer_is_active(s_poll_timer)) {
        esp_timer_start_periodic(s_poll_timer, 25000); /* 25 ms while active only */
    }
}

esp_err_t kx_hotkey_init(kx_hotkey_cb_t cb, void *user_ctx) {
    s_cb = cb;
    s_cb_ctx = user_ctx;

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
        esp_timer_create_args_t t_args = {
            .callback = hotkey_timer_cb,
            .name = "kx_hotkey_tmr",
        };
        err = esp_timer_create(&t_args, &s_poll_timer);
        if (err != ESP_OK) return err;
    }

    err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    err = gpio_isr_handler_add(ACTIVE_HOTKEY_PIN, hotkey_isr_handler, NULL);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Hotkey initialized on GPIO%d (%s)",
                 (int)ACTIVE_HOTKEY_PIN,
#if CONFIG_KX_MOCK_MODE
                 "DevKit BOOT button in MOCK_MODE"
#else
                 "PCB BTN_HOTKEY"
#endif
        );
    }
    return err;
}
