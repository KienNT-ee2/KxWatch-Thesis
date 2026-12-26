#include "kx_ui_screens.h"

#if !CONFIG_KX_MOCK_MODE

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "board_pins.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "kx_net_config.h"
#include "kx_pipeline.h"
#include "kx_sys_fsm.h"
#include "lvgl.h"

static const char *TAG = "kx_ui_scr";

/* ============================================================================
 * Dark Smartwatch Palette (P169H002-CTP 240x280 Normally Black IPS, R5 corners)
 * ============================================================================ */
#define C_BG          lv_color_hex(0x090D16)
#define C_BG_NIGHT    lv_color_hex(0x000000)
#define C_BG_SOS      lv_color_hex(0x3B0611)
#define C_CARD        lv_color_hex(0x131C30)
#define C_CARD_DARK   lv_color_hex(0x0E1525)
#define C_BORDER      lv_color_hex(0x253556)
#define C_TEXT        lv_color_hex(0xF4F7FF)
#define C_MUTED       lv_color_hex(0x8A9EC2)
#define C_NIGHT_TEXT  lv_color_hex(0x7D96C4)
#define C_NIGHT_DIM   lv_color_hex(0x465B82)
#define C_CYAN        lv_color_hex(0x38D6FF)
#define C_GREEN       lv_color_hex(0x2ED573)
#define C_RED         lv_color_hex(0xFF4D6D)
#define C_AMBER       lv_color_hex(0xFFB838)
#define C_INDIGO      lv_color_hex(0x6C8CFF)
#define C_INDIGO_BG   lv_color_hex(0x1A2548)

#define HOLD_DURATION_US 1000000LL /* 1.0 s anti-accidental-touch hold */
#define COUNTDOWN_MS     3000LL    /* 3.0 s sleep lock countdown */

/* ============================================================================
 * Hold-to-Confirm Button Helper (smooth fill progress bar inside pill button)
 * ============================================================================ */
typedef void (*hold_action_cb_t)(void);

typedef struct {
    lv_obj_t *btn;
    lv_obj_t *fill;
    lv_obj_t *label;
    const char *idle_text;
    int32_t full_w;
    bool pressing;
    bool triggered;
    int64_t press_start_us;
    hold_action_cb_t on_press_start;
    hold_action_cb_t on_complete;
} hold_btn_t;

static void hold_btn_reset(hold_btn_t *hb) {
    hb->pressing = false;
    hb->triggered = false;
    lv_obj_set_width(hb->fill, 0);
    lv_label_set_text(hb->label, hb->idle_text);
}

static void hold_btn_event_cb(lv_event_t *e) {
    hold_btn_t *hb = (hold_btn_t *)lv_event_get_user_data(e);
    if (hb == NULL) return;
    lv_event_code_t code = lv_event_get_code(e);

    if (code == LV_EVENT_PRESSED) {
        hb->pressing = true;
        hb->triggered = false;
        hb->press_start_us = esp_timer_get_time();
        lv_obj_set_width(hb->fill, 4);
        if (hb->on_press_start != NULL) {
            hb->on_press_start();
        }
    } else if (code == LV_EVENT_PRESSING && hb->pressing && !hb->triggered) {
        int64_t elapsed = esp_timer_get_time() - hb->press_start_us;
        if (elapsed >= HOLD_DURATION_US) {
            hb->triggered = true;
            hb->pressing = false;
            lv_obj_set_width(hb->fill, hb->full_w);
            lv_label_set_text(hb->label, "CONFIRMED!");
            if (hb->on_complete != NULL) {
                hb->on_complete();
            }
        } else {
            int32_t pct = (int32_t)((elapsed * 100LL) / HOLD_DURATION_US);
            int32_t w = (hb->full_w * pct) / 100;
            lv_obj_set_width(hb->fill, w);
            lv_label_set_text_fmt(hb->label, "HOLDING... %d%%", (int)pct);
        }
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (!hb->triggered) {
            hold_btn_reset(hb);
        }
    }
}

