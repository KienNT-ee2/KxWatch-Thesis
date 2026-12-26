#include "kx_bringup.h"

#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "board_pins.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kx_board.h"
#include "kx_buzzer_hotkey.h"
#include "kx_cst816t.h"
#include "kx_dsp.h"
#include "kx_lis2dw12.h"
#include "kx_max30102.h"
#include "kx_sensor_types.h"
#include "kx_gfx_ui.h"
#include "kx_st7789.h"
#include "kx_tmp117.h"

static const char *TAG = "kx_bringup";

/* Keep FIFO & DSP buffers in static BSS so main task stack (3.5 KB default) stays safe */
static kx_acc_sample_t s_acc_buf[KX_MAX_BATCH_SAMPLES];
static kx_ppg_sample_t s_ppg_buf[KX_MAX_BATCH_SAMPLES];
static kx_dsp_epoch_ctx_t s_bringup_dsp;

/* Sensor init state flags */
static bool s_lis_ok = false;
static bool s_max_ok = false;
static bool s_tmp_ok = false;
static bool s_isr_installed = false;

/* Hardware interrupt pulse counters (updated inside IRAM ISR) */
static atomic_uint_fast32_t s_isr_acc_cnt = 0;
static atomic_uint_fast32_t s_isr_ppg_cnt = 0;
static atomic_uint_fast32_t s_isr_tmp_cnt = 0;
static atomic_uint_fast32_t s_isr_tp_cnt = 0;

/* Hotkey test callback mailbox (ISR/Timer-safe -> consumed by run_hotkey_test) */
static bool s_bringup_hotkey_inited = false;
static volatile bool s_hotkey_test_active = false;
static atomic_int s_hotkey_last_action = KX_HOTKEY_NONE;
static atomic_uint_fast32_t s_hotkey_action_seq = 0;

static void bringup_hotkey_cb(kx_hotkey_action_t action, void *ctx) {
    (void)ctx;
    if (!s_hotkey_test_active) {
        return;
    }
    atomic_store_explicit(&s_hotkey_last_action, (int)action, memory_order_release);
    atomic_fetch_add_explicit(&s_hotkey_action_seq, 1U, memory_order_acq_rel);
}

/* Default LED pulse amplitude for MAX30102 wrist/bench test (~13.6 mA, 0x44 * 0.2 mA @ 8192nA ADC) */
#define BRINGUP_PPG_LED_PA 0x44U
#define BRINGUP_PPG_SAT_THRESHOLD 260000UL
#define BRINGUP_PPG_SKIN_THRESHOLD 15000UL

static void IRAM_ATTR bringup_acc_isr(void *arg) {
    (void)arg;
    atomic_fetch_add_explicit(&s_isr_acc_cnt, 1U, memory_order_relaxed);
}

static void IRAM_ATTR bringup_ppg_isr(void *arg) {
    (void)arg;
    atomic_fetch_add_explicit(&s_isr_ppg_cnt, 1U, memory_order_relaxed);
}

static void IRAM_ATTR bringup_tmp_isr(void *arg) {
    (void)arg;
    atomic_fetch_add_explicit(&s_isr_tmp_cnt, 1U, memory_order_relaxed);
}

static void IRAM_ATTR bringup_tp_isr(void *arg) {
    (void)arg;
    atomic_fetch_add_explicit(&s_isr_tp_cnt, 1U, memory_order_relaxed);
}

static int poll_key_nonblocking(void) {
    int ch = getchar();
    if (ch == EOF) {
        clearerr(stdin);
    }
    return ch;
}

static void flush_input_buffer(void) {
    while (poll_key_nonblocking() != EOF) {
        /* drain pending chars */
    }
}

static void install_sensor_interrupts_once(void) {
    if (s_isr_installed) {
        return;
    }

    /* PPG_INT (GPIO6), TEMP_ALERT (GPIO15), TP_INT (GPIO8): Active LOW / Falling Edge */
    gpio_config_t int_low = {
        .pin_bit_mask = (1ULL << KX_PIN_PPG_INT) |
                        (1ULL << KX_PIN_TEMP_ALERT) |
                        (1ULL << KX_PIN_TP_INT),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    gpio_config(&int_low);

    /* ACC_INT1 (GPIO7): LIS2DW12 default Active HIGH / Rising Edge */
    gpio_config_t int_high = {
        .pin_bit_mask = (1ULL << KX_PIN_ACC_INT1),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_POSEDGE,
    };
    gpio_config(&int_high);

    esp_err_t err = kx_board_ensure_gpio_isr_service();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "kx_board_ensure_gpio_isr_service returned: %s", esp_err_to_name(err));
        return;
    }

    gpio_isr_handler_add(KX_PIN_ACC_INT1, bringup_acc_isr, NULL);
    gpio_isr_handler_add(KX_PIN_PPG_INT, bringup_ppg_isr, NULL);
    gpio_isr_handler_add(KX_PIN_TEMP_ALERT, bringup_tmp_isr, NULL);
    gpio_isr_handler_add(KX_PIN_TP_INT, bringup_tp_isr, NULL);
    s_isr_installed = true;
}

static void reset_isr_counters(void) {
    atomic_store_explicit(&s_isr_acc_cnt, 0U, memory_order_relaxed);
    atomic_store_explicit(&s_isr_ppg_cnt, 0U, memory_order_relaxed);
    atomic_store_explicit(&s_isr_tmp_cnt, 0U, memory_order_relaxed);
    atomic_store_explicit(&s_isr_tp_cnt, 0U, memory_order_relaxed);
}

static int scan_i2c_bus(const char *name, i2c_master_bus_handle_t bus) {
    printf("\n[I2C SCAN] %s:\n", name);
    if (bus == NULL) {
        printf("  Bus handle NULL!\n");
        return 0;
    }
    int found = 0;
    for (uint16_t addr = 0x08; addr < 0x78; addr++) {
        if (i2c_master_probe(bus, addr, 30) == ESP_OK) {
            const char *hint = "";
            if (addr == KX_I2C_ADDR_LIS2DW12) hint = " (LIS2DW12 Accelerometer, SA0=VDD)";
            else if (addr == KX_I2C_ADDR_LIS2DW12_ALT) hint = " (LIS2DW12 Accelerometer alt addr, SA0=GND)";
            else if (addr == KX_I2C_ADDR_TMP117) hint = " (TMP117 Skin Temp)";
            else if (addr == KX_I2C_ADDR_MAX30102) hint = " (MAX30102 PPG/SpO2)";
            else if (addr == KX_I2C_ADDR_CST816T) hint = " (CST816T Touch)";
            printf("  -> Found 7-bit 0x%02X (8-bit W=0x%02X/R=0x%02X)%s\n",
                   (unsigned)addr, (unsigned)(addr << 1), (unsigned)((addr << 1) | 1U), hint);
            found++;
        }
    }
    if (found == 0) {
        printf("  (No I2C devices responded!)\n");
        printf("  [HINT] Check: (1) FPC 10-pin orientation/seating,\n");
        printf("                (2) Pull-ups R1/R2 (4.7k on Sensorboard are DNP if MAX30102 absent),\n");
        printf("                (3) MAX30102 module 1.8V vs 3.3V pull-up voltage on SDA/SCL.\n");
    }
    return found;
}

/* Init & configure all 3 I2C0 sensors into active measurement modes */
static void detect_and_start_sensors(uint8_t *out_who, uint8_t *out_pid, uint16_t *out_tid) {
    i2c_master_bus_handle_t b0 = kx_board_i2c0_get_bus();
    uint8_t who = 0, pid = 0;
    uint16_t tid = 0;

    s_lis_ok = false;
    s_max_ok = false;
    s_tmp_ok = false;

    esp_err_t e1 = kx_lis2dw12_init(b0);
    if (e1 == ESP_OK) {
        uint8_t lis_addr = kx_lis2dw12_get_i2c_addr();
        kx_lis2dw12_read_who_am_i(&who);
        esp_err_t c1 = kx_lis2dw12_config_sleep_fifo(25);
        s_lis_ok = (who == LIS2DW12_WHO_AM_I_VAL && c1 == ESP_OK);
        printf("[INIT] LIS2DW12 (7-bit 0x%02X / 8-bit 0x%02X-0x%02X): %s | WHO_AM_I=0x%02X (exp 0x44) | FIFO 25Hz=%s\n",
               lis_addr, (unsigned)(lis_addr << 1), (unsigned)((lis_addr << 1) | 1U),
               esp_err_to_name(e1), who, esp_err_to_name(c1));
    } else {
        printf("[INIT] LIS2DW12 (tried 7-bit 0x19 & 0x18 @ 400k/100k): FAIL (%s)\n", esp_err_to_name(e1));
    }

    esp_err_t e2 = kx_tmp117_init(b0);
    if (e2 == ESP_OK) {
        kx_tmp117_read_device_id(&tid);
        s_tmp_ok = ((tid & 0x0FFFU) == TMP117_DEVICE_ID_VAL);
        printf("[INIT] TMP117   (0x%02X): %s | DEV_ID  =0x%04X (exp 0x0117)\n",
               KX_I2C_ADDR_TMP117, esp_err_to_name(e2), (unsigned)tid);
    } else {
        printf("[INIT] TMP117   (0x%02X): FAIL (%s)\n", KX_I2C_ADDR_TMP117, esp_err_to_name(e2));
    }

    esp_err_t e3 = kx_max30102_init(b0);
    if (e3 == ESP_OK) {
        kx_max30102_read_part_id(&pid);
        esp_err_t c3 = kx_max30102_config_sleep_fifo(BRINGUP_PPG_LED_PA, BRINGUP_PPG_LED_PA);
        s_max_ok = (pid == MAX30102_PART_ID_VAL && c3 == ESP_OK);
        printf("[INIT] MAX30102 (0x%02X): %s | PART_ID =0x%02X (exp 0x15) | FIFO 50Hz=%s\n",
               KX_I2C_ADDR_MAX30102, esp_err_to_name(e3), pid, esp_err_to_name(c3));
    } else {
        printf("[INIT] MAX30102 (0x%02X): FAIL (%s)\n", KX_I2C_ADDR_MAX30102, esp_err_to_name(e3));
    }

    if (out_who) *out_who = who;
    if (out_pid) *out_pid = pid;
    if (out_tid) *out_tid = tid;
}

typedef struct {
    uint32_t count;
    double mean;
    double m2;
    double min_v;
    double max_v;
} welford_stats_t;

static void stats_init(welford_stats_t *st) {
    st->count = 0;
    st->mean = 0.0;
    st->m2 = 0.0;
    st->min_v = DBL_MAX;
    st->max_v = -DBL_MAX;
}

static void stats_push(welford_stats_t *st, double x) {
    st->count++;
    double delta = x - st->mean;
    st->mean += delta / (double)st->count;
    double delta2 = x - st->mean;
    st->m2 += delta * delta2;
    if (x < st->min_v) st->min_v = x;
    if (x > st->max_v) st->max_v = x;
}

static double stats_std(const welford_stats_t *st) {
    if (st->count < 2U) return 0.0;
    return sqrt(st->m2 / (double)(st->count - 1U));
}

static const char *ppg_contact_label(double ir_mean, uint32_t sat_cnt, uint32_t total_cnt) {
    if (total_cnt == 0U) return "NO-DATA";
    if (sat_cnt > (total_cnt / 5U)) return "SATURATED";
    if (ir_mean >= (double)BRINGUP_PPG_SKIN_THRESHOLD) return "ON-SKIN";
    return "NO-FINGER";
}

/**
 * Full Automated Sensor Detection + Stability & Interrupt Soak Test
 * Runs for `duration_sec` seconds (press any key to stop early).
 */
