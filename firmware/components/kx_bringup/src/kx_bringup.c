#include "kx_bringup.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>

#include "board_pins.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kx_board.h"
#include "kx_buzzer_hotkey.h"
#include "kx_cst816t.h"
#include "kx_lis2dw12.h"
#include "kx_max30102.h"
#include "kx_st7789.h"
#include "kx_tmp117.h"

static const char *TAG = "kx_bringup";

static void scan_i2c_bus(const char *name, i2c_master_bus_handle_t bus) {
    printf("\n[I2C SCAN] %s:\n", name);
    if (bus == NULL) {
        printf("  Bus handle NULL!\n");
        return;
    }
    int found = 0;
    for (uint16_t addr = 0x08; addr < 0x78; addr++) {
        if (i2c_master_probe(bus, addr, 30) == ESP_OK) {
            printf("  -> Found device at 0x%02X\n", addr);
            found++;
        }
    }
    if (found == 0) {
        printf("  (No I2C devices responded — check pull-ups R1/R2 and FPC orientation!)\n");
    }
}

static void print_menu(void) {
    printf("\n================ KxWatch Bring-up CLI (gerber-kxwatch_Y2) ================\n"
           "  1 : Test Battery Switched ADC (GPIO2=1 -> 10ms -> GPIO1 -> GPIO2=0)\n"
           "  2 : I2C Scanner (I2C0 Sensors + GPIO47 inverted reset + I2C1 Touch)\n"
           "  3 : Verify Sensor IDs (LIS2DW12=0x44, TMP117=0x0117, MAX30102=0x15)\n"
           "  4 : Test ST7789 RGB Sweep + Backlight PWM Ramp (GPIO48)\n"
           "  5 : Read Raw Sensors (ACC ||a||, TMP117 C, MAX30102 Red/IR)\n"
           "  6 : Test Buzzer (GPIO38) & Read Hotkey (GPIO39) + BOOT (GPIO0)\n"
           "  i : Print Chip / Flash / Octal PSRAM Info\n"
           "  h : Show Menu\n"
           "==========================================================================\n");
}

void kx_bringup_run(void) {
    ESP_LOGI(TAG, "Starting Hardware Bring-up Mode...");
    kx_board_init(true);
    kx_board_log_hardware_info();
    kx_buzzer_init();
    print_menu();

    while (1) {
        int ch = getchar();
        if (ch == EOF) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        switch (ch) {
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

        case '3': {
            i2c_master_bus_handle_t b0 = kx_board_i2c0_get_bus();
            uint8_t who = 0, pid = 0;
            uint16_t tid = 0;
            esp_err_t e1 = kx_lis2dw12_init(b0);
            if (e1 == ESP_OK) kx_lis2dw12_read_who_am_i(&who);
            esp_err_t e2 = kx_tmp117_init(b0);
            if (e2 == ESP_OK) kx_tmp117_read_device_id(&tid);
            esp_err_t e3 = kx_max30102_init(b0);
            if (e3 == ESP_OK) kx_max30102_read_part_id(&pid);
            printf("[ID] LIS2DW12 (0x19): %s (WHO_AM_I=0x%02X, exp 0x44)\n", esp_err_to_name(e1), who);
            printf("[ID] TMP117   (0x48): %s (DEV_ID=0x%04X, exp 0x0117)\n", esp_err_to_name(e2), tid);
            printf("[ID] MAX30102 (0x57): %s (PART_ID=0x%02X, exp 0x15)\n", esp_err_to_name(e3), pid);
            break;
        }
        case '4':
            printf("[LCD] Init ST7789 + RGB color sweep + BL_PWM ramp...\n");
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
                printf("[LCD] Done!\n");
            }
            break;

        case '5': {
            kx_acc_sample_t acc = {0};
            if (kx_lis2dw12_read_single(&acc) == ESP_OK) {
                float mag = sqrtf(acc.ax_g * acc.ax_g + acc.ay_g * acc.ay_g + acc.az_g * acc.az_g);
                printf("[ACC] X=%.3fg Y=%.3fg Z=%.3fg | ||a||=%.3fg\n", acc.ax_g, acc.ay_g, acc.az_g, mag);
            }
            kx_tmp117_trigger_oneshot();
            vTaskDelay(pdMS_TO_TICKS(150));
            float tc = 0.0f;
            if (kx_tmp117_read_temp_c(&tc) == ESP_OK) {
                printf("[TMP] Skin Temp = %.3f C\n", tc);
            }
            kx_ppg_sample_t ppg[4];
            uint16_t cnt = 0;
            if (kx_max30102_read_fifo(ppg, 4, &cnt) == ESP_OK && cnt > 0) {
                printf("[PPG] Red=%" PRIu32 " IR=%" PRIu32 " (cnt=%u)\n", ppg[0].red, ppg[0].ir, (unsigned)cnt);
            }
            break;
        }
        case '6':
            printf("[BUZ] Beep 2700Hz 150ms...\n");
            kx_buzzer_beep(KX_BUZZER_FREQ_HZ, 150);
            printf("[BTN] GPIO39 (HOTKEY)=%d | GPIO0 (BOOT)=%d\n",
                   gpio_get_level(KX_PIN_BTN_HOTKEY), gpio_get_level(KX_PIN_BOOT_BTN));
            break;

        case 'i': case 'I':
            kx_board_log_hardware_info();
            break;

        case 'h': case 'H': case '?':
            print_menu();
            break;

        default:
            break;
        }
    }
}