static void create_hold_btn(hold_btn_t *hb, lv_obj_t *parent,
                            int32_t x, int32_t y, int32_t w, int32_t h,
                            lv_color_t bg_col, lv_color_t fill_col, lv_color_t border_col,
                            lv_color_t text_col, const lv_font_t *font,
                            const char *idle_text, hold_action_cb_t cb) {
    memset(hb, 0, sizeof(*hb));
    hb->idle_text = idle_text;
    hb->full_w = w;
    hb->on_complete = cb;

    hb->btn = lv_obj_create(parent);
    lv_obj_set_pos(hb->btn, x, y);
    lv_obj_set_size(hb->btn, w, h);
    lv_obj_set_scrollable(hb->btn, false);
    lv_obj_set_clickable(hb->btn, true);
    lv_obj_set_style_pad_all(hb->btn, 0, 0);
    lv_obj_set_style_radius(hb->btn, h / 2, 0);
    lv_obj_set_style_bg_color(hb->btn, bg_col, 0);
    lv_obj_set_style_bg_opa(hb->btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(hb->btn, 2, 0);
    lv_obj_set_style_border_color(hb->btn, border_col, 0);
    lv_obj_set_style_clip_corner(hb->btn, true, 0);

    hb->fill = lv_obj_create(hb->btn);
    lv_obj_set_pos(hb->fill, 0, 0);
    lv_obj_set_size(hb->fill, 0, h);
    lv_obj_set_scrollable(hb->fill, false);
    lv_obj_set_clickable(hb->fill, false);
    lv_obj_set_style_border_width(hb->fill, 0, 0);
    lv_obj_set_style_radius(hb->fill, 0, 0);
    lv_obj_set_style_bg_color(hb->fill, fill_col, 0);
    lv_obj_set_style_bg_opa(hb->fill, LV_OPA_COVER, 0);

    hb->label = lv_label_create(hb->btn);
    lv_label_set_text(hb->label, idle_text);
    lv_obj_set_style_text_font(hb->label, font, 0);
    lv_obj_set_style_text_color(hb->label, text_col, 0);
    lv_obj_center(hb->label);

    lv_obj_add_event_cb(hb->btn, hold_btn_event_cb, LV_EVENT_ALL, hb);
}

/* ============================================================================
 * Screen & Widget Handles
 * ============================================================================ */
static kx_ui_view_t s_cur_view = KX_UI_VIEW_ACTIVE;
static bool s_sos_dismissed = false;

/* Screen 1: ACTIVE_UI (3-page Tileview + dots) */
static lv_obj_t *s_scr_active = NULL;
static lv_obj_t *s_tileview = NULL;
static lv_obj_t *s_dots[3] = {NULL};

/* Page 1: Watchface */
static lv_obj_t *s_wf_wear_dot = NULL;
static lv_obj_t *s_wf_sync_lbl = NULL;
static lv_obj_t *s_wf_bat_lbl = NULL;
static lv_obj_t *s_wf_time_hm = NULL;
static lv_obj_t *s_wf_time_sec = NULL;
static lv_obj_t *s_wf_date = NULL;
static lv_obj_t *s_wf_hr_val = NULL;
static lv_obj_t *s_wf_spo2_val = NULL;
static lv_obj_t *s_wf_temp_val = NULL;
static hold_btn_t s_hb_start_sleep;

/* Page 1 (Tab 2): Health Measure Function List */
static lv_obj_t *s_menu_wear_lbl = NULL;
static lv_obj_t *s_menu_hr_val = NULL;
static lv_obj_t *s_menu_spo2_val = NULL;
static lv_obj_t *s_menu_temp_val = NULL;

/* Dedicated Measurement Screen 1: Live Heart Rate */
static lv_obj_t *s_scr_meas_hr = NULL;
static lv_obj_t *s_mhr_sqi_badge = NULL;
static lv_obj_t *s_mhr_sqi_lbl = NULL;
static lv_obj_t *s_mhr_val = NULL;
static lv_obj_t *s_mhr_status = NULL;
static lv_obj_t *s_mhr_meta = NULL;
static lv_obj_t *s_mhr_chart = NULL;
static lv_chart_series_t *s_mhr_ser = NULL;

/* Dedicated Measurement Screen 2: On-Demand 15s SpO2 Spot-Check */
static lv_obj_t *s_scr_meas_spo2 = NULL;
static lv_obj_t *s_msp_sqi_badge = NULL;
static lv_obj_t *s_msp_sqi_lbl = NULL;
static lv_obj_t *s_msp_arc = NULL;
static lv_obj_t *s_msp_val = NULL;
static lv_obj_t *s_msp_unit = NULL;
static lv_obj_t *s_msp_info_card = NULL;
static lv_obj_t *s_msp_status = NULL;
static lv_obj_t *s_msp_meta = NULL;
static lv_obj_t *s_msp_done_lbl = NULL;
static lv_obj_t *s_msp_retry_btn = NULL;
static lv_obj_t *s_msp_retry_lbl = NULL;

/* Dedicated Measurement Screen 3: Live Body Temp (TMP117 4Hz, PPG Isolated + IR Wear Probe) */
static lv_obj_t *s_scr_meas_temp = NULL;
static lv_obj_t *s_mtp_val = NULL;
static lv_obj_t *s_mtp_status = NULL;
static lv_obj_t *s_mtp_meta = NULL;
static lv_obj_t *s_mtp_chart = NULL;
static lv_chart_series_t *s_mtp_ser = NULL;
static int16_t s_mtp_ref_x100 = KX_INVALID_I16;
static int64_t s_mtp_ref_us = 0;
static bool s_mtp_warming = false;

/* Page 3: Sync & Device Controls */
static lv_obj_t *s_dev_id_lbl = NULL;
static lv_obj_t *s_dev_sync_lbl = NULL;
static lv_obj_t *s_dev_bat_lbl = NULL;
static lv_obj_t *s_dev_wifi_lbl = NULL;
static hold_btn_t s_hb_manual_sos;

/* Screen 6: Wi-Fi Setup Portal (SoftAP 192.168.4.1) */
static lv_obj_t *s_scr_portal = NULL;

/* Screen 2: Sleep Countdown (3 -> 2 -> 1 -> SLEEP_MONITORING) */
static lv_obj_t *s_scr_countdown = NULL;
static lv_obj_t *s_cd_arc = NULL;
static lv_obj_t *s_cd_num = NULL;
static bool s_cd_active = false;
static int64_t s_cd_start_us = 0;

/* Screen 3: Nighttime Peek 5s (Dim 15%) */
static lv_obj_t *s_scr_peek = NULL;
static lv_obj_t *s_peek_time = NULL;
static lv_obj_t *s_peek_dur = NULL;
static lv_obj_t *s_peek_ep = NULL;
static hold_btn_t s_hb_wake_up;

/* Screen 4: Sync Batch */
static lv_obj_t *s_scr_sync = NULL;
static lv_obj_t *s_sync_sub = NULL;

/* Screen 5: SOS Alert */
static lv_obj_t *s_scr_sos = NULL;
static lv_obj_t *s_sos_reason = NULL;
static lv_obj_t *s_sos_vitals = NULL;
static hold_btn_t s_hb_dismiss_sos;

/* ============================================================================
 * UI Action Callbacks -> Dual-Plane FSM
 * ============================================================================ */
static void on_start_sleep_confirmed(void) {
    ESP_LOGI(TAG, "UI Hold 1s confirmed -> 3s Sleep Countdown");
    hold_btn_reset(&s_hb_start_sleep);
    s_cd_active = true;
    s_cd_start_us = esp_timer_get_time();
    lv_arc_set_value(s_cd_arc, 100);
    lv_label_set_text(s_cd_num, "3");
    kx_ui_screens_show(KX_UI_VIEW_COUNTDOWN);
}

static void on_countdown_cancel_cb(lv_event_t *e) {
    (void)e;
    if (s_cd_active) {
        ESP_LOGI(TAG, "Sleep countdown cancelled by user tap");
        s_cd_active = false;
        kx_ui_screens_show(KX_UI_VIEW_ACTIVE);
    }
}

static void on_wake_up_press_start(void) {
    /* Extend 5s Peek timeout so user never gets cut off mid-hold */
    kx_sys_fsm_request_peek();
}

static void on_wake_up_confirmed(void) {
    ESP_LOGI(TAG, "UI Peek Hold 1s WAKE UP -> TIB_END (KX_TRIG_TOUCHSCREEN)");
    hold_btn_reset(&s_hb_wake_up);
    kx_sys_fsm_stop_sleep(KX_TRIG_TOUCHSCREEN);
}

static void on_sync_now_clicked(lv_event_t *e) {
    (void)e;
    ESP_LOGI(TAG, "UI SYNC NOW tapped");
    kx_sys_fsm_request_sync();
}

static void on_wifi_setup_clicked(lv_event_t *e) {
    (void)e;
    ESP_LOGI(TAG, "UI WIFI SETUP tapped");
    kx_sys_fsm_start_wifi_portal();
}

static void on_portal_exit_clicked(lv_event_t *e) {
    (void)e;
    ESP_LOGI(TAG, "UI WIFI SETUP EXIT tapped");
    kx_sys_fsm_stop_wifi_portal();
}

static void on_ring_buzzer_clicked(lv_event_t *e) {
    (void)e;
    ESP_LOGI(TAG, "UI RING BUZZER tapped");
    kx_sys_fsm_ring_buzzer();
}

static void on_manual_sos_confirmed(void) {
    ESP_LOGW(TAG, "UI Hold 1s SOS confirmed!");
    hold_btn_reset(&s_hb_manual_sos);
    kx_sys_fsm_trigger_sos(KX_ALERT_SOS_BUTTON, 2, KX_INVALID_U16, KX_INVALID_U16, KX_INVALID_I16);
}

static void on_dismiss_sos_confirmed(void) {
    ESP_LOGI(TAG, "UI SOS overlay dismissed");
    hold_btn_reset(&s_hb_dismiss_sos);
    s_sos_dismissed = true;
}

static void clear_chart_series(lv_obj_t *chart, lv_chart_series_t *ser, uint16_t n) {
    if (chart == NULL || ser == NULL) return;
    for (uint16_t i = 0; i < n; i++) {
        lv_chart_set_next_value(chart, ser, LV_CHART_POINT_NONE);
    }
    lv_chart_refresh(chart);
}

static void on_open_meas_hr_cb(lv_event_t *e) {
    (void)e;
    ESP_LOGI(TAG, "Tab 2 -> Opening Dedicated HEART RATE mode");
    clear_chart_series(s_mhr_chart, s_mhr_ser, 20);
    kx_pipeline_set_meas_mode(KX_MEAS_MODE_HR);
    kx_ui_screens_show(KX_UI_VIEW_MEAS_HR);
}

static void on_open_meas_spo2_cb(lv_event_t *e) {
    (void)e;
    ESP_LOGI(TAG, "Tab 2 -> Starting On-Demand 15s SpO2 spot-check");
    kx_pipeline_start_spo2_spot();
    kx_ui_screens_show(KX_UI_VIEW_MEAS_SPO2);
}

static void on_spo2_remeasure_cb(lv_event_t *e) {
    (void)e;
    ESP_LOGI(TAG, "SpO2 Screen -> Re-measure 15s spot-check");
    kx_pipeline_start_spo2_spot();
}

static void on_open_meas_temp_cb(lv_event_t *e) {
    (void)e;
    ESP_LOGI(TAG, "Tab 2 -> Opening Dedicated BODY TEMP mode (TMP117 4Hz + IR Wear Probe)");
    s_mtp_ref_x100 = KX_INVALID_I16;
    s_mtp_ref_us = 0;
    s_mtp_warming = false;
    clear_chart_series(s_mtp_chart, s_mtp_ser, 20);
    kx_pipeline_set_meas_mode(KX_MEAS_MODE_TEMP);
    kx_ui_screens_show(KX_UI_VIEW_MEAS_TEMP);
}

static void on_meas_back_cb(lv_event_t *e) {
    (void)e;
    kx_ui_screens_exit_meas_mode();
}

static void on_tile_changed_cb(lv_event_t *e) {
    lv_obj_t *tv = lv_event_get_target_obj(e);
    lv_obj_t *act = lv_tileview_get_tile_active(tv);
    int32_t col = lv_obj_get_x(act) / KX_LCD_H_RES;
    if (col < 0) col = 0;
    if (col > 2) col = 2;

    for (int i = 0; i < 3; i++) {
        if (s_dots[i] != NULL) {
            lv_obj_set_style_bg_color(s_dots[i], (i == col) ? C_CYAN : C_BORDER, 0);
            lv_obj_set_width(s_dots[i], (i == col) ? 14 : 6);
        }
    }
}

/* Helper to create styled rounded dark card */
static lv_obj_t *make_card(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h,
                           int32_t radius, lv_color_t border_col) {
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_set_pos(c, x, y);
    lv_obj_set_size(c, w, h);
    lv_obj_set_scrollable(c, false);
    lv_obj_set_style_pad_all(c, 0, 0);
    lv_obj_set_style_radius(c, radius, 0);
    lv_obj_set_style_bg_color(c, C_CARD, 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(c, 1, 0);
    lv_obj_set_style_border_color(c, border_col, 0);
    return c;
}

/* ============================================================================
 * Build Individual Screens
 * ============================================================================ */
static void build_active_screen(void) {
    s_scr_active = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr_active, C_BG, 0);
    lv_obj_set_style_bg_opa(s_scr_active, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_scr_active, false);

    s_tileview = lv_tileview_create(s_scr_active);
    lv_obj_set_size(s_tileview, KX_LCD_H_RES, KX_LCD_V_RES);
    lv_obj_set_style_bg_opa(s_tileview, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollbar_mode(s_tileview, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_event_cb(s_tileview, on_tile_changed_cb, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *t0 = lv_tileview_add_tile(s_tileview, 0, 0, LV_DIR_RIGHT);
    lv_obj_t *t1 = lv_tileview_add_tile(s_tileview, 1, 0, LV_DIR_LEFT | LV_DIR_RIGHT);
    lv_obj_t *t2 = lv_tileview_add_tile(s_tileview, 2, 0, LV_DIR_LEFT);
    lv_obj_set_style_pad_all(t0, 0, 0);
    lv_obj_set_style_pad_all(t1, 0, 0);
    lv_obj_set_style_pad_all(t2, 0, 0);

    /* ---------- PAGE 0: WATCHFACE ---------- */
    /* Top safe-zone bar (y = 14..32) */
    s_wf_wear_dot = lv_obj_create(t0);
    lv_obj_set_pos(s_wf_wear_dot, 16, 19);
    lv_obj_set_size(s_wf_wear_dot, 8, 8);
    lv_obj_set_style_radius(s_wf_wear_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(s_wf_wear_dot, 0, 0);
    lv_obj_set_style_bg_color(s_wf_wear_dot, C_GREEN, 0);

    lv_obj_t *brand = lv_label_create(t0);
    lv_label_set_text(brand, "KxWatch");
    lv_obj_set_pos(brand, 28, 15);
    lv_obj_set_style_text_font(brand, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(brand, C_CYAN, 0);

    s_wf_sync_lbl = lv_label_create(t0);
    lv_label_set_text(s_wf_sync_lbl, LV_SYMBOL_WIFI);
    lv_obj_set_pos(s_wf_sync_lbl, 148, 15);
    lv_obj_set_style_text_font(s_wf_sync_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_wf_sync_lbl, C_AMBER, 0);

    s_wf_bat_lbl = lv_label_create(t0);
    lv_label_set_text(s_wf_bat_lbl, "80% " LV_SYMBOL_BATTERY_3);
    lv_obj_align(s_wf_bat_lbl, LV_ALIGN_TOP_RIGHT, -14, 15);
    lv_obj_set_style_text_font(s_wf_bat_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_wf_bat_lbl, C_GREEN, 0);

    /* Hero Clock Card (y = 38..134) */
    lv_obj_t *clk_card = make_card(t0, 12, 38, 216, 96, 16, C_BORDER);
    s_wf_time_hm = lv_label_create(clk_card);
    lv_label_set_text(s_wf_time_hm, "00:00");
    lv_obj_set_style_text_font(s_wf_time_hm, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_wf_time_hm, C_TEXT, 0);
    lv_obj_align(s_wf_time_hm, LV_ALIGN_TOP_MID, -14, 10);

    s_wf_time_sec = lv_label_create(clk_card);
    lv_label_set_text(s_wf_time_sec, ":00");
    lv_obj_set_style_text_font(s_wf_time_sec, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_wf_time_sec, C_CYAN, 0);
    lv_obj_align_to(s_wf_time_sec, s_wf_time_hm, LV_ALIGN_OUT_RIGHT_BOTTOM, 4, -8);

    s_wf_date = lv_label_create(clk_card);
    lv_label_set_text(s_wf_date, "SLEEP HEALTH  •  READY");
    lv_obj_set_style_text_font(s_wf_date, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_wf_date, C_MUTED, 0);
    lv_obj_align(s_wf_date, LV_ALIGN_BOTTOM_MID, 0, -10);

    /* 3 Compact Vital Cards (y = 142..202) */
    const int32_t cw = 68, ch = 60, cy = 142;
    lv_obj_t *c_hr = make_card(t0, 12, cy, cw, ch, 12, C_RED);
    lv_obj_t *l_hr_t = lv_label_create(c_hr);
    lv_label_set_text(l_hr_t, "HR");
    lv_obj_set_style_text_font(l_hr_t, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(l_hr_t, C_RED, 0);
    lv_obj_align(l_hr_t, LV_ALIGN_TOP_MID, 0, 5);
    s_wf_hr_val = lv_label_create(c_hr);
    lv_label_set_text(s_wf_hr_val, "--");
    lv_obj_set_style_text_font(s_wf_hr_val, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_wf_hr_val, C_TEXT, 0);
    lv_obj_align(s_wf_hr_val, LV_ALIGN_CENTER, 0, 4);
    lv_obj_t *l_hr_u = lv_label_create(c_hr);
    lv_label_set_text(l_hr_u, "bpm");
    lv_obj_set_style_text_font(l_hr_u, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(l_hr_u, C_MUTED, 0);
    lv_obj_align(l_hr_u, LV_ALIGN_BOTTOM_MID, 0, -3);

    lv_obj_t *c_sp = make_card(t0, 86, cy, cw, ch, 12, C_CYAN);
    lv_obj_t *l_sp_t = lv_label_create(c_sp);
    lv_label_set_text(l_sp_t, "SpO2");
    lv_obj_set_style_text_font(l_sp_t, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(l_sp_t, C_CYAN, 0);
    lv_obj_align(l_sp_t, LV_ALIGN_TOP_MID, 0, 5);
    s_wf_spo2_val = lv_label_create(c_sp);
    lv_label_set_text(s_wf_spo2_val, "--");
    lv_obj_set_style_text_font(s_wf_spo2_val, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_wf_spo2_val, C_TEXT, 0);
    lv_obj_align(s_wf_spo2_val, LV_ALIGN_CENTER, 0, 4);
    lv_obj_t *l_sp_u = lv_label_create(c_sp);
    lv_label_set_text(l_sp_u, "%");
    lv_obj_set_style_text_font(l_sp_u, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(l_sp_u, C_MUTED, 0);
    lv_obj_align(l_sp_u, LV_ALIGN_BOTTOM_MID, 0, -3);

    lv_obj_t *c_tp = make_card(t0, 160, cy, cw, ch, 12, C_AMBER);
    lv_obj_t *l_tp_t = lv_label_create(c_tp);
    lv_label_set_text(l_tp_t, "TEMP");
    lv_obj_set_style_text_font(l_tp_t, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(l_tp_t, C_AMBER, 0);
    lv_obj_align(l_tp_t, LV_ALIGN_TOP_MID, 0, 5);
    s_wf_temp_val = lv_label_create(c_tp);
    lv_label_set_text(s_wf_temp_val, "--");
    lv_obj_set_style_text_font(s_wf_temp_val, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_wf_temp_val, C_TEXT, 0);
    lv_obj_align(s_wf_temp_val, LV_ALIGN_CENTER, 0, 4);
    lv_obj_t *l_tp_u = lv_label_create(c_tp);
    lv_label_set_text(l_tp_u, "deg C");
    lv_obj_set_style_text_font(l_tp_u, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(l_tp_u, C_MUTED, 0);
    lv_obj_align(l_tp_u, LV_ALIGN_BOTTOM_MID, 0, -3);

    /* Hold 1s Start Sleep Pill (y = 210..254) */
    create_hold_btn(&s_hb_start_sleep, t0, 14, 210, 212, 44,
                    C_INDIGO_BG, C_INDIGO, C_INDIGO, C_TEXT,
                    &lv_font_montserrat_14, "HOLD 1s  •  START SLEEP",
                    on_start_sleep_confirmed);

    /* ---------- PAGE 1 (TAB 2): HEALTH MEASURE FUNCTION LIST ---------- */
    lv_obj_t *m_hdr = lv_label_create(t1);
    lv_label_set_text(m_hdr, "HEALTH MEASURE");
    lv_obj_set_pos(m_hdr, 14, 15);
    lv_obj_set_style_text_font(m_hdr, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(m_hdr, C_CYAN, 0);

    s_menu_wear_lbl = lv_label_create(t1);
    lv_label_set_text(s_menu_wear_lbl, "OFF WRIST");
    lv_obj_align(s_menu_wear_lbl, LV_ALIGN_TOP_RIGHT, -14, 16);
    lv_obj_set_style_text_font(s_menu_wear_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_menu_wear_lbl, C_MUTED, 0);

    /* Item 1: Live Heart Rate (y = 44..106) */
    lv_obj_t *btn_mhr = lv_button_create(t1);
    lv_obj_set_pos(btn_mhr, 12, 44);
    lv_obj_set_size(btn_mhr, 216, 62);
    lv_obj_set_style_pad_all(btn_mhr, 0, 0);
    lv_obj_set_style_radius(btn_mhr, 14, 0);
    lv_obj_set_style_bg_color(btn_mhr, C_CARD, 0);
    lv_obj_set_style_bg_color(btn_mhr, lv_color_hex(0x231726), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(btn_mhr, 2, 0);
    lv_obj_set_style_border_color(btn_mhr, C_RED, 0);
    lv_obj_add_event_cb(btn_mhr, on_open_meas_hr_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *mhr_t = lv_label_create(btn_mhr);
    lv_label_set_text(mhr_t, "1. HEART RATE");
    lv_obj_set_pos(mhr_t, 12, 11);
    lv_obj_set_style_text_font(mhr_t, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(mhr_t, C_RED, 0);

    lv_obj_t *mhr_s = lv_label_create(btn_mhr);
    lv_label_set_text(mhr_s, "Live BPM & Trend");
    lv_obj_set_pos(mhr_s, 12, 34);
    lv_obj_set_style_text_font(mhr_s, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(mhr_s, C_MUTED, 0);

    s_menu_hr_val = lv_label_create(btn_mhr);
    lv_label_set_text(s_menu_hr_val, "-- >");
    lv_obj_align(s_menu_hr_val, LV_ALIGN_RIGHT_MID, -12, 0);
    lv_obj_set_style_text_font(s_menu_hr_val, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_menu_hr_val, C_TEXT, 0);

    /* Item 2: Live SpO2 (y = 116..178) */
    lv_obj_t *btn_msp = lv_button_create(t1);
    lv_obj_set_pos(btn_msp, 12, 116);
    lv_obj_set_size(btn_msp, 216, 62);
    lv_obj_set_style_pad_all(btn_msp, 0, 0);
    lv_obj_set_style_radius(btn_msp, 14, 0);
    lv_obj_set_style_bg_color(btn_msp, C_CARD, 0);
    lv_obj_set_style_bg_color(btn_msp, lv_color_hex(0x13283A), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(btn_msp, 2, 0);
    lv_obj_set_style_border_color(btn_msp, C_CYAN, 0);
    lv_obj_add_event_cb(btn_msp, on_open_meas_spo2_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *msp_t = lv_label_create(btn_msp);
    lv_label_set_text(msp_t, "2. BLOOD OXYGEN");
    lv_obj_set_pos(msp_t, 12, 11);
    lv_obj_set_style_text_font(msp_t, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(msp_t, C_CYAN, 0);

    lv_obj_t *msp_s = lv_label_create(btn_msp);
    lv_label_set_text(msp_s, "Tap to measure (15s)");
    lv_obj_set_pos(msp_s, 12, 34);
    lv_obj_set_style_text_font(msp_s, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(msp_s, C_MUTED, 0);

    s_menu_spo2_val = lv_label_create(btn_msp);
    lv_label_set_text(s_menu_spo2_val, "--% >");
    lv_obj_align(s_menu_spo2_val, LV_ALIGN_RIGHT_MID, -12, 0);
    lv_obj_set_style_text_font(s_menu_spo2_val, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_menu_spo2_val, C_TEXT, 0);

    /* Item 3: Live Body Temp (y = 188..250) */
    lv_obj_t *btn_mtp = lv_button_create(t1);
    lv_obj_set_pos(btn_mtp, 12, 188);
    lv_obj_set_size(btn_mtp, 216, 62);
    lv_obj_set_style_pad_all(btn_mtp, 0, 0);
    lv_obj_set_style_radius(btn_mtp, 14, 0);
    lv_obj_set_style_bg_color(btn_mtp, C_CARD, 0);
    lv_obj_set_style_bg_color(btn_mtp, lv_color_hex(0x2A2315), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(btn_mtp, 2, 0);
    lv_obj_set_style_border_color(btn_mtp, C_AMBER, 0);
    lv_obj_add_event_cb(btn_mtp, on_open_meas_temp_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *mtp_t = lv_label_create(btn_mtp);
    lv_label_set_text(mtp_t, "3. BODY TEMP");
    lv_obj_set_pos(mtp_t, 12, 11);
    lv_obj_set_style_text_font(mtp_t, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(mtp_t, C_AMBER, 0);

    lv_obj_t *mtp_s = lv_label_create(btn_mtp);
    lv_label_set_text(mtp_s, "TMP117 4Hz (Isolated)");
    lv_obj_set_pos(mtp_s, 12, 34);
    lv_obj_set_style_text_font(mtp_s, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(mtp_s, C_MUTED, 0);

    s_menu_temp_val = lv_label_create(btn_mtp);
    lv_label_set_text(s_menu_temp_val, "--.- >");
    lv_obj_align(s_menu_temp_val, LV_ALIGN_RIGHT_MID, -12, 0);
    lv_obj_set_style_text_font(s_menu_temp_val, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_menu_temp_val, C_TEXT, 0);

    /* ---------- PAGE 2: SYNC & DEVICE ---------- */
    lv_obj_t *dev_hdr = lv_label_create(t2);
    lv_label_set_text(dev_hdr, "SYNC & DEVICE");
    lv_obj_set_pos(dev_hdr, 14, 15);
    lv_obj_set_style_text_font(dev_hdr, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(dev_hdr, C_CYAN, 0);

    s_dev_id_lbl = lv_label_create(t2);
    lv_label_set_text(s_dev_id_lbl, "#----");
    lv_obj_align(s_dev_id_lbl, LV_ALIGN_TOP_RIGHT, -14, 15);
    lv_obj_set_style_text_font(s_dev_id_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_dev_id_lbl, C_MUTED, 0);

    lv_obj_t *info_card = make_card(t2, 12, 40, 216, 86, 14, C_BORDER);
    s_dev_sync_lbl = lv_label_create(info_card);
    lv_label_set_text(s_dev_sync_lbl, LV_SYMBOL_REFRESH "  SYNC: READY");
    lv_obj_set_pos(s_dev_sync_lbl, 12, 12);
    lv_obj_set_style_text_font(s_dev_sync_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_dev_sync_lbl, C_TEXT, 0);

    s_dev_bat_lbl = lv_label_create(info_card);
    lv_label_set_text(s_dev_bat_lbl, LV_SYMBOL_BATTERY_3 "  BAT: --% (--.-V)");
    lv_obj_set_pos(s_dev_bat_lbl, 12, 36);
    lv_obj_set_style_text_font(s_dev_bat_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_dev_bat_lbl, C_GREEN, 0);

    s_dev_wifi_lbl = lv_label_create(info_card);
    lv_label_set_text(s_dev_wifi_lbl, LV_SYMBOL_WIFI "  Wi-Fi: --");
    lv_obj_set_pos(s_dev_wifi_lbl, 12, 60);
    lv_obj_set_width(s_dev_wifi_lbl, 192);
    lv_label_set_long_mode(s_dev_wifi_lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(s_dev_wifi_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_dev_wifi_lbl, C_CYAN, 0);

    /* Row 1: SYNC NOW + WIFI SETUP (y = 136..186) */
    lv_obj_t *btn_sync = lv_button_create(t2);
    lv_obj_set_pos(btn_sync, 12, 136);
    lv_obj_set_size(btn_sync, 114, 50);
    lv_obj_set_style_radius(btn_sync, 14, 0);
    lv_obj_set_style_bg_color(btn_sync, lv_color_hex(0x14334A), 0);
    lv_obj_set_style_border_width(btn_sync, 2, 0);
    lv_obj_set_style_border_color(btn_sync, C_CYAN, 0);
    lv_obj_add_event_cb(btn_sync, on_sync_now_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ls = lv_label_create(btn_sync);
    lv_label_set_text(ls, LV_SYMBOL_UPLOAD " SYNC");
    lv_obj_set_style_text_font(ls, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(ls, C_TEXT, 0);
    lv_obj_center(ls);

    lv_obj_t *btn_wifi = lv_button_create(t2);
    lv_obj_set_pos(btn_wifi, 134, 136);
    lv_obj_set_size(btn_wifi, 94, 50);
    lv_obj_set_style_radius(btn_wifi, 14, 0);
    lv_obj_set_style_bg_color(btn_wifi, C_INDIGO_BG, 0);
    lv_obj_set_style_border_width(btn_wifi, 2, 0);
    lv_obj_set_style_border_color(btn_wifi, C_INDIGO, 0);
    lv_obj_add_event_cb(btn_wifi, on_wifi_setup_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lw = lv_label_create(btn_wifi);
    lv_label_set_text(lw, LV_SYMBOL_WIFI " WIFI");
    lv_obj_set_style_text_font(lw, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lw, C_TEXT, 0);
    lv_obj_center(lw);

    /* Bottom row: BUZZER + HOLD 1s SOS (y = 198..252) */
    lv_obj_t *btn_buz = lv_button_create(t2);
    lv_obj_set_pos(btn_buz, 12, 198);
    lv_obj_set_size(btn_buz, 102, 52);
    lv_obj_set_style_radius(btn_buz, 14, 0);
    lv_obj_set_style_bg_color(btn_buz, C_CARD, 0);
    lv_obj_set_style_border_width(btn_buz, 1, 0);
    lv_obj_set_style_border_color(btn_buz, C_AMBER, 0);
    lv_obj_add_event_cb(btn_buz, on_ring_buzzer_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lb = lv_label_create(btn_buz);
    lv_label_set_text(lb, LV_SYMBOL_BELL "\nBEEP");
    lv_obj_set_style_text_align(lb, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(lb, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(lb, C_AMBER, 0);
    lv_obj_center(lb);

    create_hold_btn(&s_hb_manual_sos, t2, 124, 198, 104, 52,
                    lv_color_hex(0x360E18), C_RED, C_RED, C_TEXT,
                    &lv_font_montserrat_12, "HOLD 1s\nSOS",
                    on_manual_sos_confirmed);
    lv_obj_set_style_text_align(s_hb_manual_sos.label, LV_TEXT_ALIGN_CENTER, 0);

    /* Page Indicator Dots (bottom center, y = 264) */
    for (int i = 0; i < 3; i++) {
        s_dots[i] = lv_obj_create(s_scr_active);
        lv_obj_set_size(s_dots[i], (i == 0) ? 14 : 6, 6);
        lv_obj_set_pos(s_dots[i], 102 + i * 16, 264);
        lv_obj_set_scrollable(s_dots[i], false);
        lv_obj_set_clickable(s_dots[i], false);
        lv_obj_set_style_radius(s_dots[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(s_dots[i], 0, 0);
        lv_obj_set_style_bg_color(s_dots[i], (i == 0) ? C_CYAN : C_BORDER, 0);
    }
}

static void build_countdown_screen(void) {
    s_scr_countdown = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr_countdown, C_BG, 0);
    lv_obj_set_style_bg_opa(s_scr_countdown, LV_OPA_COVER, 0);
    lv_obj_set_clickable(s_scr_countdown, true);
    lv_obj_add_event_cb(s_scr_countdown, on_countdown_cancel_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *hdr = lv_label_create(s_scr_countdown);
    lv_label_set_text(hdr, "SLEEP MODE");
    lv_obj_set_style_text_font(hdr, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(hdr, C_INDIGO, 0);
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 26);

    s_cd_arc = lv_arc_create(s_scr_countdown);
    lv_obj_set_size(s_cd_arc, 140, 140);
    lv_obj_center(s_cd_arc);
    lv_arc_set_range(s_cd_arc, 0, 100);
    lv_arc_set_bg_angles(s_cd_arc, 0, 360);
    lv_arc_set_rotation(s_cd_arc, 270);
    lv_arc_set_value(s_cd_arc, 100);
    lv_obj_remove_style(s_cd_arc, NULL, LV_PART_KNOB);
    lv_obj_set_clickable(s_cd_arc, false);
    lv_obj_set_style_arc_width(s_cd_arc, 10, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_cd_arc, 10, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_cd_arc, C_CARD, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_cd_arc, C_INDIGO, LV_PART_INDICATOR);

    s_cd_num = lv_label_create(s_scr_countdown);
    lv_label_set_text(s_cd_num, "3");
    lv_obj_set_style_text_font(s_cd_num, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_cd_num, C_TEXT, 0);
    lv_obj_center(s_cd_num);

    lv_obj_t *hint = lv_label_create(s_scr_countdown);
    lv_label_set_text(hint, "Locking screen...\nTap anywhere to cancel");
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(hint, C_MUTED, 0);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -24);
}

static void build_peek_screen(void) {
    s_scr_peek = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr_peek, C_BG_NIGHT, 0);
    lv_obj_set_style_bg_opa(s_scr_peek, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_scr_peek, false);

    lv_obj_t *top = lv_label_create(s_scr_peek);
    lv_label_set_text(top, LV_SYMBOL_EYE_CLOSE "   SLEEP MONITORING");
    lv_obj_set_style_text_font(top, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(top, C_NIGHT_DIM, 0);
    lv_obj_align(top, LV_ALIGN_TOP_MID, 0, 26);

    s_peek_time = lv_label_create(s_scr_peek);
    lv_label_set_text(s_peek_time, "00:00");
    lv_obj_set_style_text_font(s_peek_time, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_peek_time, C_NIGHT_TEXT, 0);
    lv_obj_align(s_peek_time, LV_ALIGN_CENTER, 0, -28);

    s_peek_dur = lv_label_create(s_scr_peek);
    lv_label_set_text(s_peek_dur, "IN BED  00h 00m");
    lv_obj_set_style_text_font(s_peek_dur, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_peek_dur, C_INDIGO, 0);
    lv_obj_align(s_peek_dur, LV_ALIGN_CENTER, 0, 20);

    s_peek_ep = lv_label_create(s_scr_peek);
    lv_label_set_text(s_peek_ep, "0 epochs recorded");
    lv_obj_set_style_text_font(s_peek_ep, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_peek_ep, C_NIGHT_DIM, 0);
    lv_obj_align(s_peek_ep, LV_ALIGN_CENTER, 0, 44);

    create_hold_btn(&s_hb_wake_up, s_scr_peek, 18, 206, 204, 46,
                    C_CARD_DARK, C_INDIGO, C_NIGHT_DIM, C_NIGHT_TEXT,
                    &lv_font_montserrat_14, "HOLD 1s  •  WAKE UP",
                    on_wake_up_confirmed);
    s_hb_wake_up.on_press_start = on_wake_up_press_start;
}

static void build_sync_screen(void) {
    s_scr_sync = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr_sync, C_BG, 0);
    lv_obj_set_style_bg_opa(s_scr_sync, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_scr_sync, false);

    lv_obj_t *sp = lv_spinner_create(s_scr_sync);
    lv_obj_set_size(sp, 76, 76);
    lv_spinner_set_anim_params(sp, 1100, 240);
    lv_obj_align(sp, LV_ALIGN_CENTER, 0, -34);
    lv_obj_set_style_arc_color(sp, C_CARD, LV_PART_MAIN);
    lv_obj_set_style_arc_color(sp, C_CYAN, LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(sp, 8, LV_PART_MAIN);
    lv_obj_set_style_arc_width(sp, 8, LV_PART_INDICATOR);

    lv_obj_t *t = lv_label_create(s_scr_sync);
    lv_label_set_text(t, "SYNCING SESSION");
    lv_obj_set_style_text_font(t, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(t, C_TEXT, 0);
    lv_obj_align(t, LV_ALIGN_CENTER, 0, 34);

    s_sync_sub = lv_label_create(s_scr_sync);
    lv_label_set_text(s_sync_sub, "Uploading .kxb via Wi-Fi...");
    lv_obj_set_style_text_font(s_sync_sub, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_sync_sub, C_MUTED, 0);
    lv_obj_align(s_sync_sub, LV_ALIGN_CENTER, 0, 64);
}

static void build_sos_screen(void) {
    s_scr_sos = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr_sos, C_BG_SOS, 0);
    lv_obj_set_style_bg_opa(s_scr_sos, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_scr_sos, 4, 0);
    lv_obj_set_style_border_color(s_scr_sos, C_RED, 0);
    lv_obj_set_scrollable(s_scr_sos, false);

    lv_obj_t *ico = lv_label_create(s_scr_sos);
    lv_label_set_text(ico, LV_SYMBOL_WARNING);
    lv_obj_set_style_text_font(ico, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(ico, C_AMBER, 0);
    lv_obj_align(ico, LV_ALIGN_TOP_MID, 0, 24);

    lv_obj_t *title = lv_label_create(s_scr_sos);
    lv_label_set_text(title, "SOS ALERT");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(title, C_TEXT, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 60);

    s_sos_reason = lv_label_create(s_scr_sos);
    lv_label_set_text(s_sos_reason, "MANUAL EMERGENCY");
    lv_obj_set_style_text_font(s_sos_reason, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_sos_reason, C_AMBER, 0);
    lv_obj_align(s_sos_reason, LV_ALIGN_CENTER, 0, -6);

    s_sos_vitals = lv_label_create(s_scr_sos);
    lv_label_set_text(s_sos_vitals, "Dispatching MQTT Alert...");
    lv_obj_set_style_text_align(s_sos_vitals, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_sos_vitals, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_sos_vitals, C_TEXT, 0);
    lv_obj_align(s_sos_vitals, LV_ALIGN_CENTER, 0, 28);

    create_hold_btn(&s_hb_dismiss_sos, s_scr_sos, 18, 206, 204, 46,
                    lv_color_hex(0x20050A), C_AMBER, C_TEXT, C_TEXT,
                    &lv_font_montserrat_14, "HOLD 1s  •  DISMISS",
                    on_dismiss_sos_confirmed);
}

static void build_portal_screen(void) {
    s_scr_portal = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr_portal, C_BG, 0);
    lv_obj_set_style_bg_opa(s_scr_portal, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_scr_portal, false);

    lv_obj_t *hdr = lv_label_create(s_scr_portal);
    lv_label_set_text(hdr, LV_SYMBOL_WIFI "  WIFI SETUP");
    lv_obj_set_style_text_font(hdr, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(hdr, C_CYAN, 0);
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 18);

    lv_obj_t *card = make_card(s_scr_portal, 12, 46, 216, 154, 14, C_INDIGO);

    lv_obj_t *s1 = lv_label_create(card);
    lv_label_set_text(s1, "1. Connect phone Wi-Fi:");
    lv_obj_set_style_text_font(s1, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s1, C_MUTED, 0);
    lv_obj_align(s1, LV_ALIGN_TOP_MID, 0, 10);

    lv_obj_t *ap = lv_label_create(card);
    lv_label_set_text(ap, KX_PORTAL_AP_SSID);
    lv_obj_set_style_text_font(ap, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(ap, C_GREEN, 0);
    lv_obj_align(ap, LV_ALIGN_TOP_MID, 0, 28);

    lv_obj_t *pw = lv_label_create(card);
    lv_label_set_text(pw, "Pass: " KX_PORTAL_AP_PASS);
    lv_obj_set_style_text_font(pw, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(pw, C_AMBER, 0);
    lv_obj_align(pw, LV_ALIGN_TOP_MID, 0, 56);

    lv_obj_t *s2 = lv_label_create(card);
    lv_label_set_text(s2, "2. Open browser:");
    lv_obj_set_style_text_font(s2, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s2, C_MUTED, 0);
    lv_obj_align(s2, LV_ALIGN_TOP_MID, 0, 86);

    lv_obj_t *url = lv_label_create(card);
    lv_label_set_text(url, "http://" KX_PORTAL_AP_IP);
    lv_obj_set_style_text_font(url, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(url, C_CYAN, 0);
    lv_obj_align(url, LV_ALIGN_TOP_MID, 0, 106);

    lv_obj_t *hint = lv_label_create(card);
    lv_label_set_text(hint, "Auto-off in 3 min");
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(hint, C_MUTED, 0);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -8);

    lv_obj_t *btn_exit = lv_button_create(s_scr_portal);
    lv_obj_set_pos(btn_exit, 24, 212);
    lv_obj_set_size(btn_exit, 192, 44);
    lv_obj_set_style_radius(btn_exit, 22, 0);
    lv_obj_set_style_bg_color(btn_exit, C_CARD, 0);
    lv_obj_set_style_border_width(btn_exit, 2, 0);
    lv_obj_set_style_border_color(btn_exit, C_BORDER, 0);
    lv_obj_add_event_cb(btn_exit, on_portal_exit_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *le = lv_label_create(btn_exit);
    lv_label_set_text(le, LV_SYMBOL_CLOSE "  EXIT SETUP");
    lv_obj_set_style_text_font(le, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(le, C_TEXT, 0);
    lv_obj_center(le);
}

/* Helper to build consistent top bar with < BACK button for dedicated measurement screens */
static lv_obj_t *make_meas_topbar(lv_obj_t *scr, const char *title, lv_color_t title_col) {
    lv_obj_t *btn_bk = lv_button_create(scr);
    lv_obj_set_pos(btn_bk, 10, 10);
    lv_obj_set_size(btn_bk, 64, 30);
    lv_obj_set_style_pad_all(btn_bk, 0, 0);
    lv_obj_set_style_radius(btn_bk, 15, 0);
    lv_obj_set_style_bg_color(btn_bk, C_CARD, 0);
    lv_obj_set_style_border_width(btn_bk, 1, 0);
    lv_obj_set_style_border_color(btn_bk, C_BORDER, 0);
    lv_obj_add_event_cb(btn_bk, on_meas_back_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lbk = lv_label_create(btn_bk);
    lv_label_set_text(lbk, LV_SYMBOL_LEFT " BACK");
    lv_obj_set_style_text_font(lbk, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(lbk, C_TEXT, 0);
    lv_obj_center(lbk);

    lv_obj_t *lbl = lv_label_create(scr);
    lv_label_set_text(lbl, title);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lbl, title_col, 0);
    lv_obj_align(lbl, LV_ALIGN_TOP_MID, 6, 17);
    return btn_bk;
}

static void build_meas_hr_screen(void) {
    s_scr_meas_hr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr_meas_hr, C_BG, 0);
    lv_obj_set_style_bg_opa(s_scr_meas_hr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_scr_meas_hr, false);

    make_meas_topbar(s_scr_meas_hr, "HEART RATE", C_RED);

    s_mhr_sqi_badge = lv_obj_create(s_scr_meas_hr);
    lv_obj_set_size(s_mhr_sqi_badge, 58, 24);
    lv_obj_align(s_mhr_sqi_badge, LV_ALIGN_TOP_RIGHT, -10, 13);
    lv_obj_set_scrollable(s_mhr_sqi_badge, false);
    lv_obj_set_style_pad_all(s_mhr_sqi_badge, 0, 0);
    lv_obj_set_style_radius(s_mhr_sqi_badge, 12, 0);
    lv_obj_set_style_border_width(s_mhr_sqi_badge, 0, 0);
    lv_obj_set_style_bg_color(s_mhr_sqi_badge, C_BORDER, 0);
    s_mhr_sqi_lbl = lv_label_create(s_mhr_sqi_badge);
    lv_label_set_text(s_mhr_sqi_lbl, "SQI--");
    lv_obj_set_style_text_font(s_mhr_sqi_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_mhr_sqi_lbl, C_TEXT, 0);
    lv_obj_center(s_mhr_sqi_lbl);

    /* Hero HR Card (y = 48..158) */
    lv_obj_t *hero = make_card(s_scr_meas_hr, 12, 48, 216, 110, 16, C_RED);

    s_mhr_val = lv_label_create(hero);
    lv_label_set_text(s_mhr_val, "--");
    lv_obj_set_style_text_font(s_mhr_val, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_mhr_val, C_TEXT, 0);
    lv_obj_align(s_mhr_val, LV_ALIGN_TOP_MID, -16, 10);

    lv_obj_t *unit = lv_label_create(hero);
    lv_label_set_text(unit, "BPM");
    lv_obj_set_style_text_font(unit, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(unit, C_RED, 0);
    lv_obj_align(unit, LV_ALIGN_TOP_RIGHT, -22, 34);

    s_mhr_status = lv_label_create(hero);
    lv_label_set_text(s_mhr_status, "WEAR ON WRIST");
    lv_obj_set_style_text_font(s_mhr_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_mhr_status, C_AMBER, 0);
    lv_obj_align(s_mhr_status, LV_ALIGN_BOTTOM_MID, 0, -24);

    s_mhr_meta = lv_label_create(hero);
    lv_label_set_text(s_mhr_meta, "PI: --%  •  ACC: -- mg");
    lv_obj_set_style_text_font(s_mhr_meta, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_mhr_meta, C_MUTED, 0);
    lv_obj_align(s_mhr_meta, LV_ALIGN_BOTTOM_MID, 0, -6);

    /* Live HR Trend Chart (y = 166..266) */
    lv_obj_t *ch_card = make_card(s_scr_meas_hr, 12, 166, 216, 100, 14, C_BORDER);
    lv_obj_t *ch_lbl = lv_label_create(ch_card);
    lv_label_set_text(ch_lbl, "LIVE HR TREND (1 Hz)");
    lv_obj_set_pos(ch_lbl, 10, 6);
    lv_obj_set_style_text_font(ch_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(ch_lbl, C_MUTED, 0);

    s_mhr_chart = lv_chart_create(ch_card);
    lv_obj_set_pos(s_mhr_chart, 6, 22);
    lv_obj_set_size(s_mhr_chart, 204, 72);
    lv_chart_set_type(s_mhr_chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(s_mhr_chart, 20);
    lv_chart_set_axis_range(s_mhr_chart, LV_CHART_AXIS_PRIMARY_Y, 45, 140);
    lv_obj_set_style_bg_opa(s_mhr_chart, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_mhr_chart, 0, 0);
    lv_obj_set_style_line_color(s_mhr_chart, lv_color_hex(0x1E2D4A), LV_PART_MAIN);
    lv_obj_set_style_size(s_mhr_chart, 0, 0, LV_PART_INDICATOR);
    lv_obj_set_style_line_width(s_mhr_chart, 2, LV_PART_ITEMS);
    s_mhr_ser = lv_chart_add_series(s_mhr_chart, C_RED, LV_CHART_AXIS_PRIMARY_Y);
    clear_chart_series(s_mhr_chart, s_mhr_ser, 20);
}

static void build_meas_spo2_screen(void) {
    s_scr_meas_spo2 = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr_meas_spo2, C_BG, 0);
    lv_obj_set_style_bg_opa(s_scr_meas_spo2, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_scr_meas_spo2, false);

    make_meas_topbar(s_scr_meas_spo2, "SpO2", C_CYAN);

    s_msp_sqi_badge = lv_obj_create(s_scr_meas_spo2);
    lv_obj_set_size(s_msp_sqi_badge, 58, 24);
    lv_obj_align(s_msp_sqi_badge, LV_ALIGN_TOP_RIGHT, -10, 13);
    lv_obj_set_scrollable(s_msp_sqi_badge, false);
    lv_obj_set_style_pad_all(s_msp_sqi_badge, 0, 0);
    lv_obj_set_style_radius(s_msp_sqi_badge, 12, 0);
    lv_obj_set_style_border_width(s_msp_sqi_badge, 0, 0);
    lv_obj_set_style_bg_color(s_msp_sqi_badge, C_BORDER, 0);
    s_msp_sqi_lbl = lv_label_create(s_msp_sqi_badge);
    lv_label_set_text(s_msp_sqi_lbl, "SQI--");
    lv_obj_set_style_text_font(s_msp_sqi_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_msp_sqi_lbl, C_TEXT, 0);
    lv_obj_center(s_msp_sqi_lbl);

    /* Center SpO2 Progress / Result Arc Gauge (y = 46..180) */
    s_msp_arc = lv_arc_create(s_scr_meas_spo2);
    lv_obj_set_size(s_msp_arc, 136, 136);
    lv_obj_align(s_msp_arc, LV_ALIGN_TOP_MID, 0, 46);
    lv_arc_set_range(s_msp_arc, 0, 100);
    lv_arc_set_bg_angles(s_msp_arc, 0, 360);
    lv_arc_set_rotation(s_msp_arc, 270);
    lv_arc_set_value(s_msp_arc, 0);
    lv_obj_remove_style(s_msp_arc, NULL, LV_PART_KNOB);
    lv_obj_set_clickable(s_msp_arc, false);
    lv_obj_set_style_arc_width(s_msp_arc, 9, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_msp_arc, 9, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_msp_arc, C_CARD, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_msp_arc, C_CYAN, LV_PART_INDICATOR);

    s_msp_val = lv_label_create(s_scr_meas_spo2);
    lv_label_set_text(s_msp_val, "15s");
    lv_obj_set_style_text_font(s_msp_val, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_msp_val, C_TEXT, 0);
    lv_obj_align(s_msp_val, LV_ALIGN_TOP_MID, 0, 78);

    s_msp_unit = lv_label_create(s_scr_meas_spo2);
    lv_label_set_text(s_msp_unit, "MEASURING");
    lv_obj_set_style_text_font(s_msp_unit, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_msp_unit, C_CYAN, 0);
    lv_obj_align(s_msp_unit, LV_ALIGN_TOP_MID, 0, 134);

    /* Measuring Guidance Card (visible while MEASURING / HOLD_STILL, y = 192..262) */
    s_msp_info_card = make_card(s_scr_meas_spo2, 12, 192, 216, 70, 14, C_BORDER);
    s_msp_status = lv_label_create(s_msp_info_card);
    lv_label_set_text(s_msp_status, "HOLD WRIST STILL...");
    lv_obj_set_style_text_font(s_msp_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_msp_status, C_CYAN, 0);
    lv_obj_align(s_msp_status, LV_ALIGN_TOP_MID, 0, 12);

    s_msp_meta = lv_label_create(s_msp_info_card);
    lv_label_set_text(s_msp_meta, "COH:--%  ACC:--mg  n:0");
    lv_obj_set_style_text_font(s_msp_meta, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_msp_meta, C_MUTED, 0);
    lv_obj_align(s_msp_meta, LV_ALIGN_BOTTOM_MID, 0, -10);

    /* Result Summary + RE-MEASURE Button (visible when DONE / FAILED) */
    s_msp_done_lbl = lv_label_create(s_scr_meas_spo2);
    lv_label_set_text(s_msp_done_lbl, "DONE  •  NORMAL");
    lv_obj_set_style_text_font(s_msp_done_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_msp_done_lbl, C_GREEN, 0);
    lv_obj_align(s_msp_done_lbl, LV_ALIGN_TOP_MID, 0, 190);
    lv_obj_set_hidden(s_msp_done_lbl, true);

    s_msp_retry_btn = lv_button_create(s_scr_meas_spo2);
    lv_obj_set_pos(s_msp_retry_btn, 28, 218);
    lv_obj_set_size(s_msp_retry_btn, 184, 42);
    lv_obj_set_style_radius(s_msp_retry_btn, 21, 0);
    lv_obj_set_style_bg_color(s_msp_retry_btn, lv_color_hex(0x14334A), 0);
    lv_obj_set_style_border_width(s_msp_retry_btn, 2, 0);
    lv_obj_set_style_border_color(s_msp_retry_btn, C_CYAN, 0);
    lv_obj_add_event_cb(s_msp_retry_btn, on_spo2_remeasure_cb, LV_EVENT_CLICKED, NULL);
    s_msp_retry_lbl = lv_label_create(s_msp_retry_btn);
    lv_label_set_text(s_msp_retry_lbl, LV_SYMBOL_REFRESH "  RE-MEASURE");
    lv_obj_set_style_text_font(s_msp_retry_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_msp_retry_lbl, C_TEXT, 0);
    lv_obj_center(s_msp_retry_lbl);
    lv_obj_set_hidden(s_msp_retry_btn, true);
}

static void build_meas_temp_screen(void) {
    s_scr_meas_temp = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr_meas_temp, C_BG, 0);
    lv_obj_set_style_bg_opa(s_scr_meas_temp, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_scr_meas_temp, false);

    make_meas_topbar(s_scr_meas_temp, "BODY TEMP", C_AMBER);

    /* Green badge highlighting MAX30102 LED hardware shutdown for clean thermal isolation */
    lv_obj_t *iso_b = lv_obj_create(s_scr_meas_temp);
    lv_obj_set_size(iso_b, 60, 24);
    lv_obj_align(iso_b, LV_ALIGN_TOP_RIGHT, -10, 13);
    lv_obj_set_scrollable(iso_b, false);
    lv_obj_set_style_pad_all(iso_b, 0, 0);
    lv_obj_set_style_radius(iso_b, 12, 0);
    lv_obj_set_style_border_width(iso_b, 0, 0);
    lv_obj_set_style_bg_color(iso_b, C_GREEN, 0);
    lv_obj_t *iso_l = lv_label_create(iso_b);
    lv_label_set_text(iso_l, "4Hz ISO");
    lv_obj_set_style_text_font(iso_l, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(iso_l, C_BG, 0);
    lv_obj_center(iso_l);

    /* Hero Temp Card (y = 48..158) */
    lv_obj_t *hero = make_card(s_scr_meas_temp, 12, 48, 216, 110, 16, C_AMBER);

    s_mtp_val = lv_label_create(hero);
    lv_label_set_text(s_mtp_val, "--.--");
    lv_obj_set_style_text_font(s_mtp_val, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_mtp_val, C_TEXT, 0);
    lv_obj_align(s_mtp_val, LV_ALIGN_TOP_MID, 0, 8);

    s_mtp_status = lv_label_create(hero);
    lv_label_set_text(s_mtp_status, "WEAR ON WRIST");
    lv_obj_set_style_text_font(s_mtp_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_mtp_status, C_AMBER, 0);
    lv_obj_align(s_mtp_status, LV_ALIGN_BOTTOM_MID, 0, -24);

    s_mtp_meta = lv_label_create(hero);
    lv_label_set_text(s_mtp_meta, "deg C  •  TMP117 4Hz Isolated");
    lv_obj_set_style_text_font(s_mtp_meta, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_mtp_meta, C_MUTED, 0);
    lv_obj_align(s_mtp_meta, LV_ALIGN_BOTTOM_MID, 0, -6);

    /* Live Temp Trend Chart (y = 166..266) */
    lv_obj_t *ch_card = make_card(s_scr_meas_temp, 12, 166, 216, 100, 14, C_BORDER);
    lv_obj_t *ch_lbl = lv_label_create(ch_card);
    lv_label_set_text(ch_lbl, "LIVE TEMP TREND (24-40 C)");
    lv_obj_set_pos(ch_lbl, 10, 6);
    lv_obj_set_style_text_font(ch_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(ch_lbl, C_MUTED, 0);

    s_mtp_chart = lv_chart_create(ch_card);
    lv_obj_set_pos(s_mtp_chart, 6, 22);
    lv_obj_set_size(s_mtp_chart, 204, 72);
    lv_chart_set_type(s_mtp_chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(s_mtp_chart, 20);
    lv_chart_set_axis_range(s_mtp_chart, LV_CHART_AXIS_PRIMARY_Y, 240, 400); /* x10 deg C */
    lv_obj_set_style_bg_opa(s_mtp_chart, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_mtp_chart, 0, 0);
    lv_obj_set_style_line_color(s_mtp_chart, lv_color_hex(0x1E2D4A), LV_PART_MAIN);
    lv_obj_set_style_size(s_mtp_chart, 0, 0, LV_PART_INDICATOR);
    lv_obj_set_style_line_width(s_mtp_chart, 2, LV_PART_ITEMS);
    s_mtp_ser = lv_chart_add_series(s_mtp_chart, C_AMBER, LV_CHART_AXIS_PRIMARY_Y);
    clear_chart_series(s_mtp_chart, s_mtp_ser, 20);
}

/* ============================================================================
 * Public API
 * ============================================================================ */
void kx_ui_screens_init(void) {
    build_active_screen();
    build_countdown_screen();
    build_peek_screen();
    build_sync_screen();
    build_sos_screen();
    build_portal_screen();
    build_meas_hr_screen();
    build_meas_spo2_screen();
    build_meas_temp_screen();
    s_cur_view = KX_UI_VIEW_ACTIVE;
    lv_screen_load(s_scr_active);
}

void kx_ui_screens_show(kx_ui_view_t view) {
    if (view != KX_UI_VIEW_COUNTDOWN) {
        s_cd_active = false;
    }
    s_cur_view = view;
    switch (view) {
    case KX_UI_VIEW_COUNTDOWN:
        lv_screen_load(s_scr_countdown);
        break;
    case KX_UI_VIEW_PEEK:
        hold_btn_reset(&s_hb_wake_up);
        lv_screen_load(s_scr_peek);
        break;
    case KX_UI_VIEW_SYNC:
        lv_screen_load(s_scr_sync);
        break;
    case KX_UI_VIEW_SOS:
        s_sos_dismissed = false;
        hold_btn_reset(&s_hb_dismiss_sos);
        lv_screen_load(s_scr_sos);
        break;
    case KX_UI_VIEW_PORTAL:
        lv_screen_load(s_scr_portal);
        break;
    case KX_UI_VIEW_MEAS_HR:
        lv_screen_load(s_scr_meas_hr);
        break;
    case KX_UI_VIEW_MEAS_SPO2:
        lv_screen_load(s_scr_meas_spo2);
        break;
    case KX_UI_VIEW_MEAS_TEMP:
        lv_screen_load(s_scr_meas_temp);
        break;
    case KX_UI_VIEW_ACTIVE:
    default:
        hold_btn_reset(&s_hb_start_sleep);
        hold_btn_reset(&s_hb_manual_sos);
        lv_screen_load(s_scr_active);
        break;
    }
}

void kx_ui_screens_exit_meas_mode(void) {
    ESP_LOGI(TAG, "Exiting dedicated measurement screen -> restoring NORMAL sensor mode");
    kx_pipeline_cancel_spo2_spot();
    kx_pipeline_set_meas_mode(KX_MEAS_MODE_NORMAL);
    kx_ui_screens_show(KX_UI_VIEW_ACTIVE);
}

kx_ui_view_t kx_ui_screens_current_view(void) {
    return s_cur_view;
}

static const char *alert_type_label(uint8_t type) {
    switch (type) {
    case KX_ALERT_SOS_BUTTON: return "MANUAL SOS BUTTON";
    case KX_ALERT_HR_HIGH:    return "HIGH HEART RATE";
    case KX_ALERT_HR_LOW:     return "LOW HEART RATE";
    case KX_ALERT_SPO2_LOW:   return "LOW BLOOD OXYGEN";
    case KX_ALERT_TEMP_HIGH:  return "HIGH SKIN TEMP";
    case KX_ALERT_LOW_BAT:    return "CRITICAL BATTERY";
    default:                  return "EMERGENCY ALERT";
    }
}

static const char *bat_icon_for_pct(uint8_t pct) {
    if (pct >= 85) return LV_SYMBOL_BATTERY_FULL;
    if (pct >= 60) return LV_SYMBOL_BATTERY_3;
    if (pct >= 35) return LV_SYMBOL_BATTERY_2;
    if (pct >= 15) return LV_SYMBOL_BATTERY_1;
    return LV_SYMBOL_BATTERY_EMPTY;
}

void kx_ui_screens_update(const kx_ui_model_t *m) {
    if (m == NULL) return;

    /* 1. Clock & Date (GMT+7 when synced, else uptime HH:MM:SS) */
    uint32_t hh = 0, mm = 0, ss = 0;
    char date_buf[36];
    if (m->time_synced) {
        time_t local_t = (time_t)(m->wall_utc + 7UL * 3600UL);
        struct tm tm_info;
        gmtime_r(&local_t, &tm_info);
        hh = (uint32_t)tm_info.tm_hour;
        mm = (uint32_t)tm_info.tm_min;
        ss = (uint32_t)tm_info.tm_sec;
        static const char *k_wday[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
        static const char *k_mon[12] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                        "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
        snprintf(date_buf, sizeof(date_buf), "%s %02d %s  •  GMT+7",
                 k_wday[tm_info.tm_wday % 7], tm_info.tm_mday, k_mon[tm_info.tm_mon % 12]);
    } else {
        uint32_t up = (uint32_t)(esp_timer_get_time() / 1000000LL);
        hh = (up / 3600U) % 24U;
        mm = (up / 60U) % 60U;
        ss = up % 60U;
        snprintf(date_buf, sizeof(date_buf), "TIME UNSYNCED  •  OFFLINE");
    }

    lv_label_set_text_fmt(s_wf_time_hm, "%02u:%02u", (unsigned)hh, (unsigned)mm);
    lv_label_set_text_fmt(s_wf_time_sec, ":%02u", (unsigned)ss);
    lv_obj_align_to(s_wf_time_sec, s_wf_time_hm, LV_ALIGN_OUT_RIGHT_BOTTOM, 4, -8);
    lv_label_set_text(s_wf_date, date_buf);
    lv_label_set_text_fmt(s_peek_time, "%02u:%02u", (unsigned)hh, (unsigned)mm);

    /* 2. Status bar (Wearing dot, Sync icon, Battery) */
    bool wearing = (m->epoch_flags & KX_FLAG_WEARING) != 0;
    lv_obj_set_style_bg_color(s_wf_wear_dot, wearing ? C_GREEN : C_MUTED, 0);
    lv_obj_set_style_text_color(s_wf_sync_lbl, m->time_synced ? C_GREEN : C_AMBER, 0);

    lv_color_t bat_col = (m->bat_pct <= 20) ? C_RED : (m->bat_pct <= 45 ? C_AMBER : C_GREEN);
    lv_label_set_text_fmt(s_wf_bat_lbl, "%u%% %s", (unsigned)m->bat_pct, bat_icon_for_pct(m->bat_pct));
    lv_obj_set_style_text_color(s_wf_bat_lbl, bat_col, 0);

    /* 3. Vitals (Page 0 Watchface + Tab 2 Menu + 3 Dedicated Measurement Screens) */
    lv_label_set_text(s_menu_wear_lbl, wearing ? "ON WRIST" : "OFF WRIST");
    lv_obj_set_style_text_color(s_menu_wear_lbl, wearing ? C_GREEN : C_MUTED, 0);

    lv_color_t sqi_col = (m->ppg_sqi >= 70) ? C_GREEN : (m->ppg_sqi >= 40 ? C_AMBER : C_BORDER);
    lv_color_t sqi_txt = (m->ppg_sqi >= 40) ? C_BG : C_TEXT;

    if (m->hr_x10 != KX_INVALID_U16 && m->hr_x10 > 0) {
        unsigned hr_int = (unsigned)((m->hr_x10 + 5U) / 10U);
        lv_label_set_text_fmt(s_wf_hr_val, "%u", hr_int);
        lv_label_set_text_fmt(s_menu_hr_val, "%u >", hr_int);
        lv_label_set_text_fmt(s_mhr_val, "%u", hr_int);
        if (m->acc_dyn_mg >= 140U || m->ppg_sqi < 60U) {
            lv_label_set_text(s_mhr_status, "HOLDING  •  MOTION");
            lv_obj_set_style_text_color(s_mhr_status, C_AMBER, 0);
        } else if (m->acc_dyn_mg >= 65U) {
            lv_label_set_text(s_mhr_status, m->motion_masked ? "MOTION MASKED" : "TRACKING  •  MOVING");
            lv_obj_set_style_text_color(s_mhr_status, C_AMBER, 0);
        } else {
            lv_label_set_text(s_mhr_status, "LOCKED  •  STEADY");
            lv_obj_set_style_text_color(s_mhr_status, C_GREEN, 0);
        }
    } else {
        lv_label_set_text(s_wf_hr_val, "--");
        lv_label_set_text(s_menu_hr_val, "-- >");
        lv_label_set_text(s_mhr_val, "--");
        if (!wearing) {
            lv_label_set_text(s_mhr_status, "WEAR ON WRIST");
            lv_obj_set_style_text_color(s_mhr_status, C_MUTED, 0);
        } else if (m->saturated) {
            lv_label_set_text(s_mhr_status, "ADJUSTING LED...");
            lv_obj_set_style_text_color(s_mhr_status, C_AMBER, 0);
        } else if (m->acc_dyn_mg >= 65U) {
            lv_label_set_text(s_mhr_status, "HOLD WRIST STILL!");
            lv_obj_set_style_text_color(s_mhr_status, C_AMBER, 0);
        } else {
            lv_label_set_text(s_mhr_status, "ACQUIRING PULSE...");
            lv_obj_set_style_text_color(s_mhr_status, C_CYAN, 0);
        }
    }
    lv_label_set_text_fmt(s_mhr_sqi_lbl, "SQI%u", (unsigned)m->ppg_sqi);
    lv_obj_set_style_bg_color(s_mhr_sqi_badge, sqi_col, 0);
    lv_obj_set_style_text_color(s_mhr_sqi_lbl, sqi_txt, 0);
    lv_label_set_text_fmt(s_mhr_meta, "PI: %u.%02u%%  •  ACC: %u mg",
                          (unsigned)(m->pi_x100 / 100U), (unsigned)(m->pi_x100 % 100U),
                          (unsigned)m->acc_dyn_mg);

    /* SpO2: Watchface & Tab 2 show last completed spot-check value (or -- if not yet measured) */
    if (m->spo2_x10 != KX_INVALID_U16 && m->spo2_x10 > 0) {
        unsigned sp_int = (unsigned)((m->spo2_x10 + 5U) / 10U);
        if (sp_int > 100U) sp_int = 100U;
        lv_label_set_text_fmt(s_wf_spo2_val, "%u", sp_int);
        lv_label_set_text_fmt(s_menu_spo2_val, "%u%% >", sp_int);
    } else {
        lv_label_set_text(s_wf_spo2_val, "--");
        lv_label_set_text(s_menu_spo2_val, "--% >");
    }

    /* Dedicated On-Demand 15s SpO2 Spot-Check Screen */
    lv_label_set_text_fmt(s_msp_sqi_lbl, "SQI%u", (unsigned)m->ppg_sqi);
    lv_obj_set_style_bg_color(s_msp_sqi_badge, sqi_col, 0);
    lv_obj_set_style_text_color(s_msp_sqi_lbl, sqi_txt, 0);

    if (m->spo2_spot_state == KX_SPO2_SPOT_MEASURING ||
        m->spo2_spot_state == KX_SPO2_SPOT_HOLD_STILL) {
        lv_obj_set_hidden(s_msp_info_card, false);
        lv_obj_set_hidden(s_msp_done_lbl, true);
        lv_obj_set_hidden(s_msp_retry_btn, true);

        lv_arc_set_value(s_msp_arc, (int32_t)m->spo2_spot_progress_pct);
        lv_label_set_text_fmt(s_msp_val, "%us", (unsigned)m->spo2_spot_rem_sec);

        if (m->spo2_spot_state == KX_SPO2_SPOT_HOLD_STILL) {
            lv_obj_set_style_arc_color(s_msp_arc, C_AMBER, LV_PART_INDICATOR);
            lv_label_set_text(s_msp_unit, "PAUSED");
            lv_obj_set_style_text_color(s_msp_unit, C_AMBER, 0);
            if (!wearing) {
                lv_label_set_text(s_msp_status, "WEAR TIGHTLY ON WRIST");
            } else if (m->saturated) {
                lv_label_set_text(s_msp_status, "ADJUSTING LED...");
            } else {
                lv_label_set_text(s_msp_status, "HOLD WRIST STILL!");
            }
            lv_obj_set_style_text_color(s_msp_status, C_AMBER, 0);
        } else {
            lv_obj_set_style_arc_color(s_msp_arc, C_CYAN, LV_PART_INDICATOR);
            lv_label_set_text_fmt(s_msp_unit, "MEASURING %u%%", (unsigned)m->spo2_spot_progress_pct);
            lv_obj_set_style_text_color(s_msp_unit, C_CYAN, 0);
            lv_label_set_text(s_msp_status, "KEEP WRIST STILL...");
            lv_obj_set_style_text_color(s_msp_status, C_CYAN, 0);
        }
        lv_label_set_text_fmt(s_msp_meta, "COH:%u%%  ACC:%umg  n:%u",
                              (unsigned)m->coh_pct, (unsigned)m->acc_dyn_mg,
                              (unsigned)m->spo2_spot_samples);
    } else if (m->spo2_spot_state == KX_SPO2_SPOT_DONE &&
               m->spo2_x10 != KX_INVALID_U16 && m->spo2_x10 > 0) {
        unsigned sp_int = (unsigned)((m->spo2_x10 + 5U) / 10U);
        if (sp_int > 100U) sp_int = 100U;
        lv_obj_set_hidden(s_msp_info_card, true);
        lv_obj_set_hidden(s_msp_done_lbl, false);
        lv_obj_set_hidden(s_msp_retry_btn, false);

        lv_arc_set_value(s_msp_arc, 100);
        lv_label_set_text_fmt(s_msp_val, "%u", sp_int);
        lv_label_set_text(s_msp_unit, "% SpO2");
        if (sp_int >= 94U) {
            lv_obj_set_style_arc_color(s_msp_arc, C_GREEN, LV_PART_INDICATOR);
            lv_obj_set_style_text_color(s_msp_unit, C_GREEN, 0);
            lv_label_set_text_fmt(s_msp_done_lbl, "DONE • NORMAL (R=%u.%02u)",
                                  (unsigned)(m->r_x1000 / 1000U), (unsigned)((m->r_x1000 % 1000U) / 10U));
            lv_obj_set_style_text_color(s_msp_done_lbl, C_GREEN, 0);
        } else {
            lv_obj_set_style_arc_color(s_msp_arc, C_RED, LV_PART_INDICATOR);
            lv_obj_set_style_text_color(s_msp_unit, C_RED, 0);
            lv_label_set_text_fmt(s_msp_done_lbl, "DONE • LOW (R=%u.%02u)",
                                  (unsigned)(m->r_x1000 / 1000U), (unsigned)((m->r_x1000 % 1000U) / 10U));
            lv_obj_set_style_text_color(s_msp_done_lbl, C_RED, 0);
        }
        lv_label_set_text(s_msp_retry_lbl, LV_SYMBOL_REFRESH "  RE-MEASURE");
    } else if (m->spo2_spot_state == KX_SPO2_SPOT_FAILED) {
        lv_obj_set_hidden(s_msp_info_card, true);
        lv_obj_set_hidden(s_msp_done_lbl, false);
        lv_obj_set_hidden(s_msp_retry_btn, false);

        lv_arc_set_value(s_msp_arc, 100);
        lv_obj_set_style_arc_color(s_msp_arc, C_RED, LV_PART_INDICATOR);
        lv_label_set_text(s_msp_val, "--");
        lv_label_set_text(s_msp_unit, "NO SIGNAL");
        lv_obj_set_style_text_color(s_msp_unit, C_RED, 0);
        lv_label_set_text(s_msp_done_lbl, "TIGHTEN STRAP & HOLD STILL");
        lv_obj_set_style_text_color(s_msp_done_lbl, C_AMBER, 0);
        lv_label_set_text(s_msp_retry_lbl, LV_SYMBOL_REFRESH "  RETRY");
    } else {
        /* IDLE fallback */
        lv_obj_set_hidden(s_msp_info_card, true);
        lv_obj_set_hidden(s_msp_done_lbl, false);
        lv_obj_set_hidden(s_msp_retry_btn, false);
        lv_arc_set_value(s_msp_arc, 0);
        lv_label_set_text(s_msp_val, "--");
        lv_label_set_text(s_msp_unit, "% SpO2");
        lv_label_set_text(s_msp_done_lbl, "TAP TO START 15s CHECK");
        lv_obj_set_style_text_color(s_msp_done_lbl, C_CYAN, 0);
        lv_label_set_text(s_msp_retry_lbl, LV_SYMBOL_PLAY "  START");
    }

    if (!wearing) {
        /* Off-wrist: never show ambient air temperature as skin temperature */
        lv_label_set_text(s_wf_temp_val, "--");
        lv_label_set_text(s_menu_temp_val, "--.- >");
        lv_label_set_text(s_mtp_val, "--.--");
        lv_label_set_text(s_mtp_status, "WEAR ON WRIST");
        lv_obj_set_style_text_color(s_mtp_status, C_MUTED, 0);
        lv_label_set_text(s_mtp_meta, "Contact copper pad to measure");
        s_mtp_ref_x100 = KX_INVALID_I16;
        s_mtp_ref_us = 0;
        s_mtp_warming = false;
    } else if (m->temp_c_x100 != KX_INVALID_I16 && m->temp_c_x100 > 0) {
        int t_int = m->temp_c_x100 / 100;
        int t_frac = m->temp_c_x100 % 100;
        if (t_frac < 0) t_frac = -t_frac;
        int t_dec1 = t_frac / 10;
        lv_label_set_text_fmt(s_wf_temp_val, "%d.%d", t_int, t_dec1);
        lv_label_set_text_fmt(s_menu_temp_val, "%d.%dC >", t_int, t_dec1);
        lv_label_set_text_fmt(s_mtp_val, "%d.%02d", t_int, t_frac);
        lv_label_set_text(s_mtp_meta, "deg C  •  TMP117 4Hz Isolated");

        /* Evaluate warming rate over ~2.0s window (clean at 4 Hz UI cadence) */
        int64_t now_us = esp_timer_get_time();
        if (s_mtp_ref_x100 == KX_INVALID_I16 || s_mtp_ref_us == 0) {
            s_mtp_ref_x100 = m->temp_c_x100;
            s_mtp_ref_us = now_us;
            s_mtp_warming = (m->temp_c_x100 < 3200);
        } else if ((now_us - s_mtp_ref_us) >= 2000000LL) {
            int delta_x100 = (int)m->temp_c_x100 - (int)s_mtp_ref_x100;
            s_mtp_warming = (delta_x100 >= 6); /* >= +0.03 degC/s */
            s_mtp_ref_x100 = m->temp_c_x100;
            s_mtp_ref_us = now_us;
        }

        if (m->temp_c_x100 >= 3800) {
            lv_label_set_text(s_mtp_status, "HIGH TEMPERATURE!");
            lv_obj_set_style_text_color(s_mtp_status, C_RED, 0);
        } else if (m->temp_c_x100 < 3050 || s_mtp_warming) {
            lv_label_set_text(s_mtp_status, "WARMING UP...");
            lv_obj_set_style_text_color(s_mtp_status, C_AMBER, 0);
        } else {
            lv_label_set_text(s_mtp_status, "ON SKIN  •  STABLE");
            lv_obj_set_style_text_color(s_mtp_status, C_GREEN, 0);
        }
    } else {
        lv_label_set_text(s_wf_temp_val, "--");
        lv_label_set_text(s_menu_temp_val, "--.- >");
        lv_label_set_text(s_mtp_val, "--.--");
        lv_label_set_text(s_mtp_status, "READING TMP117...");
        lv_obj_set_style_text_color(s_mtp_status, C_CYAN, 0);
        lv_label_set_text(s_mtp_meta, "deg C  •  TMP117 4Hz Isolated");
    }

    /* 4. Page 2: Sync & Device Info */
    lv_label_set_text_fmt(s_dev_id_lbl, "#%04X", (unsigned)(m->device_id & 0xFFFFU));
    if (m->has_sync_result) {
        if (m->last_sync_ok) {
            lv_label_set_text_fmt(s_dev_sync_lbl, LV_SYMBOL_OK "  SYNC OK (%u ep)", (unsigned)m->last_sync_epochs);
            lv_obj_set_style_text_color(s_dev_sync_lbl, C_GREEN, 0);
        } else {
            lv_label_set_text(s_dev_sync_lbl, LV_SYMBOL_SD_CARD "  SAVED OFFLINE");
            lv_obj_set_style_text_color(s_dev_sync_lbl, C_AMBER, 0);
        }
    } else {
        lv_label_set_text(s_dev_sync_lbl, LV_SYMBOL_REFRESH "  SYNC: READY");
        lv_obj_set_style_text_color(s_dev_sync_lbl, C_TEXT, 0);
    }
    lv_label_set_text_fmt(s_dev_bat_lbl, "%s  BAT: %u%% (%.2fV)",
                          bat_icon_for_pct(m->bat_pct), (unsigned)m->bat_pct, m->bat_mv / 1000.0f);
    lv_obj_set_style_text_color(s_dev_bat_lbl, bat_col, 0);
    lv_label_set_text_fmt(s_dev_wifi_lbl, LV_SYMBOL_WIFI "  %s",
                          (m->wifi_ssid[0] != '\0') ? m->wifi_ssid : "(unset)");

    /* 5. Peek Screen elapsed sleep duration */
    if (m->in_sleep_session && m->sleep_start_mono_us > 0) {
        int64_t el_s = (esp_timer_get_time() - m->sleep_start_mono_us) / 1000000LL;
        if (el_s < 0) el_s = 0;
        unsigned sh = (unsigned)(el_s / 3600LL);
        unsigned sm = (unsigned)((el_s % 3600LL) / 60LL);
        lv_label_set_text_fmt(s_peek_dur, "IN BED  %02uh %02um", sh, sm);
        lv_label_set_text_fmt(s_peek_ep, "%u epochs recorded", (unsigned)m->session_epochs);
    }

    /* 6. SOS Screen details */
    lv_label_set_text(s_sos_reason, alert_type_label(m->last_alert.alert_type));
    char sos_v[64];
    char hr_s[12] = "--", sp_s[12] = "--";
    if (m->last_alert.hr_x10 != KX_INVALID_U16 && m->last_alert.hr_x10 > 0) {
        snprintf(hr_s, sizeof(hr_s), "%u", (unsigned)((m->last_alert.hr_x10 + 5U) / 10U));
    }
    if (m->last_alert.spo2_x10 != KX_INVALID_U16 && m->last_alert.spo2_x10 > 0) {
        snprintf(sp_s, sizeof(sp_s), "%u%%", (unsigned)((m->last_alert.spo2_x10 + 5U) / 10U));
    }
    snprintf(sos_v, sizeof(sos_v), "HR: %s bpm  |  SpO2: %s\nMQTT Alert Sent", hr_s, sp_s);
    lv_label_set_text(s_sos_vitals, sos_v);
}

void kx_ui_screens_push_hr_point(float hr_bpm) {
    if (s_mhr_chart == NULL || s_mhr_ser == NULL) return;
    int32_t v = (int32_t)(hr_bpm + 0.5f);
    if (v < 45) v = 45;
    if (v > 140) v = 140;
    lv_chart_set_next_value(s_mhr_chart, s_mhr_ser, v);
    lv_chart_refresh(s_mhr_chart);
}

void kx_ui_screens_push_temp_point(float temp_c) {
    if (s_mtp_chart == NULL || s_mtp_ser == NULL) return;
    int32_t v = (int32_t)(temp_c * 10.0f + 0.5f);
    if (v < 240) v = 240;
    if (v > 400) v = 400;
    lv_chart_set_next_value(s_mtp_chart, s_mtp_ser, v);
    lv_chart_refresh(s_mtp_chart);
}

void kx_ui_screens_tick(void) {
    if (s_cd_active && s_cur_view == KX_UI_VIEW_COUNTDOWN) {
        int64_t el_ms = (esp_timer_get_time() - s_cd_start_us) / 1000LL;
        if (el_ms >= COUNTDOWN_MS) {
            s_cd_active = false;
            ESP_LOGI(TAG, "3s Sleep Countdown finished -> TIB_START (KX_TRIG_TOUCHSCREEN)");
            kx_sys_fsm_start_sleep(KX_TRIG_TOUCHSCREEN);
        } else {
            int32_t rem_pct = (int32_t)(((COUNTDOWN_MS - el_ms) * 100LL) / COUNTDOWN_MS);
            int rem_sec = (int)((COUNTDOWN_MS - el_ms + 999LL) / 1000LL);
            lv_arc_set_value(s_cd_arc, rem_pct);
            lv_label_set_text_fmt(s_cd_num, "%d", rem_sec);
        }
    }
}

bool kx_ui_screens_consume_sos_dismissed(void) {
    if (!s_sos_dismissed) return false;
    s_sos_dismissed = false;
    return true;
}

#else

void kx_ui_screens_init(void) {}
void kx_ui_screens_show(kx_ui_view_t view) { (void)view; }
kx_ui_view_t kx_ui_screens_current_view(void) { return KX_UI_VIEW_ACTIVE; }
void kx_ui_screens_update(const kx_ui_model_t *m) { (void)m; }
void kx_ui_screens_push_hr_point(float hr_bpm) { (void)hr_bpm; }
void kx_ui_screens_push_temp_point(float temp_c) { (void)temp_c; }
void kx_ui_screens_exit_meas_mode(void) {}
void kx_ui_screens_tick(void) {}
bool kx_ui_screens_consume_sos_dismissed(void) { return false; }

#endif /* !CONFIG_KX_MOCK_MODE */