static void run_sensor_stability_test(uint32_t duration_sec) {
    printf("\n==========================================================================\n");
    printf("   KXWATCH SENSOR DETECTION & STABILITY TEST (%" PRIu32 "s)\n", duration_sec);
    printf("   Keep board still on desk (or touch MAX30102/TMP117 to verify response)\n");
    printf("   Press any key to abort early...\n");
    printf("==========================================================================\n");

    flush_input_buffer();
    install_sensor_interrupts_once();

    /* Phase 1: I2C Bus Scan + Sensor ID Verification */
    int i2c0_found = scan_i2c_bus("I2C0 Sensors (GPIO4=SDA, GPIO5=SCL)", kx_board_i2c0_get_bus());

    uint8_t who = 0, pid = 0;
    uint16_t tid = 0;
    detect_and_start_sensors(&who, &pid, &tid);

    /* Optional quick check on I2C1 Touch (informational) */
    board_tp_reset();
    uint8_t tp_id = 0;
    esp_err_t tp_err = kx_cst816t_init(kx_board_i2c1_get_bus());
    if (tp_err == ESP_OK) {
        kx_cst816t_read_chip_id(&tp_id);
        printf("[INIT] CST816T  (0x%02X): OK (ChipID=0x%02X)\n", KX_I2C_ADDR_CST816T, tp_id);
    } else {
        printf("[INIT] CST816T  (0x%02X): %s (normal if display FPC detached or untouched)\n",
               KX_I2C_ADDR_CST816T, esp_err_to_name(tp_err));
    }

    uint32_t vbat_mv = 0, vadc_mv = 0;
    if (board_battery_read_mv_hw(&vbat_mv, &vadc_mv) == ESP_OK) {
        printf("[PWR ] Battery ADC: V_Bat=%" PRIu32 " mV (%u%%) | V_ADC=%" PRIu32 " mV\n",
               vbat_mv, (unsigned)board_battery_mv_to_pct(vbat_mv), vadc_mv);
    }

    if (!s_lis_ok && !s_max_ok && !s_tmp_ok) {
        printf("\n[RESULT] OVERALL: FAIL — No I2C0 sensors initialized (I2C0 found=%d).\n", i2c0_found);
        printf("         Verify FPC 10-pin cable, 3V3_SENS power rail, and SDA/SCL pull-ups.\n");
        return;
    }

    /* Warmup drain (discard startup transient samples & reset ISR counters) */
    vTaskDelay(pdMS_TO_TICKS(150));
    uint16_t dummy_cnt = 0;
    if (s_lis_ok) (void)kx_lis2dw12_read_fifo(s_acc_buf, KX_MAX_BATCH_SAMPLES, &dummy_cnt);
    if (s_max_ok) (void)kx_max30102_read_fifo(s_ppg_buf, KX_MAX_BATCH_SAMPLES, &dummy_cnt);
    reset_isr_counters();

    /* Phase 2: Continuous Soak Test */
    welford_stats_t acc_mag_st, ppg_red_st, ppg_ir_st, tmp_st;
    stats_init(&acc_mag_st);
    stats_init(&ppg_red_st);
    stats_init(&ppg_ir_st);
    stats_init(&tmp_st);

    uint32_t acc_err = 0, ppg_err = 0, tmp_err = 0;
    uint32_t ppg_zero_cnt = 0, ppg_sat_cnt = 0;
    uint32_t consec_i2c_err = 0, bus_recoveries = 0;

    kx_acc_sample_t last_acc = {0};
    kx_ppg_sample_t last_ppg = {0};
    float last_temp_c = NAN;

    bool tmp_pending = false;
    int64_t tmp_trig_us = 0;
    int64_t next_tmp_us = 0;

    int64_t t_start_us = esp_timer_get_time();
    int64_t t_end_us = t_start_us + (int64_t)duration_sec * 1000000LL;
    int64_t next_log_us = t_start_us + 1000000LL;
    next_tmp_us = t_start_us;

    printf("\n--- LIVE STREAM (1 Hz summary) ---\n");

    while (esp_timer_get_time() < t_end_us) {
        if (poll_key_nonblocking() != EOF) {
            printf("\n[INFO] Stopped early by user.\n");
            break;
        }

        int64_t now_us = esp_timer_get_time();
        bool cycle_had_err = false;

        /* 1. Drain LIS2DW12 FIFO */
        if (s_lis_ok) {
            uint16_t cnt = 0;
            esp_err_t err = kx_lis2dw12_read_fifo(s_acc_buf, KX_MAX_BATCH_SAMPLES, &cnt);
            if (err == ESP_OK) {
                for (uint16_t i = 0; i < cnt; i++) {
                    last_acc = s_acc_buf[i];
                    double mag = sqrt((double)last_acc.ax_g * last_acc.ax_g +
                                      (double)last_acc.ay_g * last_acc.ay_g +
                                      (double)last_acc.az_g * last_acc.az_g);
                    stats_push(&acc_mag_st, mag);
                }
            } else {
                acc_err++;
                cycle_had_err = true;
            }
        }

        /* 2. Drain MAX30102 FIFO */
        if (s_max_ok) {
            uint16_t cnt = 0;
            esp_err_t err = kx_max30102_read_fifo(s_ppg_buf, KX_MAX_BATCH_SAMPLES, &cnt);
            if (err == ESP_OK) {
                for (uint16_t i = 0; i < cnt; i++) {
                    last_ppg = s_ppg_buf[i];
                    stats_push(&ppg_red_st, (double)last_ppg.red);
                    stats_push(&ppg_ir_st, (double)last_ppg.ir);
                    if (last_ppg.red == 0U && last_ppg.ir == 0U) ppg_zero_cnt++;
                    if (last_ppg.red >= BRINGUP_PPG_SAT_THRESHOLD ||
                        last_ppg.ir >= BRINGUP_PPG_SAT_THRESHOLD) {
                        ppg_sat_cnt++;
                    }
                }
            } else {
                ppg_err++;
                cycle_had_err = true;
            }
        }

        /* 3. TMP117 One-Shot cycle every 2.0 s (trigger -> wait 200 ms -> read) */
        if (s_tmp_ok) {
            if (!tmp_pending && now_us >= next_tmp_us) {
                if (kx_tmp117_trigger_oneshot() == ESP_OK) {
                    tmp_pending = true;
                    tmp_trig_us = now_us;
                    next_tmp_us = now_us + 2000000LL;
                } else {
                    tmp_err++;
                    cycle_had_err = true;
                    next_tmp_us = now_us + 1000000LL;
                }
            } else if (tmp_pending && (now_us - tmp_trig_us) >= 200000LL) {
                float tc = 0.0f;
                if (kx_tmp117_read_temp_c(&tc) == ESP_OK) {
                    last_temp_c = tc;
                    stats_push(&tmp_st, (double)tc);
                } else {
                    tmp_err++;
                    cycle_had_err = true;
                }
                tmp_pending = false;
            }
        }

        /* Auto I2C0 Bus Recovery if consecutive NACKs occur */
        if (cycle_had_err) {
            consec_i2c_err++;
            if (consec_i2c_err >= 3U) {
                if (kx_board_i2c0_recover() == ESP_OK) {
                    bus_recoveries++;
                }
                consec_i2c_err = 0;
            }
        } else {
            consec_i2c_err = 0;
        }

        /* 1 Hz live status print */
        if (now_us >= next_log_us) {
            double elapsed_s = (double)(now_us - t_start_us) / 1e6;
            double acc_hz = (elapsed_s > 0.1) ? ((double)acc_mag_st.count / elapsed_s) : 0.0;
            double ppg_hz = (elapsed_s > 0.1) ? ((double)ppg_ir_st.count / elapsed_s) : 0.0;
            double mag_now = sqrt((double)last_acc.ax_g * last_acc.ax_g +
                                  (double)last_acc.ay_g * last_acc.ay_g +
                                  (double)last_acc.az_g * last_acc.az_g);
            printf("[%4.1fs] ACC:%4" PRIu32 "(%4.1fHz |a|=%.3fg) | "
                   "PPG:%4" PRIu32 "(%4.1fHz R=%" PRIu32 " IR=%" PRIu32 ") | "
                   "TMP:%5.2fC | INT(A/P/T):%" PRIu32 "/%" PRIu32 "/%" PRIu32 " | ERR:%" PRIu32 "\n",
                   elapsed_s,
                   acc_mag_st.count, acc_hz, mag_now,
                   ppg_ir_st.count, ppg_hz, last_ppg.red, last_ppg.ir,
                   isnan(last_temp_c) ? 0.0f : last_temp_c,
                   (uint32_t)atomic_load(&s_isr_acc_cnt),
                   (uint32_t)atomic_load(&s_isr_ppg_cnt),
                   (uint32_t)atomic_load(&s_isr_tmp_cnt),
                   acc_err + ppg_err + tmp_err);
            next_log_us += 1000000LL;
        }

        vTaskDelay(pdMS_TO_TICKS(100));
    }

    /* Put MAX30102 back to low-power shutdown after soak test so LED stays cool */
    if (s_max_ok) {
        (void)kx_max30102_set_shutdown(true);
    }

    /* Phase 3: Quantitative PASS / WARN / FAIL Report */
    double total_s = (double)(esp_timer_get_time() - t_start_us) / 1e6;
    if (total_s < 0.1) total_s = 0.1;

    uint32_t acc_int_n = (uint32_t)atomic_load(&s_isr_acc_cnt);
    uint32_t ppg_int_n = (uint32_t)atomic_load(&s_isr_ppg_cnt);
    uint32_t tmp_int_n = (uint32_t)atomic_load(&s_isr_tmp_cnt);

    double acc_odr = (double)acc_mag_st.count / total_s;
    double acc_std = stats_std(&acc_mag_st);
    double ppg_odr = (double)ppg_ir_st.count / total_s;
    double ir_p2p = (ppg_ir_st.count > 0U) ? (ppg_ir_st.max_v - ppg_ir_st.min_v) : 0.0;
    double tmp_drift = (tmp_st.count > 0U) ? (tmp_st.max_v - tmp_st.min_v) : 0.0;

    const char *acc_verdict = "FAIL";
    if (s_lis_ok && acc_mag_st.count > 0U && acc_err == 0U &&
        acc_odr >= 20.0 && acc_odr <= 30.0 &&
        acc_mag_st.mean >= 0.85 && acc_mag_st.mean <= 1.15) {
        acc_verdict = (acc_int_n > 0U && acc_std < 0.08) ? "PASS" : "WARN";
    } else if (s_lis_ok && acc_mag_st.count > 0U) {
        acc_verdict = "WARN";
    }

    const char *ppg_verdict = "FAIL";
    if (s_max_ok && ppg_ir_st.count > 0U && ppg_err == 0U &&
        ppg_odr >= 42.0 && ppg_odr <= 58.0 &&
        ppg_zero_cnt < (ppg_ir_st.count / 10U) &&
        ppg_sat_cnt < (ppg_ir_st.count / 5U)) {
        ppg_verdict = (ppg_int_n > 0U) ? "PASS" : "WARN";
    } else if (s_max_ok && ppg_ir_st.count > 0U) {
        ppg_verdict = "WARN";
    }

    const char *tmp_verdict = "FAIL";
    if (s_tmp_ok && tmp_st.count > 0U && tmp_err == 0U &&
        tmp_st.mean >= 10.0 && tmp_st.mean <= 45.0) {
        tmp_verdict = (tmp_drift <= 0.8 && tmp_int_n > 0U) ? "PASS" : "WARN";
    } else if (s_tmp_ok && tmp_st.count > 0U) {
        tmp_verdict = "WARN";
    }

    printf("\n========================= SENSOR HEALTH REPORT (%.1fs) =========================\n",
           total_s);
    uint8_t lis_addr_rep = kx_lis2dw12_get_i2c_addr();
    if (lis_addr_rep != 0) {
        printf("1. LIS2DW12 (0x%02X) [%s]\n", lis_addr_rep, acc_verdict);
    } else {
        printf("1. LIS2DW12 (0x19/0x18) [%s]\n", acc_verdict);
    }
    printf("   ID=0x%02X | Samples=%" PRIu32 " (ODR=%.2f Hz, exp ~25 Hz) | INT1(GPIO7)=%" PRIu32 " | I2C_Err=%" PRIu32 "\n",
           who, acc_mag_st.count, acc_odr, acc_int_n, acc_err);
    if (acc_mag_st.count > 0U) {
        printf("   ||a|| mean=%.4fg +/- %.4fg [min=%.4fg, max=%.4fg]\n",
               acc_mag_st.mean, acc_std, acc_mag_st.min_v, acc_mag_st.max_v);
    }
    if (s_lis_ok && acc_int_n == 0U) {
        printf("   [WARN] No ACC_INT1 pulses on GPIO7 -> check FPC pin 8 continuity.\n");
    }

    printf("2. MAX30102 (0x57) [%s]\n", ppg_verdict);
    printf("   ID=0x%02X | Samples=%" PRIu32 " (ODR=%.2f Hz, exp ~50 Hz) | PPG_INT(GPIO6)=%" PRIu32 " | I2C_Err=%" PRIu32 "\n",
           pid, ppg_ir_st.count, ppg_odr, ppg_int_n, ppg_err);
    if (ppg_ir_st.count > 0U) {
        printf("   Red_mean=%.0f | IR_mean=%.0f | IR_p2p=%.0f | State=%s | Zero=%" PRIu32 " Sat=%" PRIu32 "\n",
               ppg_red_st.mean, ppg_ir_st.mean, ir_p2p,
               ppg_contact_label(ppg_ir_st.mean, ppg_sat_cnt, ppg_ir_st.count),
               ppg_zero_cnt, ppg_sat_cnt);
    }
    if (s_max_ok && ppg_int_n == 0U) {
        printf("   [WARN] No PPG_INT pulses on GPIO6 -> check FPC pin 7 & R3 pull-up.\n");
    }

    printf("3. TMP117   (0x48) [%s]\n", tmp_verdict);
    printf("   ID=0x%04X | Reads=%" PRIu32 " | TEMP_ALERT(GPIO15)=%" PRIu32 " | I2C_Err=%" PRIu32 "\n",
           (unsigned)tid, tmp_st.count, tmp_int_n, tmp_err);
    if (tmp_st.count > 0U) {
        printf("   Temp mean=%.3f C [min=%.3f, max=%.3f, drift=%.3f C]\n",
               tmp_st.mean, tmp_st.min_v, tmp_st.max_v, tmp_drift);
    }
    if (s_tmp_ok && tmp_int_n == 0U) {
        printf("   [WARN] No TEMP_ALERT pulses on GPIO15 -> check FPC pin 9 & R5 pull-up.\n");
    }

    printf("4. I2C0 BUS HEALTH: Total_Err=%" PRIu32 " | Auto_Recoveries=%" PRIu32 "\n",
           acc_err + ppg_err + tmp_err, bus_recoveries);

    if (strcmp(acc_verdict, "PASS") == 0 &&
        strcmp(ppg_verdict, "PASS") == 0 &&
        strcmp(tmp_verdict, "PASS") == 0) {
        printf(">>> OVERALL: ALL 3 SENSORS PASS & STABLE! <<<\n");
    } else if (strcmp(acc_verdict, "FAIL") != 0 &&
               strcmp(ppg_verdict, "FAIL") != 0 &&
               strcmp(tmp_verdict, "FAIL") != 0) {
        printf(">>> OVERALL: DETECTED WITH WARNINGS (review [WARN] notes above) <<<\n");
    } else {
        printf(">>> OVERALL: FAILED (check sensor connections / pull-ups / FPC cable) <<<\n");
    }
    printf("==========================================================================\n");
}

/**
 * Continuous live sensor stream until user presses 'q' or any key.
 * Ideal for interactive physical verification (tilting board, placing finger on PPG, warming TMP117).
 */
static void run_live_sensor_monitor(void) {
    printf("\n[LIVE] Starting continuous sensor monitor (press 'q' to stop)...\n");
    flush_input_buffer();
    install_sensor_interrupts_once();
    detect_and_start_sensors(NULL, NULL, NULL);

    if (!s_lis_ok && !s_max_ok && !s_tmp_ok) {
        printf("[LIVE] No I2C0 sensors ready. Aborting.\n");
        return;
    }

    reset_isr_counters();
    kx_dsp_epoch_init(&s_bringup_dsp);
    kx_acc_sample_t acc = {0};
    kx_ppg_sample_t ppg = {0};
    float temp_c = NAN;
    bool tmp_pending = false;
    int64_t tmp_trig_us = 0;
    int64_t next_tmp_us = esp_timer_get_time();
    int64_t next_print_us = esp_timer_get_time() + 500000LL;
    uint32_t acc_n = 0, ppg_n = 0, err_n = 0;

    printf("t(s)   | ACC(x,y,z,|a|)               | PPG(Red, IR, Contact)       | HR(bpm) | SpO2  | SQI | TMP(C)  | INT(A/P/T) | ERR\n");
    int64_t t0 = esp_timer_get_time();

    while (1) {
        int ch = poll_key_nonblocking();
        if (ch == 'q' || ch == 'Q' || ch == 0x03) {
            printf("\n[LIVE] Stopped.\n");
            break;
        }

        int64_t now = esp_timer_get_time();
        if (s_lis_ok) {
            uint16_t cnt = 0;
            if (kx_lis2dw12_read_fifo(s_acc_buf, KX_MAX_BATCH_SAMPLES, &cnt) == ESP_OK) {
                if (cnt > 0U) {
                    for (uint16_t i = 0; i < cnt; i++) {
                        kx_dsp_feed_acc(&s_bringup_dsp,
                                        s_acc_buf[i].ax_g, s_acc_buf[i].ay_g, s_acc_buf[i].az_g, false);
                    }
                    acc = s_acc_buf[cnt - 1U];
                    acc_n += cnt;
                }
            } else {
                err_n++;
            }
        }

        if (s_max_ok) {
            uint16_t cnt = 0;
            if (kx_max30102_read_fifo(s_ppg_buf, KX_MAX_BATCH_SAMPLES, &cnt) == ESP_OK) {
                if (cnt > 0U) {
                    for (uint16_t i = 0; i < cnt; i++) {
                        kx_dsp_feed_ppg(&s_bringup_dsp, s_ppg_buf[i].red, s_ppg_buf[i].ir, false);
                    }
                    ppg = s_ppg_buf[cnt - 1U];
                    ppg_n += cnt;
                }
            } else {
                err_n++;
            }
        }

        if (s_tmp_ok) {
            if (!tmp_pending && now >= next_tmp_us) {
                if (kx_tmp117_trigger_oneshot() == ESP_OK) {
                    tmp_pending = true;
                    tmp_trig_us = now;
                    next_tmp_us = now + 2000000LL;
                } else {
                    err_n++;
                    next_tmp_us = now + 1000000LL;
                }
            } else if (tmp_pending && (now - tmp_trig_us) >= 200000LL) {
                float tc = 0.0f;
                if (kx_tmp117_read_temp_c(&tc) == ESP_OK) {
                    temp_c = tc;
                } else {
                    err_n++;
                }
                tmp_pending = false;
            }
        }

        if (now >= next_print_us) {
            float mag = sqrtf(acc.ax_g * acc.ax_g + acc.ay_g * acc.ay_g + acc.az_g * acc.az_g);
            const char *state = (ppg.ir >= BRINGUP_PPG_SAT_THRESHOLD) ? "SAT"
                                : (ppg.ir >= BRINGUP_PPG_SKIN_THRESHOLD) ? "SKIN"
                                                                         : "OPEN";
            kx_dsp_live_vitals_t v;
            kx_dsp_get_live_vitals(&s_bringup_dsp, &v);
            char hr_str[10], spo2_str[10];
            if (v.hr_valid) snprintf(hr_str, sizeof(hr_str), "%5.1f", v.hr_bpm);
            else snprintf(hr_str, sizeof(hr_str), "   --");
            if (v.spo2_valid) snprintf(spo2_str, sizeof(spo2_str), "%4.1f%%", v.spo2_pct);
            else snprintf(spo2_str, sizeof(spo2_str), "   --");

            printf("%6.1f | %+5.2f,%+5.2f,%+5.2f (%.2fg) | R=%6" PRIu32 " IR=%6" PRIu32 " [%-4s] | %7s | %5s | %3u | %6.2fC | %3" PRIu32 "/%3" PRIu32 "/%2" PRIu32 " | %" PRIu32 "\n",
                   (double)(now - t0) / 1e6,
                   acc.ax_g, acc.ay_g, acc.az_g, mag,
                   ppg.red, ppg.ir, state,
                   hr_str, spo2_str, (unsigned)v.sqi,
                   isnan(temp_c) ? 0.0f : temp_c,
                   (uint32_t)atomic_load(&s_isr_acc_cnt),
                   (uint32_t)atomic_load(&s_isr_ppg_cnt),
                   (uint32_t)atomic_load(&s_isr_tmp_cnt),
                   err_n);
            (void)acc_n;
            (void)ppg_n;
            next_print_us += 500000LL;
        }

        vTaskDelay(pdMS_TO_TICKS(50));
    }

    if (s_max_ok) {
        (void)kx_max30102_set_shutdown(true);
    }
}

