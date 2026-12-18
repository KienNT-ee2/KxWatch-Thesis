# KxWatch — Phiên Bản Vỏ Hộp Mở Nắp Trên (3 Mảnh Đơn Giản & Dễ Lắp Nhất)

Thiết kế cơ khí tối giản theo dạng **hộp mở nắp trên (Top-Open Clamshell)** bằng **Build123d / OpenCASCADE**, căn chỉnh 1:1 theo `mainBoard.step` và `sensBoard.step`, hỗ trợ **cả in 3D SLA Resin lẫn in FDM nhựa sợi (PLA / PETG / ABS)** nhờ thành dày `1.80 mm`, đáy phẳng và khe hở thoáng `0.25 mm`.

---

## 1. Tại sao bản này dễ in & dễ lắp hơn bản Watch Fit 4?

- **Chỉ còn 3 chi tiết in 3D** (bỏ hẳn mảnh nút gạt `PowerSlider` siêu bé `0.03 g` dễ gãy/mất — bạn gạt trực tiếp cần `SK12D07` qua cửa sổ cạnh 6 giờ!).
- **Lắp thẳng từ TRÊN xuống như xếp đồ vào hộp** (không cần nghiêng mạch, không cần mò mẫm từ đáy):
  - Thả `sensBoard` → Đặt Pin & Buzzer → **Thả thẳng `mainBoard` từ trên xuống** (USB-C và `SK12D07` lọt thẳng vào rãnh hở chữ U) → Thả `SideButton` từ trên xuống → Đậy nắp `Simple_Lid` & vặn 4 vít M2 từ mặt trên!
- **Bảo trì / sửa mạch cực nhanh (10 giây):** Tháo 4 ốc mặt trên, nhấc nắp màn hình lên là chạm ngay vào `mainBoard`, cáp FPC, Pin và Buzzer.
- **Mặt đáy tiếp xúc cổ tay phẳng mịn, không lộ đầu vít** (toàn bộ 4 vít M2 bắt từ mặt trên).

---

## 2. Danh sách File Xuất (`out/`)

| Tệp | Thể tích | Khối lượng SLA (`1.18`) / FDM PLA (`1.24`) | Chức năng |
| :--- | :---: | :---: | :--- |
| [`KxWatch_Simple_Base.stl`](out/KxWatch_Simple_Base.stl) / [`.step`](out/KxWatch_Simple_Base.step) | `11.29 cm³` | **~13.3 g** / **~14.0 g** | **Khay đáy mở nắp trên** liền 4 tai dây 22 mm + 4 chốt `sensBoard` + cửa sổ `MAX30102`/`TMP117` + ổ Buzzer + 4 gờ đỡ `mainBoard` + rãnh chữ U cho USB-C, `SK12D07` và nút 3h |
| [`KxWatch_Simple_Lid.stl`](out/KxWatch_Simple_Lid.stl) / [`.step`](out/KxWatch_Simple_Lid.step) | `4.66 cm³` | **~5.5 g** / **~5.8 g** | **Nắp viền mặt trên** giữ màn hình `P169H002-CTP` + 4 lỗ vít M2 đầu chìm ở 4 góc + 4 chốt ép giữ `mainBoard` |
| [`KxWatch_Simple_SideButton.stl`](out/KxWatch_Simple_SideButton.stl) / [`.step`](out/KxWatch_Simple_SideButton.step) | `0.19 cm³` | **~0.22 g** / **~0.23 g** | **Nút hông 3 giờ** thả thẳng từ trên xuống rãnh chữ U, đè tay nêm lên `S4 (HOTKEY)` |
| **Tổng 3 mảnh** | **`16.14 cm³`** | **~19.0 g** / **~20.0 g** | — |
| [`KxWatch_Simple_Assembly.step`](out/KxWatch_Simple_Assembly.step) / [`.glb`](out/KxWatch_Simple_Preview.glb) | — | — | Cụm lắp ráp 3 mảnh vỏ + màn hình |
| [`KxWatch_Simple_Full_Master_Assembly.step`](out/KxWatch_Simple_Full_Master_Assembly.step) | — | — | Cụm lắp ráp đầy đủ gồm 3 mảnh vỏ + `mainBoard` + `sensBoard` + Màn hình + Pin + Buzzer |

---

## 3. Thông số & Vật tư phụ (BOM)

- **Kích thước thân hộp:** `44.4 × 55.0 mm` (phủ bì tai dây 22 mm là `64.6 mm`), độ dày thân `23.45 mm` (+ bệ cảm biến phẳng lồi `1.35 mm` ôm cổ tay).
- **Vít:** **4× Vít inox đầu chìm M2 × 8 mm** (hoặc `M2 × 6 mm` / `M2 × 10 mm` đều vừa vì lỗ ren trên `Simple_Base` khoan sâu `8.0 mm`).
- **Dây đeo:** 1× Dây đồng hồ **22 mm Quick-Release** (chốt thông minh).
- **Màn hình / Pin / Buzzer:** Dùng chung hoàn toàn linh kiện với bản Watch Fit 4 (`P169H002-CTP`, Pin Li-Po `602728` hoặc `502728`, Buzzer Ø9×4.5 mm; tháo 4 vỏ nhựa JST-XH hàn dây trực tiếp).

---

## 4. Trình tự Lắp ráp (Thả thẳng từ trên xuống — 5 bước)

1. **Đặt `sensBoard`** xuống đáy `KxWatch_Simple_Base` khớp 4 chốt Ø1.6 mm (mặt `MAX30102` úp xuống cửa sổ đáy). Dán băng keo Kapton / giấy cá cách điện phủ kín mặt trên `sensBoard`.
2. **Đặt Buzzer Ø9×4.5 mm** vào ổ tròn góc dưới phải và đặt **Pin Li-Po 602728 / 502728** (xoay ngang 28 mm, mạch PCM về hướng 9 giờ, có lót Kapton + xốp EVA mỏng trên mặt pin).
3. **Thả thẳng `mainBoard` từ trên xuống** nằm gọn lên 4 gờ đỡ của `Simple_Base` (mặt `J3`/`S4` hướng lên trên, cổng USB-C và cần gạt `SK12D07` tự lọt thẳng vào 2 rãnh mở chữ U ở cạnh 6 giờ). Cắm cáp FPC 10-pin cảm biến (`J4`).
4. **Thả thẳng `KxWatch_Simple_SideButton`** từ trên xuống rãnh chữ U cạnh 3 giờ.
5. **Dán màn hình `P169H002-CTP`** vào hốc trên của `KxWatch_Simple_Lid`, cắm cáp FPC 18-pin màn hình vào `J3` trên `mainBoard`, rồi **đậy thẳng `Simple_Lid` xuống** và siết **4 vít M2 đầu chìm** từ mặt trên là xong!
