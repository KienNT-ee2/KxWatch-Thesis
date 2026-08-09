#ifndef DEMO_UI_H
#define DEMO_UI_H

#include "lvgl.h"

// Hàm khởi tạo giao diện mẫu ban đầu
void demo_ui_init(void);

// Các hàm để cập nhật số liệu động từ cảm biến lên màn hình
void demo_ui_update_vitals(int hr_val, int spo2_val, bool wrist_detected);
void demo_ui_update_steps(int step_val);
void demo_ui_update_progress(int percent);

#endif // DEMO_UI_H