/**
 * Dedicated Live Heart Rate & SpO2 Monitor (1 Hz readout using kx_dsp).
 * Place finger gently on MAX30102 (or wear on wrist). Use '+'/'-' to tune LED current, 'q' to stop.
 */
static void run_live_hr_monitor(void) {
    printf("\n[HR LIVE] Starting real-time Heart Rate & SpO2 monitor (Red+IR Cross-Spectral + Tracker)...\n");
    printf("          Wear on wrist or place finger on MAX30102 | Keys: '+'/'-' LED, 'g' toggle AGC, 'q' stop\n");
    flush_input_buffer();
    install_sensor_interrupts_once();
    detect_and_start_sensors(NULL, NULL, NULL);

    if (!s_max_ok) {
        printf("[HR LIVE] MAX30102 not detected on I2C0. Aborting.\n");
        return;
    }

    uint8_t led_red_pa = BRINGUP_PPG_LED_PA;
    uint8_t led_ir_pa  = BRINGUP_PPG_LED_PA;
    bool auto_agc = true;
    int64_t next_agc_us = esp_timer_get_time() + 500000LL;
    kx_dsp_epoch_init(&s_bringup_dsp);
    kx_ppg_sample_t last_ppg = {0};
    uint32_t err_n = 0;
    int64_t t0 = esp_timer_get_time();
    int64_t next_print_us = t0 + 1000000LL;

    printf("t(s)   | State     | LED(R/I)  |  IR_DC | RED_DC | PI(%%) | CONF | COH  | ACC | SQI | HR(bpm) | SpO2(%%)\n");

    while (1) {
        int ch = poll_key_nonblocking();
        if (ch == 'q' || ch == 'Q' || ch == 0x03) {
            printf("\n[HR LIVE] Stopped.\n");
            break;
        } else if (ch == '+' || ch == '=') {
            auto_agc = false;
            if (led_red_pa <= 0x98U) led_red_pa += 0x08U;
            if (led_ir_pa  <= 0x98U) led_ir_pa  += 0x08U;
            if (kx_max30102_set_led_pa(led_red_pa, led_ir_pa) == ESP_OK) {
                printf("[HR LIVE] Manual LED PA -> R=0x%02X I=0x%02X (AGC OFF)\n", led_red_pa, led_ir_pa);
            }
        } else if (ch == '-' || ch == '_') {
            auto_agc = false;
            if (led_red_pa >= 0x18U) led_red_pa -= 0x08U;
            if (led_ir_pa  >= 0x18U) led_ir_pa  -= 0x08U;
            if (kx_max30102_set_led_pa(led_red_pa, led_ir_pa) == ESP_OK) {
                printf("[HR LIVE] Manual LED PA -> R=0x%02X I=0x%02X (AGC OFF)\n", led_red_pa, led_ir_pa);
            }
        } else if (ch == 'g' || ch == 'G') {
            auto_agc = !auto_agc;
            printf("[HR LIVE] Dual-Channel Auto-Gain -> %s\n", auto_agc ? "ON" : "OFF");
        }

        if (s_lis_ok) {
            uint16_t cnt = 0;
            if (kx_lis2dw12_read_fifo(s_acc_buf, KX_MAX_BATCH_SAMPLES, &cnt) == ESP_OK) {
                for (uint16_t i = 0; i < cnt; i++) {
                    kx_dsp_feed_acc(&s_bringup_dsp,
                                    s_acc_buf[i].ax_g, s_acc_buf[i].ay_g, s_acc_buf[i].az_g, false);
                }
            }
        }

        uint16_t cnt = 0;
        if (kx_max30102_read_fifo(s_ppg_buf, KX_MAX_BATCH_SAMPLES, &cnt) == ESP_OK) {
            if (kx_max30102_last_alc_ovf()) {
                kx_dsp_flag_ambient_ovf(&s_bringup_dsp);
            }
            for (uint16_t i = 0; i < cnt; i++) {
                kx_dsp_feed_ppg(&s_bringup_dsp, s_ppg_buf[i].red, s_ppg_buf[i].ir, false);
            }
            if (cnt > 0U) {
                last_ppg = s_ppg_buf[cnt - 1U];
            }
        } else {
            err_n++;
        }

        int64_t now = esp_timer_get_time();

        /* Independent Red/IR Dual-Channel AGC (same target sweet spot as production firmware) */
        if (auto_agc && now >= next_agc_us) {
            next_agc_us = now + 500000LL;
            kx_dsp_live_vitals_t v_agc;
            kx_dsp_get_live_vitals(&s_bringup_dsp, &v_agc);
            if (v_agc.wearing || last_ppg.ir >= 15000UL) {
                uint8_t nr = led_red_pa, ni = led_ir_pa;
                if (last_ppg.red >= 245000UL) {
                    nr = (uint8_t)((nr * 55U) / 100U);
                } else if (v_agc.red_dc < 130000.0f || v_agc.red_dc > 215000.0f) {
                    float dc = (v_agc.red_dc < 5000.0f) ? 5000.0f : v_agc.red_dc;
                    float ratio = 160000.0f / dc;
                    if (ratio > 2.0f) ratio = 2.0f;
                    if (ratio < 0.45f) ratio = 0.45f;
                    int val = (int)((float)nr * ratio + 0.5f);
                    if (val < 0x10) val = 0x10;
                    if (val > 0xA0) val = 0xA0;
                    nr = (uint8_t)val;
                }
                if (last_ppg.ir >= 245000UL) {
                    ni = (uint8_t)((ni * 55U) / 100U);
                } else if (v_agc.ir_dc < 130000.0f || v_agc.ir_dc > 215000.0f) {
                    float dc = (v_agc.ir_dc < 5000.0f) ? 5000.0f : v_agc.ir_dc;
                    float ratio = 160000.0f / dc;
                    if (ratio > 2.0f) ratio = 2.0f;
                    if (ratio < 0.45f) ratio = 0.45f;
                    int val = (int)((float)ni * ratio + 0.5f);
                    if (val < 0x10) val = 0x10;
                    if (val > 0xA0) val = 0xA0;
                    ni = (uint8_t)val;
                }
                if (nr < 0x10U) nr = 0x10U;
                if (ni < 0x10U) ni = 0x10U;
                uint8_t dr = (nr > led_red_pa) ? (nr - led_red_pa) : (led_red_pa - nr);
                uint8_t di = (ni > led_ir_pa)  ? (ni - led_ir_pa)  : (led_ir_pa - ni);
                if (dr >= 4U || di >= 4U) {
                    if (kx_max30102_set_led_pa(nr, ni) == ESP_OK) {
                        led_red_pa = nr;
                        led_ir_pa  = ni;
                        next_agc_us = now + 1000000LL;
                    }
                }
            }
        }

        if (now >= next_print_us) {
            kx_dsp_live_vitals_t v;
            kx_dsp_get_live_vitals(&s_bringup_dsp, &v);

            const char *state = "NO-FINGER";
            if (v.saturated || last_ppg.ir >= BRINGUP_PPG_SAT_THRESHOLD || last_ppg.red >= BRINGUP_PPG_SAT_THRESHOLD) {
                state = "SATURATED";
            } else if (v.optical_unstable && v.hr_valid) {
                state = "HOLD-OPT";
            } else if (v.optical_unstable && v.wearing) {
                state = "OPT-LEAK";
            } else if (v.hr_valid) {
                state = "LOCKED";
            } else if (v.wearing) {
                state = "ACQUIRING";
            }

            char hr_str[10], spo2_str[10];
            if (v.hr_valid) snprintf(hr_str, sizeof(hr_str), "%7.1f", v.hr_bpm);
            else snprintf(hr_str, sizeof(hr_str), "     --");

            if (v.spo2_valid) snprintf(spo2_str, sizeof(spo2_str), "%6.1f%%", v.spo2_pct);
            else snprintf(spo2_str, sizeof(spo2_str), "     --");

            printf("%6.1f | %-9s | 0x%02X/0x%02X | %6.0f | %6.0f | %5.2f | %4.2f | %4.2f | %3u | %3u | %7s | %7s%s%s\n",
                   (double)(now - t0) / 1e6,
                   state, led_red_pa, led_ir_pa, v.ir_dc, v.red_dc, v.pi_pct,
                   v.acf_corr, v.red_ir_coh, (unsigned)v.acc_dyn_mg, (unsigned)v.sqi,
                   hr_str, spo2_str,
                   v.motion_masked ? " [M]" : "",
                   (err_n > 0U) ? " [I2C_ERR]" : "");
            err_n = 0;
            next_print_us += 1000000LL;
        }

        vTaskDelay(pdMS_TO_TICKS(40));
    }

    (void)kx_max30102_set_shutdown(true);
}

static const char *tmp117_avg_label(kx_tmp117_avg_t avg) {
    switch (avg) {
    case KX_TMP117_AVG_1:  return " 1x";
    case KX_TMP117_AVG_8:  return " 8x";
    case KX_TMP117_AVG_32: return "32x";
    case KX_TMP117_AVG_64: return "64x";
    default:               return " 8x";
    }
}

static const char *tmp117_skin_state_label(float temp_c, float rate_c_per_s) {
    if (temp_c < 5.0f || temp_c > 50.0f) return "OUT-RANGE";
    if (rate_c_per_s >= 0.08f)           return "WARMING";
    if (rate_c_per_s <= -0.08f)          return "COOLING";
    if (temp_c >= 30.0f && temp_c <= 38.5f) return "ON-SKIN";
    if (temp_c > 38.5f)                  return "HIGH-TEMP";
    return "AMBIENT";
}

/**
 * Dedicated Live Skin Temperature Monitor for TMP117 (0x48, GPIO15 TEMP_ALERT).
 * Mirror of MAX30102 Live HR Monitor ('r'): real-time 1 Hz readout, Data_Ready
 * conversion-time & ISR verification, AVG/mode switching, baseline delta-T, and
 * optional MAX30102 LED toggle to measure thermal coupling / self-heating.
 */
