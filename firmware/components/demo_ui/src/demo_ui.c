#include "demo_ui.h"

// Khai báo các con trỏ quản lý đối tượng giao diện
static lv_obj_t *label_spo2;
static lv_obj_t *label_hr;
static lv_obj_t *label_steps;
static lv_obj_t *bar_progress; // Thanh tiến trình
static lv_obj_t *label_status; // Hiện chữ Measuring...

void demo_ui_init(void) {
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);

    // 1. SpO2 Label
    label_spo2 = lv_label_create(scr);
    lv_label_set_text(label_spo2, "SpO2: -- %");
    lv_obj_set_style_text_font(label_spo2, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(label_spo2, lv_color_hex(0x00FF00), 0);
    lv_obj_align(label_spo2, LV_ALIGN_CENTER, 0, -30);

    // 2. HR Label
    label_hr = lv_label_create(scr);
    lv_label_set_text(label_hr, "HR: -- bpm");
    lv_obj_set_style_text_font(label_hr, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(label_hr, lv_color_hex(0xFF3333), 0);
    lv_obj_align(label_hr, LV_ALIGN_CENTER, 0, -10);

    // 3. Steps Label
    label_steps = lv_label_create(scr);
    lv_label_set_text(label_steps, "Steps: 0");
    lv_obj_set_style_text_font(label_steps, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(label_steps, lv_color_hex(0x00BFFF), 0);
    lv_obj_align(label_steps, LV_ALIGN_CENTER, 0, 10);

    // 4. Status Label (thay cho Progress Bar)
    label_status = lv_label_create(scr);
    lv_label_set_text(label_status, "Ready");
    lv_obj_set_style_text_font(label_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(label_status, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(label_status, LV_ALIGN_CENTER, 0, 40); // Đặt dưới cùng
}

void demo_ui_update_vitals(int hr_val, int spo2_val, bool wrist_detected) {
    // 1. Chỉ hiển thị trạng thái phát hiện tay hay không
    if (!wrist_detected) {
        if(label_status) {
            lv_label_set_text(label_status, "Khong thay co tay");
            lv_obj_set_style_text_color(label_status, lv_color_hex(0xFF0000), 0); // Đỏ
        }
        // Xoá giá trị SpO2 và HR
        if(label_hr) lv_label_set_text(label_hr, "HR: -- bpm");
        if(label_spo2) lv_label_set_text(label_spo2, "SpO2: -- %");
    } else {
        if(label_status) {
            lv_label_set_text(label_status, "Phat hien co tay");
            lv_obj_set_style_text_color(label_status, lv_color_hex(0x00FF00), 0); // Xanh lá
        }
        
        // 2. Cập nhật nhịp tim và SpO2 nếu có kết quả hợp lệ (bỏ qua giá trị 0 lúc đang tính)
        if (hr_val > 0 && label_hr) {
            lv_label_set_text_fmt(label_hr, "HR: %d bpm", hr_val);
        }
        if (spo2_val > 0 && label_spo2) {
            lv_label_set_text_fmt(label_spo2, "SpO2: %d %%", spo2_val);
        }
    }
}

void demo_ui_update_steps(int step_val) {
    if(label_steps) {
        lv_label_set_text_fmt(label_steps, "Steps: %d", step_val);
    }
}