static void run_live_temp_monitor(void) {
    printf("\n[TMP LIVE] Starting real-time Skin Temperature Monitor (TMP117 @ 0x%02X, GPIO%d TEMP_ALERT)...\n",
           KX_I2C_ADDR_TMP117, (int)KX_PIN_TEMP_ALERT);
    printf("           Touch TMP117 / wear on wrist to verify thermal response.\n");
    printf("           Keys: 'm' 1SH/CONT, 'a' AVG(1/8/32/64), 'b' Baseline, 'p' PPG-Heat, 'z' Reset, 'q' Stop\n");

    flush_input_buffer();
    install_sensor_interrupts_once();

    i2c_master_bus_handle_t b0 = kx_board_i2c0_get_bus();
    esp_err_t err = kx_tmp117_init(b0);
    if (err != ESP_OK) {
        s_tmp_ok = false;
        printf("[TMP LIVE] TMP117 init FAILED (%s) — check FPC10 cable, 3V3_SENS, and I2C0 pull-ups.\n",
               esp_err_to_name(err));
        return;
    }
    s_tmp_ok = true;

    /* Ensure MAX30102 stays in shutdown initially for thermal isolation */
    if (s_max_ok) {
        (void)kx_max30102_set_shutdown(true);
    }

    uint16_t dev_id = 0, cfg_reg = 0;
    float offset_c = 0.0f;
    (void)kx_tmp117_read_device_id(&dev_id);
    (void)kx_tmp117_read_config(&cfg_reg);
    (void)kx_tmp117_read_offset_c(&offset_c);

    printf("[TMP LIVE] DEV_ID=0x%04X (Rev %u) | I2C=%lu kHz | Offset=%+.3f C | CFG=0x%04X | GPIO%d=%d\n",
           (unsigned)dev_id,
           (unsigned)((dev_id >> 12) & 0x0FU),
           (unsigned long)(kx_tmp117_get_i2c_freq_hz() / 1000U),
           offset_c,
           (unsigned)cfg_reg,
           (int)KX_PIN_TEMP_ALERT,
           gpio_get_level(KX_PIN_TEMP_ALERT));

    atomic_store_explicit(&s_isr_tmp_cnt, 0U, memory_order_relaxed);

    bool continuous_mode = false;
    kx_tmp117_avg_t avg_mode = KX_TMP117_AVG_8;
    bool ppg_heat_on = false;
    bool has_baseline = false;
    float baseline_c = 0.0f;

    welford_stats_t temp_st, conv_st;
    stats_init(&temp_st);
    stats_init(&conv_st);

    uint32_t i2c_err_cnt = 0;
    uint32_t dr_timeout_cnt = 0;
    uint32_t isr_at_trig = 0;
    bool oneshot_pending = false;
    int64_t t0_us = esp_timer_get_time();
    int64_t trig_us = 0;
    int64_t next_trig_us = t0_us;
    int64_t last_sample_us = 0;
    float prev_temp_c = NAN;
    float ema_rate_c_s = 0.0f;
    uint32_t last_cont_isr = 0;
    int64_t next_cont_poll_us = t0_us + 100000LL;

    printf("\nt(s)   | State     | Mode | AVG | Conv  | Raw    | Temp(C) | Temp(F) | dT(C)  | Mean +/- Std(C) | INT | PPG\n");

    while (1) {
        int ch = poll_key_nonblocking();
        if (ch == 'q' || ch == 'Q' || ch == 0x03) {
            printf("\n[TMP LIVE] Stopped by user.\n");
            break;
        } else if (ch == 'm' || ch == 'M') {
            continuous_mode = !continuous_mode;
            oneshot_pending = false;
            last_cont_isr = (uint32_t)atomic_load(&s_isr_tmp_cnt);
            if (continuous_mode) {
                if (kx_tmp117_start_continuous(avg_mode, KX_TMP117_CONV_1S) == ESP_OK) {
                    next_cont_poll_us = esp_timer_get_time() + 100000LL;
                    printf("[TMP LIVE] Mode -> CONTINUOUS (1s cycle, AVG=%s)\n", tmp117_avg_label(avg_mode));
                } else {
                    i2c_err_cnt++;
                    continuous_mode = false;
                    printf("[TMP LIVE] Failed to switch to CONTINUOUS mode\n");
                }
            } else {
                (void)kx_tmp117_shutdown();
                next_trig_us = esp_timer_get_time() + 50000LL;
                printf("[TMP LIVE] Mode -> ONE-SHOT (1 Hz, AVG=%s, low self-heating)\n",
                       tmp117_avg_label(avg_mode));
            }
        } else if (ch == 'a' || ch == 'A') {
            avg_mode = (kx_tmp117_avg_t)(((int)avg_mode + 1) & 0x03);
            oneshot_pending = false;
            if (continuous_mode) {
                (void)kx_tmp117_start_continuous(avg_mode, KX_TMP117_CONV_1S);
            } else {
                next_trig_us = esp_timer_get_time() + 50000LL;
            }
            printf("[TMP LIVE] Hardware AVG -> %s (nominal conv = %" PRIu32 " ms)\n",
                   tmp117_avg_label(avg_mode), kx_tmp117_conversion_time_ms(avg_mode));
        } else if (ch == 'b' || ch == 'B') {
            if (!isnan(prev_temp_c)) {
                baseline_c = prev_temp_c;
                has_baseline = true;
                printf("[TMP LIVE] Baseline latched at %.3f C (dT reset to +0.000 C)\n", baseline_c);
            } else {
                printf("[TMP LIVE] Waiting for first sample before latching baseline...\n");
            }
        } else if (ch == 'p' || ch == 'P') {
            if (!ppg_heat_on) {
                if (!s_max_ok) {
                    if (kx_max30102_init(b0) == ESP_OK) {
                        s_max_ok = true;
                    }
                }
                if (s_max_ok && kx_max30102_config_sleep_fifo(BRINGUP_PPG_LED_PA, BRINGUP_PPG_LED_PA) == ESP_OK) {
                    ppg_heat_on = true;
                    printf("[TMP LIVE] MAX30102 LED -> ON (PA=0x%02X ~%.1f mA) to test thermal coupling\n",
                           (unsigned)BRINGUP_PPG_LED_PA, BRINGUP_PPG_LED_PA * 0.2f);
                } else {
                    printf("[TMP LIVE] MAX30102 not available on I2C0\n");
                }
            } else {
                (void)kx_max30102_set_shutdown(true);
                ppg_heat_on = false;
                printf("[TMP LIVE] MAX30102 LED -> OFF (thermal isolation restored)\n");
            }
        } else if (ch == 'z' || ch == 'Z') {
            stats_init(&temp_st);
            stats_init(&conv_st);
            i2c_err_cnt = 0;
            dr_timeout_cnt = 0;
            atomic_store_explicit(&s_isr_tmp_cnt, 0U, memory_order_relaxed);
            last_cont_isr = 0;
            has_baseline = false;
            printf("[TMP LIVE] Statistics & ISR counter reset.\n");
        }

        int64_t now_us = esp_timer_get_time();
        bool sample_ready = false;
        double conv_ms = -1.0;

        if (!continuous_mode) {
            /* ONE-SHOT mode: trigger -> wait for GPIO15 TEMP_ALERT ISR or Data_Ready bit */
            uint32_t nom_ms = kx_tmp117_conversion_time_ms(avg_mode);
            int64_t period_us = (nom_ms >= 900U) ? 1150000LL : 1000000LL;

            if (!oneshot_pending && now_us >= next_trig_us) {
                isr_at_trig = (uint32_t)atomic_load(&s_isr_tmp_cnt);
                if (kx_tmp117_trigger_oneshot_avg(avg_mode) == ESP_OK) {
                    oneshot_pending = true;
                    trig_us = now_us;
                    next_trig_us = now_us + period_us;
                } else {
                    i2c_err_cnt++;
                    next_trig_us = now_us + 1000000LL;
                    printf("[TMP LIVE] I2C error on One-Shot trigger\n");
                }
            } else if (oneshot_pending) {
                int64_t elapsed_ms = (now_us - trig_us) / 1000LL;
                uint32_t cur_isr = (uint32_t)atomic_load(&s_isr_tmp_cnt);

                if (cur_isr > isr_at_trig) {
                    sample_ready = true;
                    conv_ms = (double)(now_us - trig_us) / 1000.0;
                    oneshot_pending = false;
                } else if (elapsed_ms >= (int64_t)(nom_ms + 30U)) {
                    uint16_t cfg = 0;
                    if (kx_tmp117_read_config(&cfg) == ESP_OK) {
                        if (cfg & TMP117_CFG_DATA_READY_BIT) {
                            sample_ready = true;
                            conv_ms = (double)(now_us - trig_us) / 1000.0;
                            oneshot_pending = false;
                        } else if (elapsed_ms >= (int64_t)(nom_ms + 350U)) {
                            dr_timeout_cnt++;
                            oneshot_pending = false;
                            printf("[TMP LIVE] Data_Ready timeout after %" PRId64 " ms (CFG=0x%04X)\n",
                                   elapsed_ms, (unsigned)cfg);
                        }
                    } else {
                        i2c_err_cnt++;
                        oneshot_pending = false;
                    }
                }
            }
        } else {
            /* CONTINUOUS mode: wake on TEMP_ALERT ISR or poll Data_Ready bit */
            uint32_t cur_isr = (uint32_t)atomic_load(&s_isr_tmp_cnt);
            if (cur_isr != last_cont_isr) {
                last_cont_isr = cur_isr;
                next_cont_poll_us = now_us + 250000LL;
                sample_ready = true;
            } else if (now_us >= next_cont_poll_us) {
                next_cont_poll_us = now_us + 100000LL;
                uint16_t cfg = 0;
                if (kx_tmp117_read_config(&cfg) == ESP_OK) {
                    if (cfg & TMP117_CFG_DATA_READY_BIT) {
                        last_cont_isr = (uint32_t)atomic_load(&s_isr_tmp_cnt);
                        next_cont_poll_us = now_us + 250000LL;
                        sample_ready = true;
                    }
                } else {
                    i2c_err_cnt++;
                }
            }
        }

        if (sample_ready) {
            int16_t raw = 0;
            float temp_c = 0.0f;
            if (kx_tmp117_read_raw_and_temp(&raw, &temp_c) == ESP_OK) {
                if (!has_baseline) {
                    baseline_c = temp_c;
                    has_baseline = true;
                }
                if (!isnan(prev_temp_c) && last_sample_us > 0) {
                    float dt_s = (float)(now_us - last_sample_us) / 1e6f;
                    if (dt_s > 0.05f) {
                        float inst_rate = (temp_c - prev_temp_c) / dt_s;
                        ema_rate_c_s = 0.5f * ema_rate_c_s + 0.5f * inst_rate;
                    }
                }
                prev_temp_c = temp_c;
                last_sample_us = now_us;

                stats_push(&temp_st, (double)temp_c);
                if (conv_ms >= 0.0) {
                    stats_push(&conv_st, conv_ms);
                }

                float temp_f = temp_c * 9.0f / 5.0f + 32.0f;
                float dt_base = temp_c - baseline_c;
                const char *state = tmp117_skin_state_label(temp_c, ema_rate_c_s);

                char conv_str[8];
                if (conv_ms >= 0.0) {
                    snprintf(conv_str, sizeof(conv_str), "%3.0fms", conv_ms);
                } else {
                    snprintf(conv_str, sizeof(conv_str), "  -- ");
                }

                printf("%6.1f | %-9s | %-4s | %s | %5s | 0x%04X | %7.3f | %7.2f | %+6.3f | %6.3f +/- %.3f | %3" PRIu32 " | %-3s\n",
                       (double)(now_us - t0_us) / 1e6,
                       state,
                       continuous_mode ? "CONT" : "1SH",
                       tmp117_avg_label(avg_mode),
                       conv_str,
                       (unsigned)((uint16_t)raw),
                       temp_c,
                       temp_f,
                       dt_base,
                       temp_st.mean,
                       stats_std(&temp_st),
                       (uint32_t)atomic_load(&s_isr_tmp_cnt),
                       ppg_heat_on ? "ON" : "OFF");
            } else {
                i2c_err_cnt++;
            }
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }

    /* Restore low-power shutdown states on exit */
    (void)kx_tmp117_shutdown();
    if (ppg_heat_on && s_max_ok) {
        (void)kx_max30102_set_shutdown(true);
    }

    /* Quantitative Summary Report */
    uint32_t tmp_int_n = (uint32_t)atomic_load(&s_isr_tmp_cnt);
    double span_c = (temp_st.count > 0U) ? (temp_st.max_v - temp_st.min_v) : 0.0;
    double std_c = stats_std(&temp_st);

    const char *verdict = "FAIL";
    if (temp_st.count > 0U && i2c_err_cnt == 0U && dr_timeout_cnt == 0U &&
        temp_st.mean >= 10.0 && temp_st.mean <= 45.0) {
        verdict = (tmp_int_n > 0U) ? "PASS" : "WARN";
    } else if (temp_st.count > 0U) {
        verdict = "WARN";
    }

    printf("\n==================== TMP117 SKIN TEMP REPORT [%s] ====================\n", verdict);
    printf("  DEV_ID=0x%04X | Samples=%" PRIu32 " | TEMP_ALERT(GPIO%d)=%" PRIu32 " | I2C_Err=%" PRIu32 " | DR_Timeout=%" PRIu32 "\n",
           (unsigned)dev_id, temp_st.count, (int)KX_PIN_TEMP_ALERT, tmp_int_n, i2c_err_cnt, dr_timeout_cnt);
    if (temp_st.count > 0U) {
        printf("  Temp  : mean=%.3f C +/- %.4f C | min=%.3f C | max=%.3f C | span=%.3f C\n",
               temp_st.mean, std_c, temp_st.min_v, temp_st.max_v, span_c);
    }
    if (conv_st.count > 0U) {
        printf("  Conv  : mean=%.1f ms [min=%.1f, max=%.1f ms]\n",
               conv_st.mean, conv_st.min_v, conv_st.max_v);
    }
    if (temp_st.count > 0U && tmp_int_n == 0U) {
        printf("  [WARN] No TEMP_ALERT pulses on GPIO%d -> check FPC pin 9 & R5 (10k pull-up).\n",
               (int)KX_PIN_TEMP_ALERT);
    }
    if (span_c >= 1.5) {
        printf("  [INFO] Strong thermal response detected (span=%.2f C) -> sensor reacts to skin contact.\n", span_c);
    } else if (temp_st.count >= 5U && std_c <= 0.03) {
        printf("  [INFO] Low noise floor (std=%.4f C <= 0.03 C) -> TMP117 stable at rest.\n", std_c);
    }
    printf("========================================================================\n");
}

static const char *lis2dw12_fs_label(kx_lis2dw12_fs_t fs) {
    switch (fs) {
    case KX_LIS2DW12_FS_2G:  return " 2g";
    case KX_LIS2DW12_FS_4G:  return " 4g";
    case KX_LIS2DW12_FS_8G:  return " 8g";
    case KX_LIS2DW12_FS_16G: return "16g";
    default:                 return " 4g";
    }
}

static uint8_t lis2dw12_default_watermark(kx_lis2dw12_odr_t odr) {
    switch (odr) {
    case KX_LIS2DW12_ODR_12P5HZ: return 12U;
    case KX_LIS2DW12_ODR_25HZ:   return 25U;
    case KX_LIS2DW12_ODR_50HZ:   return 25U;
    case KX_LIS2DW12_ODR_100HZ:  return 25U;
    default:                     return 25U;
    }
}

static const char *lis2dw12_motion_state_label(float mag_g, float enmo_mg, float dz_deg) {
    if (mag_g < 0.35f) return "FREEFALL";
    /* Exact KxWatch ANSI/CTA/NSF-2110 SFI immobility rule: ENMO < 20 mg AND |dZ| < 5 deg */
    if (enmo_mg < 20.0f) {
        return (dz_deg >= 5.0f) ? "TILT" : "IMMOBILE";
    }
    if (enmo_mg < 150.0f) return "MOVING";
    return "ACTIVE";
}

static const char *lis2dw12_orientation_label(float ax, float ay, float az) {
    float abs_x = fabsf(ax);
    float abs_y = fabsf(ay);
    float abs_z = fabsf(az);
    if (abs_z >= 0.85f && abs_z > abs_x && abs_z > abs_y) return (az >= 0.0f) ? "+Z UP" : "-Z DOWN";
    if (abs_x >= 0.85f && abs_x > abs_y && abs_x > abs_z) return (ax >= 0.0f) ? "+X UP" : "-X DOWN";
    if (abs_y >= 0.85f && abs_y > abs_x && abs_y > abs_z) return (ay >= 0.0f) ? "+Y UP" : "-Y DOWN";
    return "TILTED";
}

/**
 * Dedicated Live Accelerometer & Motion Monitor for LIS2DW12 (0x19/0x18, GPIO7 ACC_INT1).
 * Mirror of MAX30102 Live HR Monitor ('r') and TMP117 Live Temp Monitor ('t'):
 * real-time 1 Hz XYZ/||a||/ENMO/Z-angle readout, hardware FIFO watermark ISR verification,
 * ODR/FS/Low-Noise switching, Wake-on-Motion (Deep Sleep EXT1) test, and static 1g check.
 */
static void run_live_acc_monitor(void) {
    printf("\n[ACC LIVE] Starting real-time Accelerometer & Motion Monitor (LIS2DW12, GPIO%d ACC_INT1)...\n",
           (int)KX_PIN_ACC_INT1);
    printf("           Tilt/move board to test ENMO, Z-angle (SFI), FIFO INT1, and Wake-on-Motion.\n");
    printf("           Keys: 'f' FS(2/4/8/16g), 'o' ODR(12.5..100Hz), 'n' LowNoise, 'w' FIFO/WoM, '+'/'-' WoM-Ths, 'c' 1g-Check, 'z' Reset, 'q' Stop\n");

    flush_input_buffer();
    install_sensor_interrupts_once();

    i2c_master_bus_handle_t b0 = kx_board_i2c0_get_bus();
    esp_err_t err = kx_lis2dw12_init(b0);
    if (err != ESP_OK) {
        s_lis_ok = false;
        printf("[ACC LIVE] LIS2DW12 init FAILED (%s) — check FPC10 cable, 3V3_SENS, and I2C0 pull-ups.\n",
               esp_err_to_name(err));
        return;
    }

    /* Keep MAX30102 in shutdown during dedicated ACC bench test */
    if (s_max_ok) {
        (void)kx_max30102_set_shutdown(true);
    }

    kx_lis2dw12_odr_t odr = KX_LIS2DW12_ODR_25HZ;
    kx_lis2dw12_fs_t fs = KX_LIS2DW12_FS_4G;
    bool low_noise = false;
    bool wom_mode = false;
    uint8_t wom_ths = 3U; /* 3 LSB * (4g/64) = 187.5 mg */
    uint8_t wm = lis2dw12_default_watermark(odr);

    err = kx_lis2dw12_config_fifo_ex(odr, fs, low_noise, wm);
    if (err != ESP_OK) {
        s_lis_ok = false;
        printf("[ACC LIVE] LIS2DW12 FIFO config FAILED (%s)\n", esp_err_to_name(err));
        return;
    }
    s_lis_ok = true;

    uint8_t who = 0, c1 = 0, c4 = 0, c6 = 0, fctrl = 0;
    (void)kx_lis2dw12_read_who_am_i(&who);
    (void)kx_lis2dw12_read_ctrl_regs(&c1, &c4, &c6, &fctrl);
    uint8_t lis_addr = kx_lis2dw12_get_i2c_addr();

    printf("[ACC LIVE] WHO_AM_I=0x%02X | Addr=0x%02X (8-bit W=0x%02X/R=0x%02X) | I2C=%lu kHz | "
           "CTRL1=0x%02X CTRL4=0x%02X CTRL6=0x%02X FIFO=0x%02X | GPIO%d=%d\n",
           who, lis_addr, (unsigned)(lis_addr << 1), (unsigned)((lis_addr << 1) | 1U),
           (unsigned long)(kx_lis2dw12_get_i2c_freq_hz() / 1000U),
           c1, c4, c6, fctrl, (int)KX_PIN_ACC_INT1, gpio_get_level(KX_PIN_ACC_INT1));

    /* Discard initial FIFO contents & reset ISR counter */
    vTaskDelay(pdMS_TO_TICKS(100));
    uint16_t dummy_cnt = 0;
    (void)kx_lis2dw12_read_fifo(s_acc_buf, KX_MAX_BATCH_SAMPLES, &dummy_cnt);
    atomic_store_explicit(&s_isr_acc_cnt, 0U, memory_order_relaxed);

    welford_stats_t mag_st, enmo_st, ax_st, ay_st, az_st, zang_st;
    stats_init(&mag_st);
    stats_init(&enmo_st);
    stats_init(&ax_st);
    stats_init(&ay_st);
    stats_init(&az_st);
    stats_init(&zang_st);

    uint32_t i2c_err_cnt = 0;
    uint32_t fifo_ovr_cnt = 0;
    uint32_t poll_fallback_cnt = 0;
    uint32_t wom_trigger_cnt = 0;
    uint32_t immob_sec_cnt = 0;
    uint32_t total_sec_cnt = 0;
    uint32_t last_isr_seen = 0;

    /* Per-1s display window accumulators */
    uint32_t win_n = 0;
    double win_ax = 0.0, win_ay = 0.0, win_az = 0.0;
    double win_mag = 0.0, win_enmo_mg = 0.0, win_zang = 0.0;
    float prev_zang_deg = 0.0f;
    bool has_prev_zang = false;
    bool wom_triggered_in_sec = false;
    kx_acc_sample_t last_sample = {0};

    int64_t t0_us = esp_timer_get_time();
    int64_t mode_t0_us = t0_us;
    uint32_t mode_samples = 0;
    int64_t last_drain_us = t0_us;
    int64_t next_print_us = t0_us + 1000000LL;

    printf("\nt(s)   | State     | Mode  | FS  |   Ax(g)   Ay(g)   Az(g) | |a|(g) | ENMO(mg) | Zang(d) | dZ(d) | ODR(Hz) | INT | OVR\n");

    while (1) {
        int ch = poll_key_nonblocking();
        if (ch == 'q' || ch == 'Q' || ch == 0x03) {
            printf("\n[ACC LIVE] Stopped by user.\n");
            break;
        } else if (ch == 'f' || ch == 'F') {
            if (wom_mode) {
                printf("[ACC LIVE] Switch back to FIFO mode ('w') to change Full-Scale range.\n");
            } else {
                fs = (kx_lis2dw12_fs_t)(((int)fs + 1) & 0x03);
                if (kx_lis2dw12_config_fifo_ex(odr, fs, low_noise, wm) == ESP_OK) {
                    (void)kx_lis2dw12_read_fifo(s_acc_buf, KX_MAX_BATCH_SAMPLES, &dummy_cnt);
                    last_isr_seen = (uint32_t)atomic_load(&s_isr_acc_cnt);
                    last_drain_us = esp_timer_get_time();
                    printf("[ACC LIVE] Full-Scale -> +/-%.0fg (LowNoise=%s)\n",
                           kx_lis2dw12_fs_to_g(fs), low_noise ? "ON" : "OFF");
                } else {
                    i2c_err_cnt++;
                    printf("[ACC LIVE] Failed to switch Full-Scale\n");
                }
            }
        } else if (ch == 'o' || ch == 'O') {
            if (wom_mode) {
                printf("[ACC LIVE] Switch back to FIFO mode ('w') to change ODR.\n");
            } else {
                if (odr == KX_LIS2DW12_ODR_12P5HZ) odr = KX_LIS2DW12_ODR_25HZ;
                else if (odr == KX_LIS2DW12_ODR_25HZ) odr = KX_LIS2DW12_ODR_50HZ;
                else if (odr == KX_LIS2DW12_ODR_50HZ) odr = KX_LIS2DW12_ODR_100HZ;
                else odr = KX_LIS2DW12_ODR_12P5HZ;
                wm = lis2dw12_default_watermark(odr);
                if (kx_lis2dw12_config_fifo_ex(odr, fs, low_noise, wm) == ESP_OK) {
                    (void)kx_lis2dw12_read_fifo(s_acc_buf, KX_MAX_BATCH_SAMPLES, &dummy_cnt);
                    last_isr_seen = (uint32_t)atomic_load(&s_isr_acc_cnt);
                    mode_t0_us = esp_timer_get_time();
                    mode_samples = 0;
                    last_drain_us = mode_t0_us;
                    printf("[ACC LIVE] ODR -> %.1f Hz (LP2, FIFO WM=%u -> INT1 every ~%.0f ms)\n",
                           kx_lis2dw12_odr_to_hz(odr), (unsigned)wm,
                           1000.0f * (float)wm / kx_lis2dw12_odr_to_hz(odr));
                } else {
                    i2c_err_cnt++;
                    printf("[ACC LIVE] Failed to switch ODR\n");
                }
            }
        } else if (ch == 'n' || ch == 'N') {
            if (wom_mode) {
                printf("[ACC LIVE] Low-Noise toggle applies to FIFO mode ('w' to switch).\n");
            } else {
                low_noise = !low_noise;
                if (kx_lis2dw12_config_fifo_ex(odr, fs, low_noise, wm) == ESP_OK) {
                    (void)kx_lis2dw12_read_fifo(s_acc_buf, KX_MAX_BATCH_SAMPLES, &dummy_cnt);
                    last_isr_seen = (uint32_t)atomic_load(&s_isr_acc_cnt);
                    last_drain_us = esp_timer_get_time();
                    printf("[ACC LIVE] CTRL6 LOW_NOISE -> %s\n", low_noise ? "ON" : "OFF");
                } else {
                    i2c_err_cnt++;
                }
            }
        } else if (ch == 'w' || ch == 'W') {
            wom_mode = !wom_mode;
            if (wom_mode) {
                if (kx_lis2dw12_config_wake_on_motion(wom_ths) == ESP_OK) {
                    uint8_t dummy_wu = 0;
                    (void)kx_lis2dw12_read_status(NULL, NULL, &dummy_wu);
                    last_isr_seen = (uint32_t)atomic_load(&s_isr_acc_cnt);
                    wom_triggered_in_sec = false;
                    printf("[ACC LIVE] Mode -> WAKE-ON-MOTION (12.5 Hz LP1, +/-4g, THS=%u LSB = %.1f mg -> INT1 GPIO%d)\n",
                           (unsigned)wom_ths, (float)wom_ths * 62.5f, (int)KX_PIN_ACC_INT1);
                    printf("[ACC LIVE] Shake or pick up the watch to test Deep-Sleep EXT1 wakeup!\n");
                } else {
                    i2c_err_cnt++;
                    wom_mode = false;
                    printf("[ACC LIVE] Failed to enter Wake-on-Motion mode\n");
                }
            } else {
                wm = lis2dw12_default_watermark(odr);
                if (kx_lis2dw12_config_fifo_ex(odr, fs, low_noise, wm) == ESP_OK) {
                    (void)kx_lis2dw12_read_fifo(s_acc_buf, KX_MAX_BATCH_SAMPLES, &dummy_cnt);
                    last_isr_seen = (uint32_t)atomic_load(&s_isr_acc_cnt);
                    mode_t0_us = esp_timer_get_time();
                    mode_samples = 0;
                    last_drain_us = mode_t0_us;
                    printf("[ACC LIVE] Mode -> FIFO STREAM (%.1f Hz, +/-%.0fg, WM=%u, LN=%s)\n",
                           kx_lis2dw12_odr_to_hz(odr), kx_lis2dw12_fs_to_g(fs),
                           (unsigned)wm, low_noise ? "ON" : "OFF");
                } else {
                    i2c_err_cnt++;
                }
            }
        } else if (ch == '+' || ch == '=') {
            if (wom_mode && wom_ths < 31U) {
                wom_ths++;
                if (kx_lis2dw12_config_wake_on_motion(wom_ths) == ESP_OK) {
                    printf("[ACC LIVE] WoM Threshold -> %u LSB (~%.1f mg @ +/-4g)\n",
                           (unsigned)wom_ths, (float)wom_ths * 62.5f);
                }
            } else if (!wom_mode) {
                printf("[ACC LIVE] '+'/'-' tunes Wake-on-Motion threshold (press 'w' first).\n");
            }
        } else if (ch == '-' || ch == '_') {
            if (wom_mode && wom_ths > 1U) {
                wom_ths--;
                if (kx_lis2dw12_config_wake_on_motion(wom_ths) == ESP_OK) {
                    printf("[ACC LIVE] WoM Threshold -> %u LSB (~%.1f mg @ +/-4g)\n",
                           (unsigned)wom_ths, (float)wom_ths * 62.5f);
                }
            } else if (!wom_mode) {
                printf("[ACC LIVE] '+'/'-' tunes Wake-on-Motion threshold (press 'w' first).\n");
            }
        } else if (ch == 'c' || ch == 'C') {
            if (mag_st.count > 0U) {
                double err_mg = fabs(mag_st.mean - 1.0) * 1000.0;
                printf("[1G CHECK] Orientation=%s | Mean(X,Y,Z)=(%+.4f, %+.4f, %+.4f)g | "
                       "||a||=%.4fg +/- %.4fg | |1g err|=%.1f mg (%s)\n",
                       lis2dw12_orientation_label((float)ax_st.mean, (float)ay_st.mean, (float)az_st.mean),
                       ax_st.mean, ay_st.mean, az_st.mean,
                       mag_st.mean, stats_std(&mag_st), err_mg,
                       (err_mg <= 60.0) ? "OK" : "CHECK-MOUNT/OFFSET");
            } else {
                printf("[1G CHECK] Waiting for samples...\n");
            }
        } else if (ch == 'z' || ch == 'Z') {
            stats_init(&mag_st);
            stats_init(&enmo_st);
            stats_init(&ax_st);
            stats_init(&ay_st);
            stats_init(&az_st);
            stats_init(&zang_st);
            i2c_err_cnt = 0;
            fifo_ovr_cnt = 0;
            poll_fallback_cnt = 0;
            wom_trigger_cnt = 0;
            immob_sec_cnt = 0;
            total_sec_cnt = 0;
            atomic_store_explicit(&s_isr_acc_cnt, 0U, memory_order_relaxed);
            last_isr_seen = 0;
            mode_t0_us = esp_timer_get_time();
            mode_samples = 0;
            printf("[ACC LIVE] Statistics, OVR & ISR counters reset.\n");
        }

        int64_t now_us = esp_timer_get_time();
        uint32_t cur_isr = (uint32_t)atomic_load(&s_isr_acc_cnt);

        if (!wom_mode) {
            /* Drain FIFO when ACC_INT1 (GPIO7) fires OR after safety fallback period */
            int64_t nom_batch_us = (int64_t)(1000000.0f * (float)wm / kx_lis2dw12_odr_to_hz(odr));
            int64_t fallback_us = nom_batch_us + 250000LL;
            bool isr_fired = (cur_isr != last_isr_seen);
            bool fallback_due = ((now_us - last_drain_us) >= fallback_us);

            if (isr_fired || fallback_due) {
                if (isr_fired) {
                    last_isr_seen = cur_isr;
                } else {
                    poll_fallback_cnt++;
                }
                last_drain_us = now_us;

                uint8_t fifo_stat = 0;
                if (kx_lis2dw12_read_status(NULL, &fifo_stat, NULL) == ESP_OK) {
                    if (fifo_stat & LIS2DW12_FIFO_OVR_BIT) {
                        fifo_ovr_cnt++;
                    }
                }

                uint16_t cnt = 0;
                if (kx_lis2dw12_read_fifo(s_acc_buf, KX_MAX_BATCH_SAMPLES, &cnt) == ESP_OK) {
                    for (uint16_t i = 0; i < cnt; i++) {
                        float ax = s_acc_buf[i].ax_g;
                        float ay = s_acc_buf[i].ay_g;
                        float az = s_acc_buf[i].az_g;
                        float mag = sqrtf(ax * ax + ay * ay + az * az);
                        float enmo_mg = (mag > 1.0f) ? ((mag - 1.0f) * 1000.0f) : 0.0f;
                        float horiz = sqrtf(ax * ax + ay * ay);
                        float zang = atan2f(az, horiz) * 57.2957795f;

                        stats_push(&mag_st, (double)mag);
                        stats_push(&enmo_st, (double)enmo_mg);
                        stats_push(&ax_st, (double)ax);
                        stats_push(&ay_st, (double)ay);
                        stats_push(&az_st, (double)az);
                        stats_push(&zang_st, (double)zang);

                        win_ax += (double)ax;
                        win_ay += (double)ay;
                        win_az += (double)az;
                        win_mag += (double)mag;
                        win_enmo_mg += (double)enmo_mg;
                        win_zang += (double)zang;
                        win_n++;
                        mode_samples++;
                        last_sample = s_acc_buf[i];
                    }
                } else {
                    i2c_err_cnt++;
                }
            }
        } else {
            /* Wake-on-Motion mode: catch hardware INT1 rising edges immediately */
            if (cur_isr != last_isr_seen) {
                last_isr_seen = cur_isr;
                wom_trigger_cnt++;
                wom_triggered_in_sec = true;

                uint8_t wu_src = 0;
                (void)kx_lis2dw12_read_status(NULL, NULL, &wu_src);
                (void)kx_lis2dw12_read_single(&last_sample);
                float mag = sqrtf(last_sample.ax_g * last_sample.ax_g +
                                  last_sample.ay_g * last_sample.ay_g +
                                  last_sample.az_g * last_sample.az_g);
                printf("[WOM #%02" PRIu32 "] GPIO%d INT1 WAKE! Axes=[%c%c%c] | "
                       "XYZ=(%+.2f,%+.2f,%+.2f)g | ||a||=%.3fg | THS=%.1f mg\n",
                       wom_trigger_cnt, (int)KX_PIN_ACC_INT1,
                       (wu_src & LIS2DW12_WU_X_BIT) ? 'X' : '-',
                       (wu_src & LIS2DW12_WU_Y_BIT) ? 'Y' : '-',
                       (wu_src & LIS2DW12_WU_Z_BIT) ? 'Z' : '-',
                       last_sample.ax_g, last_sample.ay_g, last_sample.az_g,
                       mag, (float)wom_ths * 62.5f);
            }
        }

        if (now_us >= next_print_us) {
            double elapsed_s = (double)(now_us - t0_us) / 1e6;

            if (!wom_mode) {
                if (win_n > 0U) {
                    float ax_m = (float)(win_ax / (double)win_n);
                    float ay_m = (float)(win_ay / (double)win_n);
                    float az_m = (float)(win_az / (double)win_n);
                    float mag_m = (float)(win_mag / (double)win_n);
                    float enmo_m = (float)(win_enmo_mg / (double)win_n);
                    float zang_m = (float)(win_zang / (double)win_n);
                    float dz = has_prev_zang ? fabsf(zang_m - prev_zang_deg) : 0.0f;
                    prev_zang_deg = zang_m;
                    has_prev_zang = true;

                    total_sec_cnt++;
                    if (enmo_m < 20.0f && dz < 5.0f) {
                        immob_sec_cnt++;
                    }

                    double mode_s = (double)(now_us - mode_t0_us) / 1e6;
                    double odr_meas = (mode_s > 0.2) ? ((double)mode_samples / mode_s) : 0.0;
                    const char *state = lis2dw12_motion_state_label(mag_m, enmo_m, dz);

                    printf("%6.1f | %-9s | %-5s | %s | %+7.3f %+7.3f %+7.3f | %6.3f | %8.1f | %+7.1f | %5.1f | %7.2f | %3" PRIu32 " | %3" PRIu32 "\n",
                           elapsed_s,
                           state,
                           low_noise ? "F-LN" : "FIFO",
                           lis2dw12_fs_label(fs),
                           ax_m, ay_m, az_m,
                           mag_m, enmo_m, zang_m, dz,
                           odr_meas,
                           (uint32_t)atomic_load(&s_isr_acc_cnt),
                           fifo_ovr_cnt);

                    win_n = 0;
                    win_ax = win_ay = win_az = win_mag = win_enmo_mg = win_zang = 0.0;
                } else {
                    printf("%6.1f | %-9s | %-5s | %s |      --      --      -- |     -- |       -- |      -- |    -- |    0.00 | %3" PRIu32 " | %3" PRIu32 "\n",
                           elapsed_s, "NO-DATA", low_noise ? "F-LN" : "FIFO", lis2dw12_fs_label(fs),
                           (uint32_t)atomic_load(&s_isr_acc_cnt), fifo_ovr_cnt);
                }
            } else {
                /* 1 Hz heartbeat in Wake-on-Motion mode */
                if (kx_lis2dw12_read_single(&last_sample) != ESP_OK) {
                    i2c_err_cnt++;
                }
                float mag = sqrtf(last_sample.ax_g * last_sample.ax_g +
                                  last_sample.ay_g * last_sample.ay_g +
                                  last_sample.az_g * last_sample.az_g);
                float enmo_mg = (mag > 1.0f) ? ((mag - 1.0f) * 1000.0f) : 0.0f;
                float horiz = sqrtf(last_sample.ax_g * last_sample.ax_g +
                                    last_sample.ay_g * last_sample.ay_g);
                float zang = atan2f(last_sample.az_g, horiz) * 57.2957795f;
                float dz = has_prev_zang ? fabsf(zang - prev_zang_deg) : 0.0f;
                prev_zang_deg = zang;
                has_prev_zang = true;

                printf("%6.1f | %-9s | %-5s |  4g | %+7.3f %+7.3f %+7.3f | %6.3f | %8.1f | %+7.1f | %5.1f |   12.50 | %3" PRIu32 " |   -\n",
                       elapsed_s,
                       wom_triggered_in_sec ? "WOM-TRIG" : "WOM-IDLE",
                       "WoM",
                       last_sample.ax_g, last_sample.ay_g, last_sample.az_g,
                       mag, enmo_mg, zang, dz,
                       (uint32_t)atomic_load(&s_isr_acc_cnt));
                wom_triggered_in_sec = false;
            }

            next_print_us += 1000000LL;
        }

        vTaskDelay(pdMS_TO_TICKS(15));
    }

    /* Restore default KxWatch 25 Hz LP2 +/-4g FIFO mode on exit */
    (void)kx_lis2dw12_config_sleep_fifo(25);

    /* Quantitative Summary Report */
    uint32_t acc_int_n = (uint32_t)atomic_load(&s_isr_acc_cnt);
    double total_s = (double)(esp_timer_get_time() - t0_us) / 1e6;
    if (total_s < 0.1) total_s = 0.1;
    double mode_s = (double)(esp_timer_get_time() - mode_t0_us) / 1e6;
    double eff_odr = (mode_s > 0.2 && mode_samples > 0U) ? ((double)mode_samples / mode_s)
                     : ((double)mag_st.count / total_s);
    double mag_std = stats_std(&mag_st);
    double grav_err_mg = (mag_st.count > 0U) ? (fabs(mag_st.mean - 1.0) * 1000.0) : 9999.0;

    const char *verdict = "FAIL";
    if (mag_st.count > 0U && i2c_err_cnt == 0U &&
        mag_st.mean >= 0.85 && mag_st.mean <= 1.15) {
        verdict = (acc_int_n > 0U && fifo_ovr_cnt == 0U) ? "PASS" : "WARN";
    } else if (mag_st.count > 0U || wom_trigger_cnt > 0U) {
        verdict = "WARN";
    }

    printf("\n==================== LIS2DW12 ACCELEROMETER REPORT [%s] ====================\n", verdict);
    printf("  WHO_AM_I=0x%02X | Addr=0x%02X | Samples=%" PRIu32 " (ODR=%.2f Hz) | "
           "ACC_INT1(GPIO%d)=%" PRIu32 " | FIFO_OVR=%" PRIu32 " | I2C_Err=%" PRIu32 "\n",
           who, lis_addr, mag_st.count, eff_odr, (int)KX_PIN_ACC_INT1,
           acc_int_n, fifo_ovr_cnt, i2c_err_cnt);
    if (mag_st.count > 0U) {
        printf("  ||a|| : mean=%.4fg +/- %.4fg [min=%.4fg, max=%.4fg] (|1g err|=%.1f mg)\n",
               mag_st.mean, mag_std, mag_st.min_v, mag_st.max_v, grav_err_mg);
        printf("  Axes  : mean X=%+.3fg, Y=%+.3fg, Z=%+.3fg (%s) | Z-angle mean=%+.1f deg\n",
               ax_st.mean, ay_st.mean, az_st.mean,
               lis2dw12_orientation_label((float)ax_st.mean, (float)ay_st.mean, (float)az_st.mean),
               zang_st.mean);
        printf("  ENMO  : mean=%.1f mg | max=%.1f mg | SFI Immobile=%" PRIu32 "/%" PRIu32 "s (ENMO<20mg & dZ<5deg)\n",
               enmo_st.mean, enmo_st.max_v, immob_sec_cnt, total_sec_cnt);
    }
    if (wom_trigger_cnt > 0U) {
        printf("  WoM   : %" PRIu32 " hardware Wake-on-Motion triggers on GPIO%d (EXT1 Deep Sleep OK)\n",
               wom_trigger_cnt, (int)KX_PIN_ACC_INT1);
    }
    if ((mag_st.count > 0U || wom_mode) && acc_int_n == 0U) {
        printf("  [WARN] No ACC_INT1 pulses on GPIO%d (fallback polls=%" PRIu32 ") -> check FPC pin 8 continuity.\n",
               (int)KX_PIN_ACC_INT1, poll_fallback_cnt);
    }
    if (mag_st.count >= 25U && grav_err_mg <= 60.0 && mag_std <= 0.025) {
        printf("  [INFO] Gravity vector (~1.0g) & low noise floor (std=%.4fg) verified at rest.\n", mag_std);
    }
    if (enmo_st.count > 0U && enmo_st.max_v >= 150.0) {
        printf("  [INFO] Dynamic motion response verified (peak ENMO=%.1f mg).\n", enmo_st.max_v);
    }
    printf("============================================================================\n");
}

/**
 * Rapid 200-iteration I2C0 stress probe to expose marginal pull-ups (1.8V) or loose FPC pins.
 */
static void run_i2c0_stress_test(void) {
    const uint32_t loops = 200U;
    printf("\n[I2C0 STRESS] Running %" PRIu32 " consecutive ID reads on all 3 sensors (400 kHz)...\n", loops);
    detect_and_start_sensors(NULL, NULL, NULL);

    uint32_t lis_ok = 0, max_ok = 0, tmp_ok = 0;
    int64_t t0 = esp_timer_get_time();

    for (uint32_t i = 0; i < loops; i++) {
        uint8_t v8 = 0;
        uint16_t v16 = 0;
        if (s_lis_ok && kx_lis2dw12_read_who_am_i(&v8) == ESP_OK && v8 == LIS2DW12_WHO_AM_I_VAL) lis_ok++;
        if (s_max_ok && kx_max30102_read_part_id(&v8) == ESP_OK && v8 == MAX30102_PART_ID_VAL) max_ok++;
        if (s_tmp_ok && kx_tmp117_read_device_id(&v16) == ESP_OK && (v16 & 0x0FFFU) == TMP117_DEVICE_ID_VAL) tmp_ok++;
        vTaskDelay(pdMS_TO_TICKS(5));
    }

    double dt_ms = (double)(esp_timer_get_time() - t0) / 1000.0;
    printf("[I2C0 STRESS] Done in %.1f ms:\n", dt_ms);
    printf("  LIS2DW12: %" PRIu32 "/%" PRIu32 " (%.1f%%) %s\n",
           lis_ok, loops, 100.0 * (double)lis_ok / loops, (lis_ok == loops) ? "[PASS]" : "[FAIL]");
    printf("  MAX30102: %" PRIu32 "/%" PRIu32 " (%.1f%%) %s\n",
           max_ok, loops, 100.0 * (double)max_ok / loops, (max_ok == loops) ? "[PASS]" : "[FAIL]");
    printf("  TMP117  : %" PRIu32 "/%" PRIu32 " (%.1f%%) %s\n",
           tmp_ok, loops, 100.0 * (double)tmp_ok / loops, (tmp_ok == loops) ? "[PASS]" : "[FAIL]");

    if (s_max_ok) {
        (void)kx_max30102_set_shutdown(true);
    }
}

/**
 * Interactive 15s CST816T Touch Test (verifies inverted GPIO47 reset + TP_INT GPIO8 + coordinates).
 */
static void run_touch_test(void) {
    printf("\n[TOUCH] Testing CST816T for 15s — touch the screen now (press any key to stop)...\n");
    flush_input_buffer();
    install_sensor_interrupts_once();
    atomic_store_explicit(&s_isr_tp_cnt, 0U, memory_order_relaxed);

    esp_err_t err = kx_cst816t_init(kx_board_i2c1_get_bus());
    uint8_t cid = 0;
    if (err == ESP_OK && kx_cst816t_read_chip_id(&cid) == ESP_OK) {
        printf("[TOUCH] CST816T ChipID = 0x%02X (expected 0xB4/0xB5/0xB6)\n", cid);
    } else {
        printf("[TOUCH] Initial probe: %s (touch screen to wake CST816T)\n", esp_err_to_name(err));
    }

    int64_t t_end = esp_timer_get_time() + 15000000LL;
    uint32_t last_int = 0;
    while (esp_timer_get_time() < t_end) {
        if (poll_key_nonblocking() != EOF) {
            break;
        }
        uint32_t cur_int = (uint32_t)atomic_load(&s_isr_tp_cnt);
        if (cur_int != last_int) {
            last_int = cur_int;
            kx_touch_point_t pt = {0};
            if (kx_cst816t_read_point(&pt) == ESP_OK) {
                printf("[TOUCH] INT#%" PRIu32 " | touched=%d gesture=0x%02X x=%u y=%u\n",
                       cur_int, pt.touched ? 1 : 0, pt.gesture, (unsigned)pt.x, (unsigned)pt.y);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    printf("[TOUCH] Total TP_INT(GPIO8) pulses = %" PRIu32 "\n", (uint32_t)atomic_load(&s_isr_tp_cnt));
}

/**
 * Interactive KxWatch Demo UI + Touch Crosshair Test on ST7789 (240x240).
 * Keys: 'r' rotate (0/90/180/270), 'i' invert colors, '+'/'-' backlight, 'q' quit.
 */
static void run_display_ui_demo(void) {
    printf("\n[UI DEMO] Initializing ST7789 (240x240) + KxWatch Demo Watchface...\n");
    printf("          Keys: 'r' Rotate | 'i' Invert | '+'/'-' Backlight | 'q' Exit\n");
    printf("          Tap touchscreen (CST816T) to draw crosshair & see X/Y on LCD.\n");
    flush_input_buffer();
    install_sensor_interrupts_once();
    atomic_store_explicit(&s_isr_tp_cnt, 0U, memory_order_relaxed);

    if (kx_st7789_init() != ESP_OK) {
        printf("[UI DEMO] ST7789 init FAILED!\n");
        return;
    }

    uint8_t bl_pct = 80;
    uint8_t rot = 0;
    bool invert = true;
    kx_st7789_set_backlight(bl_pct);

    /* Optional CST816T touch init (non-fatal if touch FPC disconnected) */
    bool tp_ready = (kx_cst816t_init(kx_board_i2c1_get_bus()) == ESP_OK);
    if (!tp_ready) {
        printf("[UI DEMO] CST816T idle/not detected yet (will read on TP_INT tap).\n");
    }

    uint32_t vbat_mv = 0, vadc_mv = 0;
    uint8_t bat_pct = 88;
    if (board_battery_read_mv_hw(&vbat_mv, &vadc_mv) == ESP_OK && vbat_mv >= 2500U) {
        bat_pct = board_battery_mv_to_pct(vbat_mv);
    }

    bool has_touch = false;
    uint16_t tx = 0, ty = 0;
    uint8_t tgest = 0;
    uint32_t last_tp_int = 0;
    int64_t t0 = esp_timer_get_time();
    int64_t next_redraw_us = 0;

    while (1) {
        int ch = poll_key_nonblocking();
        bool force_redraw = false;

        if (ch == 'q' || ch == 'Q' || ch == 0x03) {
            printf("\n[UI DEMO] Exiting Demo UI.\n");
            break;
        } else if (ch == 'r' || ch == 'R') {
            rot = (uint8_t)((rot + 1U) & 3U);
            kx_st7789_set_rotation(rot);
            printf("[UI DEMO] Rotation -> %u deg\n", (unsigned)rot * 90U);
            force_redraw = true;
        } else if (ch == 'i' || ch == 'I') {
            invert = !invert;
            kx_st7789_set_invert(invert);
            printf("[UI DEMO] Color Invert -> %s\n", invert ? "ON (0x21)" : "OFF (0x20)");
            force_redraw = true;
        } else if (ch == '+' || ch == '=') {
            bl_pct = (bl_pct <= 90U) ? (uint8_t)(bl_pct + 10U) : 100U;
            kx_st7789_set_backlight(bl_pct);
            printf("[UI DEMO] Backlight -> %u%%\n", (unsigned)bl_pct);
            force_redraw = true;
        } else if (ch == '-' || ch == '_') {
            bl_pct = (bl_pct >= 20U) ? (uint8_t)(bl_pct - 10U) : 10U;
            kx_st7789_set_backlight(bl_pct);
            printf("[UI DEMO] Backlight -> %u%%\n", (unsigned)bl_pct);
            force_redraw = true;
        }

        uint32_t cur_tp_int = (uint32_t)atomic_load(&s_isr_tp_cnt);
        if (cur_tp_int != last_tp_int) {
            last_tp_int = cur_tp_int;
            kx_touch_point_t pt = {0};
            if (kx_cst816t_read_point(&pt) == ESP_OK) {
                has_touch = true;
                tx = pt.x;
                ty = pt.y;
                tgest = pt.gesture;
                printf("[UI DEMO] Touch #%02" PRIu32 ": x=%u y=%u gesture=0x%02X\n",
                       cur_tp_int, (unsigned)tx, (unsigned)ty, (unsigned)tgest);
                force_redraw = true;
            }
        }

        int64_t now = esp_timer_get_time();
        if (force_redraw || now >= next_redraw_us) {
            uint32_t elapsed_s = (uint32_t)((now - t0) / 1000000LL);
            uint32_t demo_sec = (21U * 3600U + 30U * 60U + elapsed_s) % 86400U;

            char sub_buf[32];
            snprintf(sub_buf, sizeof(sub_buf), "ROT %u  BL %u%%  INV %s",
                     (unsigned)rot * 90U, (unsigned)bl_pct, invert ? "ON" : "OFF");

            char st_buf[36];
            if (has_touch) {
                snprintf(st_buf, sizeof(st_buf), "TOUCH X=%u Y=%u G=%02X",
                         (unsigned)tx, (unsigned)ty, (unsigned)tgest);
            } else {
                snprintf(st_buf, sizeof(st_buf), "RGBW CHECK  TAP SCREEN");
            }

            kx_ui_watchface_t wf = {
                .badge_text = "DEMO",
                .badge_color = KX_RGB565(56, 214, 255),
                .hour = (uint8_t)(demo_sec / 3600U),
                .minute = (uint8_t)((demo_sec % 3600U) / 60U),
                .second = (uint8_t)(demo_sec % 60U),
                .sub_text = sub_buf,
                .hr_bpm = 72.0f + (float)(elapsed_s % 5U),
                .spo2_pct = 98.0f,
                .temp_c = 35.4f,
                .bat_pct = bat_pct,
                .status_text = st_buf,
                .show_touch_dot = has_touch,
                .touch_x = tx,
                .touch_y = ty,
            };

            esp_err_t err = kx_gfx_draw_watchface(&wf);
            if (err != ESP_OK) {
                printf("[UI DEMO] Draw failed: %s\n", esp_err_to_name(err));
                break;
            }
            next_redraw_us = now + 1000000LL;
        }

        vTaskDelay(pdMS_TO_TICKS(30));
    }
}

static const char *hotkey_action_name(kx_hotkey_action_t act) {
    switch (act) {
    case KX_HOTKEY_SHORT_PRESS:  return "SHORT_PRESS (<0.8s -> Peek 5s)";
    case KX_HOTKEY_HOLD_2S:      return "HOLD_2S (1.8-4.9s -> Toggle Sleep)";
    case KX_HOTKEY_TRIPLE_CLICK: return "TRIPLE_CLICK (3x -> ALERT_SOS)";
    case KX_HOTKEY_HOLD_5S:      return "HOLD_5S (>=5.0s -> ALERT_SOS)";
    default:                     return "NONE";
    }
}

static void print_hotkey_checklist(bool p_short, bool p_hold2, bool p_triple, bool p_hold5,
                                   uint32_t raw_presses) {
    int passed = (p_short ? 1 : 0) + (p_hold2 ? 1 : 0) + (p_triple ? 1 : 0) + (p_hold5 ? 1 : 0);
    printf("\n+---------------- HOTKEY TEST CHECKLIST (%d/4 PASS | raw_press=%" PRIu32 ") ----------------+\n"
           "|  [%s] 1. SHORT_PRESS  (<0.8s)       : Bam nhanh 1 lan -> Peek 5s khi ngu              |\n"
           "|  [%s] 2. HOLD_2S      (1.8s - 4.9s) : Giu ~2s roi tha -> Bat/Tat SLEEP_MONITORING     |\n"
           "|  [%s] 3. TRIPLE_CLICK (3x <450ms)   : Bam nhanh 3 lan -> Kich hoat ALERT_SOS          |\n"
           "|  [%s] 4. HOLD_5S      (>=5.0s)      : Giu lien tuc 5s -> Kich hoat ALERT_SOS          |\n"
           "+--------------------------------------------------------------------------------------+\n",
           passed, raw_presses,
           p_short  ? "PASS" : "    ",
           p_hold2  ? "PASS" : "    ",
           p_triple ? "PASS" : "    ",
           p_hold5  ? "PASS" : "    ");
}

static void run_hotkey_test(void) {
    printf("\n==================== HOTKEY DIAGNOSTIC & 4-GESTURE TEST (GPIO%d) ====================\n",
           (int)KX_PIN_BTN_HOTKEY);
    printf("[HW] PCB gerber-kxwatch_Y2: BTN_HOTKEY = GPIO%d (Active LOW, R35=10k pull-up, C23=100nF)\n",
           (int)KX_PIN_BTN_HOTKEY);
    printf("[HW] Note: GPIO39 mac dinh la JTAG MTCK va KHONG phai RTC GPIO.\n");

    /* Step 1: Electrical pull-up & short-to-GND check (before installing hotkey driver ISR) */
    if (!s_bringup_hotkey_inited) {
        gpio_reset_pin(KX_PIN_BTN_HOTKEY);
        gpio_config_t chk_nopu = {
            .pin_bit_mask = (1ULL << KX_PIN_BTN_HOTKEY),
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        gpio_config(&chk_nopu);
        vTaskDelay(pdMS_TO_TICKS(10));
        int lvl_ext = gpio_get_level(KX_PIN_BTN_HOTKEY);

        gpio_set_pull_mode(KX_PIN_BTN_HOTKEY, GPIO_PULLUP_ONLY);
        vTaskDelay(pdMS_TO_TICKS(10));
        int lvl_int = gpio_get_level(KX_PIN_BTN_HOTKEY);

        printf("[STEP 1 - ELECTRICAL] Idle GPIO39: No-Internal-PU=%d | With-Internal-PU=%d\n",
               lvl_ext, lvl_int);
        if (lvl_ext == 1 && lvl_int == 1) {
            printf("  -> [OK] Dien tro keo len ngoai R35 (10k) & duong mach GPIO39 hoat dong tot (HIGH).\n");
        } else if (lvl_ext == 0 && lvl_int == 1) {
            printf("  -> [WARN] Khong thay pull-up ngoai R35 (nhung pull-up noi 45k keo len duoc 3.3V).\n");
        } else {
            printf("  -> [FAIL] GPIO39 dang bi keo thap (0V) luc tha nut! Kiem tra chap GND tai S4 / C23 / R35.\n");
        }

        esp_err_t err = kx_hotkey_init(bringup_hotkey_cb, NULL);
        if (err != ESP_OK) {
            printf("[ERROR] kx_hotkey_init failed: %s\n", esp_err_to_name(err));
            return;
        }
        s_bringup_hotkey_inited = true;
    } else {
        int lvl = gpio_get_level(KX_PIN_BTN_HOTKEY);
        printf("[STEP 1 - ELECTRICAL] Current idle GPIO39=%d (expected 1 when released)\n", lvl);
    }

    /* Also configure GPIO0 (BOOT) as input for comparison */
    gpio_config_t boot_cfg = {
        .pin_bit_mask = (1ULL << KX_PIN_BOOT_BTN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&boot_cfg);

    bool p_short = false, p_hold2 = false, p_triple = false, p_hold5 = false;
    uint32_t raw_presses = 0;
    int last_raw_hk = gpio_get_level(KX_PIN_BTN_HOTKEY);
    int last_raw_boot = gpio_get_level(KX_PIN_BOOT_BTN);
    int64_t raw_down_us = 0;
    uint32_t seen_seq = (uint32_t)atomic_load_explicit(&s_hotkey_action_seq, memory_order_acquire);

    s_hotkey_test_active = true;
    flush_input_buffer();
    print_hotkey_checklist(p_short, p_hold2, p_triple, p_hold5, raw_presses);
    printf("Controls: Hay nhan nut Hotkey (S4 - GPIO39) tren mach | 's'=doc muc chan | 'r'=reset | 'q'=thoat\n");

    while (1) {
        int ch = poll_key_nonblocking();
        if (ch == 'q' || ch == 'Q') {
            break;
        } else if (ch == 's' || ch == 'S') {
            printf("[SNAP] GPIO39(HOTKEY)=%d | GPIO0(BOOT)=%d\n",
                   gpio_get_level(KX_PIN_BTN_HOTKEY), gpio_get_level(KX_PIN_BOOT_BTN));
        } else if (ch == 'r' || ch == 'R') {
            p_short = p_hold2 = p_triple = p_hold5 = false;
            raw_presses = 0;
            print_hotkey_checklist(p_short, p_hold2, p_triple, p_hold5, raw_presses);
        }

        /* Step 2A: Raw electrical edge monitor (detects presses even if gesture is in dead-zone) */
        int cur_hk = gpio_get_level(KX_PIN_BTN_HOTKEY);
        if (cur_hk != last_raw_hk) {
            int64_t now = esp_timer_get_time();
            if (cur_hk == 0) {
                raw_down_us = now;
                raw_presses++;
                printf("[RAW #%" PRIu32 "] GPIO39: 1 -> 0 (PRESSED)\n", raw_presses);
            } else {
                int64_t held_ms = (raw_down_us > 0) ? ((now - raw_down_us) / 1000LL) : 0;
                printf("[RAW #%" PRIu32 "] GPIO39: 0 -> 1 (RELEASED after %lld ms)\n",
                       raw_presses, (long long)held_ms);
            }
            last_raw_hk = cur_hk;
        }

        int cur_boot = gpio_get_level(KX_PIN_BOOT_BTN);
        if (cur_boot != last_raw_boot) {
            printf("[RAW BOOT] GPIO0: %d -> %d (%s)\n",
                   last_raw_boot, cur_boot, cur_boot == 0 ? "PRESSED" : "RELEASED");
            last_raw_boot = cur_boot;
        }

        /* Step 2B: Production kx_hotkey_init driver action verification + buzzer feedback */
        uint32_t cur_seq = (uint32_t)atomic_load_explicit(&s_hotkey_action_seq, memory_order_acquire);
        if (cur_seq != seen_seq) {
            seen_seq = cur_seq;
            kx_hotkey_action_t act =
                (kx_hotkey_action_t)atomic_load_explicit(&s_hotkey_last_action, memory_order_acquire);
            printf("\n>>> [DRIVER EVENT] %s <<<\n", hotkey_action_name(act));
            switch (act) {
            case KX_HOTKEY_SHORT_PRESS:
                p_short = true;
                kx_buzzer_beep(KX_BUZZER_FREQ_HZ, 70);
                break;
            case KX_HOTKEY_HOLD_2S:
                p_hold2 = true;
                kx_buzzer_beep(KX_BUZZER_FREQ_HZ, 100);
                vTaskDelay(pdMS_TO_TICKS(70));
                kx_buzzer_beep(KX_BUZZER_FREQ_HZ, 100);
                break;
            case KX_HOTKEY_TRIPLE_CLICK:
                p_triple = true;
                for (int i = 0; i < 3; i++) {
                    kx_buzzer_beep(3200, 80);
                    vTaskDelay(pdMS_TO_TICKS(60));
                }
                break;
            case KX_HOTKEY_HOLD_5S:
                p_hold5 = true;
                kx_buzzer_beep(3200, 350);
                break;
            default:
                break;
            }
            print_hotkey_checklist(p_short, p_hold2, p_triple, p_hold5, raw_presses);
            if (p_short && p_hold2 && p_triple && p_hold5) {
                printf("[PASS] Da kiem tra thanh cong ca 4/4 thao tac Hotkey! Nhan 'q' de thoat hoac 'r' de test lai.\n");
            }
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }

    s_hotkey_test_active = false;
    print_hotkey_checklist(p_short, p_hold2, p_triple, p_hold5, raw_presses);
    printf("[HOTKEY TEST] Exited.\n");
}

/**
 * Raw 50 Hz MAX30102 + LIS2DW12 + kx_dsp CSV streamer for PC recording & offline waveform analysis.
 * Format: PPG_RAW,t_ms,red,ir,ax,ay,az,led_r,led_ir,alc,opt,hr_dsp,sqi,coh
 * Keys: 'g' toggle Dual-AGC (default ON), '+'/'-' manual LED PA, 'q' stop.
 */
static void run_raw_ppg_csv_dump(void) {
    flush_input_buffer();
    install_sensor_interrupts_once();
    detect_and_start_sensors(NULL, NULL, NULL);
    if (!s_max_ok) {
        printf("# PPG_ERR,MAX30102_NOT_FOUND\n");
        return;
    }

    uint8_t led_r = BRINGUP_PPG_LED_PA;
    uint8_t led_i = BRINGUP_PPG_LED_PA;
    bool auto_agc = true;
    kx_dsp_epoch_init(&s_bringup_dsp);
    kx_acc_sample_t last_acc = {0.0f, 0.0f, 1.0f};
    kx_ppg_sample_t last_ppg = {0U, 0U};

    int64_t t0 = esp_timer_get_time();
    int64_t next_agc_us = t0 + 500000LL;
    uint64_t sample_idx = 0ULL;

    printf("PPG_HDR,t_ms,red,ir,ax,ay,az,led_r,led_ir,alc,opt,hr_dsp,sqi,coh\n");

    while (1) {
        int ch = poll_key_nonblocking();
        if (ch == 'q' || ch == 'Q' || ch == 0x03) {
            break;
        } else if (ch == 'g' || ch == 'G') {
            auto_agc = !auto_agc;
            printf("# PPG_INFO,AGC=%s\n", auto_agc ? "ON" : "OFF");
        } else if (ch == '+' || ch == '=') {
            auto_agc = false;
            if (led_r <= 0x98U) led_r += 0x08U;
            if (led_i <= 0x98U) led_i += 0x08U;
            (void)kx_max30102_set_led_pa(led_r, led_i);
            printf("# PPG_INFO,LED=0x%02X/0x%02X\n", (unsigned)led_r, (unsigned)led_i);
        } else if (ch == '-' || ch == '_') {
            auto_agc = false;
            if (led_r >= 0x18U) led_r -= 0x08U;
            if (led_i >= 0x18U) led_i -= 0x08U;
            (void)kx_max30102_set_led_pa(led_r, led_i);
            printf("# PPG_INFO,LED=0x%02X/0x%02X\n", (unsigned)led_r, (unsigned)led_i);
        }

        if (s_lis_ok) {
            uint16_t acnt = 0;
            if (kx_lis2dw12_read_fifo(s_acc_buf, KX_MAX_BATCH_SAMPLES, &acnt) == ESP_OK && acnt > 0U) {
                for (uint16_t i = 0; i < acnt; i++) {
                    kx_dsp_feed_acc(&s_bringup_dsp,
                                    s_acc_buf[i].ax_g, s_acc_buf[i].ay_g, s_acc_buf[i].az_g, false);
                }
                last_acc = s_acc_buf[acnt - 1U];
            }
        }

        uint16_t pcnt = 0;
        if (kx_max30102_read_fifo(s_ppg_buf, KX_MAX_BATCH_SAMPLES, &pcnt) == ESP_OK && pcnt > 0U) {
            bool alc = kx_max30102_last_alc_ovf();
            if (alc) {
                kx_dsp_flag_ambient_ovf(&s_bringup_dsp);
            }
            int64_t batch_ms = (esp_timer_get_time() - t0) / 1000LL;
            for (uint16_t i = 0; i < pcnt; i++) {
                kx_dsp_feed_ppg(&s_bringup_dsp, s_ppg_buf[i].red, s_ppg_buf[i].ir, false);
                kx_dsp_live_vitals_t v;
                kx_dsp_get_live_vitals(&s_bringup_dsp, &v);

                int64_t sample_ms = batch_ms - (int64_t)(pcnt - 1U - i) * 20LL;
                if (sample_ms < 0) sample_ms = (int64_t)(sample_idx * 20ULL);
                sample_idx++;

                printf("PPG_RAW,%" PRId64 ",%" PRIu32 ",%" PRIu32 ",%.3f,%.3f,%.3f,%u,%u,%d,%d,%.1f,%u,%.2f\n",
                       sample_ms,
                       s_ppg_buf[i].red, s_ppg_buf[i].ir,
                       last_acc.ax_g, last_acc.ay_g, last_acc.az_g,
                       (unsigned)led_r, (unsigned)led_i,
                       alc ? 1 : 0, v.optical_unstable ? 1 : 0,
                       v.hr_valid ? v.hr_bpm : 0.0f,
                       (unsigned)v.sqi, v.red_ir_coh);
            }
            last_ppg = s_ppg_buf[pcnt - 1U];
        }

        int64_t now = esp_timer_get_time();
        if (auto_agc && now >= next_agc_us) {
            next_agc_us = now + 500000LL;
            kx_dsp_live_vitals_t v_agc;
            kx_dsp_get_live_vitals(&s_bringup_dsp, &v_agc);
            if (v_agc.wearing || last_ppg.ir >= 15000UL) {
                uint8_t nr = led_r, ni = led_i;
                if (last_ppg.red >= 245000UL) {
                    nr = (uint8_t)((nr * 55U) / 100U);
                } else if (v_agc.red_dc < 130000.0f || v_agc.red_dc > 215000.0f) {
                    float dc = (v_agc.red_dc < 5000.0f) ? 5000.0f : v_agc.red_dc;
                    float ratio = 160000.0f / dc;
                    if (ratio > 2.0f) ratio = 2.0f;
                    if (ratio < 0.45f) ratio = 0.45f;
                    int val = (int)((float)nr * ratio + 0.5f);
                    if (val < 0x10) val = 0x10;
                    if (val > 0xA0) val = 0xA0;
                    nr = (uint8_t)val;
                }
                if (last_ppg.ir >= 245000UL) {
                    ni = (uint8_t)((ni * 55U) / 100U);
                } else if (v_agc.ir_dc < 130000.0f || v_agc.ir_dc > 215000.0f) {
                    float dc = (v_agc.ir_dc < 5000.0f) ? 5000.0f : v_agc.ir_dc;
                    float ratio = 160000.0f / dc;
                    if (ratio > 2.0f) ratio = 2.0f;
                    if (ratio < 0.45f) ratio = 0.45f;
                    int val = (int)((float)ni * ratio + 0.5f);
                    if (val < 0x10) val = 0x10;
                    if (val > 0xA0) val = 0xA0;
                    ni = (uint8_t)val;
                }
                if (nr < 0x10U) nr = 0x10U;
                if (ni < 0x10U) ni = 0x10U;
                uint8_t dr = (nr > led_r) ? (nr - led_r) : (led_r - nr);
                uint8_t di = (ni > led_i) ? (ni - led_i) : (led_i - ni);
                if (dr >= 4U || di >= 4U) {
                    if (kx_max30102_set_led_pa(nr, ni) == ESP_OK) {
                        led_r = nr;
                        led_i = ni;
                        next_agc_us = now + 1000000LL;
                    }
                }
            }
        }

        vTaskDelay(pdMS_TO_TICKS(40));
    }

    (void)kx_max30102_set_shutdown(true);
    printf("# PPG_END\n");
}

static void print_menu(void) {
    printf("\n================ KxWatch Bring-up & Sensor Test CLI (gerber-kxwatch_Y2) ================\n"
           "  a : AUTO Sensor Detection & Stability Test (30s soak + ODR + ISR + PASS/FAIL report)\n"
           "  r : LIVE Heart Rate & SpO2 Monitor (1 Hz BPM/SpO2/SQI via kx_dsp, '+'/'-' LED, 'q' stop)\n"
           "  p : RAW PPG 50 Hz CSV Dump (for datalog/record_ppg_raw.py & waveform plotting, 'q' stop)\n"
           "  t : LIVE Skin Temp Monitor (TMP117 1 Hz, 'm' 1SH/CONT, 'a' AVG, 'b' Base, 'p' PPG-Heat)\n"
           "  m : LIVE Accelerometer & Motion Monitor (LIS2DW12 1 Hz, 'f' FS, 'o' ODR, 'n' LN, 'w' WoM, 'c' 1g)\n"
           "  u : LIVE KxWatch Demo UI on ST7789 (Watchface + RGBW + Touch dot, 'r' rot, 'i' inv, 'q' stop)\n"
           "  k : LIVE Hotkey Diagnostic & 4-Gesture Test (GPIO39 pull-up/raw/Short/Hold2s/3x/Hold5s)\n"
           "  7 : LIVE Sensor Monitor (continuous 2 Hz stream + live HR/SpO2/SQI, 'q' stop)\n"
           "  8 : I2C0 Stress Test (200x consecutive ID reads to verify FPC & pull-up stability)\n"
           "  9 : Touch CST816T Test (15s — inverted GPIO47 reset + TP_INT GPIO8 + X/Y)\n"
           "  1 : Test Battery Switched ADC (GPIO2=1 -> 10ms -> GPIO1 -> GPIO2=0)\n"
           "  2 : I2C Scanner (I2C0 Sensors + GPIO47 inverted reset + I2C1 Touch)\n"
           "  3 : Init & Verify Sensor IDs (LIS2DW12=0x44, TMP117=0x0117, MAX30102=0x15)\n"
           "  4 : Test ST7789 RGB Sweep + Backlight PWM Ramp + Demo UI (GPIO48)\n"
           "  5 : Read Single Snapshot (ACC ||a||, TMP117 C, MAX30102 Red/IR)\n"
           "  6 : Test Buzzer (GPIO38) & Read Hotkey (GPIO39) + BOOT (GPIO0)\n"
           "  i : Print Chip / Flash / Octal PSRAM Info\n"
           "  h : Show Menu\n"
           "========================================================================================\n");
}

void kx_bringup_run(void) {
    ESP_LOGI(TAG, "Starting Hardware Bring-up & Sensor Verification Mode...");
    kx_board_init(true);
    kx_board_log_hardware_info();
    kx_buzzer_init();
    install_sensor_interrupts_once();

#if CONFIG_KX_BRINGUP_AUTO_SENSOR_TEST
    /* Run a 15-second automatic sensor detection & stability diagnostic on boot */
    run_sensor_stability_test(15U);
#endif

    print_menu();

    while (1) {
        int ch = poll_key_nonblocking();
        if (ch == EOF) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        switch (ch) {
        case 'a':
        case 'A':
            run_sensor_stability_test(30U);
            print_menu();
            break;

        case 'r':
        case 'R':
            run_live_hr_monitor();
            print_menu();
            break;

        case 'p':
        case 'P':
            run_raw_ppg_csv_dump();
            print_menu();
            break;

        case 't':
        case 'T':
            run_live_temp_monitor();
            print_menu();
            break;

        case 'm':
        case 'M':
            run_live_acc_monitor();
            print_menu();
            break;

        case 'u':
        case 'U':
            run_display_ui_demo();
            print_menu();
            break;

        case 'k':
        case 'K':
            run_hotkey_test();
            print_menu();
            break;

        case '7':
            run_live_sensor_monitor();
            print_menu();
            break;

        case '8':
            run_i2c0_stress_test();
            break;

        case '9':
            run_touch_test();
            break;

        case '1': {
            uint32_t vbat_mv = 0, vadc_mv = 0;
            if (board_battery_read_mv_hw(&vbat_mv, &vadc_mv) == ESP_OK) {
                printf("[BAT] V_ADC = %" PRIu32 " mV | V_Bat = %" PRIu32 " mV (%u%%)\n",
                       vadc_mv, vbat_mv, (unsigned)board_battery_mv_to_pct(vbat_mv));
            } else {
                printf("[BAT] ADC read FAILED!\n");
            }
            break;
        }
        case '2':
            scan_i2c_bus("I2C0 Sensors (GPIO4=SDA, GPIO5=SCL)", kx_board_i2c0_get_bus());
            printf("[TOUCH] Pulsing inverted reset GPIO47 (1->10ms->0->50ms)...\n");
            board_tp_reset();
            scan_i2c_bus("I2C1 Touch (GPIO17=SDA, GPIO18=SCL)", kx_board_i2c1_get_bus());
            break;

        case '3':
            detect_and_start_sensors(NULL, NULL, NULL);
            break;

        case '4':
            printf("[LCD] Init ST7789 + RGB color sweep + BL_PWM ramp + Demo UI...\n");
            if (kx_st7789_init() == ESP_OK) {
                kx_st7789_set_backlight(60);
                const uint16_t colors[4] = {0xF800, 0x07E0, 0x001F, 0xFFFF};
                for (int i = 0; i < 4; i++) {
                    kx_st7789_fill_color(colors[i]);
                    vTaskDelay(pdMS_TO_TICKS(400));
                }
                for (uint8_t b = 0; b <= 100; b += 20) {
                    kx_st7789_set_backlight(b);
                    vTaskDelay(pdMS_TO_TICKS(150));
                }
                kx_st7789_set_backlight(80);
                kx_gfx_draw_demo_screen();
                printf("[LCD] Done! (Demo UI rendered on screen)\n");
            } else {
                printf("[LCD] ST7789 init FAILED!\n");
            }
            break;

        case '5': {
            if (!s_lis_ok && !s_max_ok && !s_tmp_ok) {
                detect_and_start_sensors(NULL, NULL, NULL);
            } else if (s_max_ok) {
                (void)kx_max30102_set_shutdown(false);
            }
            vTaskDelay(pdMS_TO_TICKS(120));

            kx_acc_sample_t acc = {0};
            if (s_lis_ok && kx_lis2dw12_read_single(&acc) == ESP_OK) {
                float mag = sqrtf(acc.ax_g * acc.ax_g + acc.ay_g * acc.ay_g + acc.az_g * acc.az_g);
                printf("[ACC] X=%.3fg Y=%.3fg Z=%.3fg | ||a||=%.3fg\n", acc.ax_g, acc.ay_g, acc.az_g, mag);
            } else {
                printf("[ACC] Read FAILED (sensor not initialized)\n");
            }

            if (s_tmp_ok && kx_tmp117_trigger_oneshot() == ESP_OK) {
                vTaskDelay(pdMS_TO_TICKS(200));
                float tc = 0.0f;
                if (kx_tmp117_read_temp_c(&tc) == ESP_OK) {
                    printf("[TMP] Skin Temp = %.3f C\n", tc);
                } else {
                    printf("[TMP] Read FAILED!\n");
                }
            } else {
                printf("[TMP] Trigger FAILED (sensor not initialized)\n");
            }

            uint16_t cnt = 0;
            if (s_max_ok && kx_max30102_read_fifo(s_ppg_buf, 8, &cnt) == ESP_OK && cnt > 0U) {
                printf("[PPG] Red=%" PRIu32 " IR=%" PRIu32 " (cnt=%u)\n",
                       s_ppg_buf[cnt - 1U].red, s_ppg_buf[cnt - 1U].ir, (unsigned)cnt);
            } else {
                printf("[PPG] No FIFO samples (sensor not ready or I2C error)\n");
            }
            break;
        }
        case '6':
            if (!s_bringup_hotkey_inited) {
                gpio_reset_pin(KX_PIN_BTN_HOTKEY);
                gpio_config_t hk_cfg = {
                    .pin_bit_mask = (1ULL << KX_PIN_BTN_HOTKEY),
                    .mode = GPIO_MODE_INPUT,
                    .pull_up_en = GPIO_PULLUP_ENABLE,
                    .pull_down_en = GPIO_PULLDOWN_DISABLE,
                    .intr_type = GPIO_INTR_DISABLE,
                };
                gpio_config(&hk_cfg);
            }
            printf("[BUZ] Beep 2700Hz 150ms...\n");
            kx_buzzer_beep(KX_BUZZER_FREQ_HZ, 150);
            printf("[BTN] GPIO39 (HOTKEY)=%d | GPIO0 (BOOT)=%d\n",
                   gpio_get_level(KX_PIN_BTN_HOTKEY), gpio_get_level(KX_PIN_BOOT_BTN));
            break;

        case 'i':
        case 'I':
            kx_board_log_hardware_info();
            break;

        case 'h':
        case 'H':
        case '?':
            print_menu();
            break;

        default:
            break;
        }
    }
}
