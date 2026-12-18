# KxWatch — Phiên Bản 3: Khoang Pin Cách Ly Riêng + Quai Xỏ Dây + Nắp Phẳng Cân Đối (4 Mảnh)

Phiên bản **an toàn, cân đối và dễ lắp nhất** của KxWatch: tích hợp **Khay giữa cách ly pin + giữ Buzzer (`KxWatch_BatHdr_BatTray`)**, **2 chốt định vị `mainBoard`** chống xô khi cắm USB-C, **quai cầu xỏ dây dán Velcro / vải dù rẻ tiền** (không cần chốt lò xo), và **nắp trên phẳng đối xứng** (bỏ toàn bộ 4 vỏ nhựa header đứng `J1, J5, J2, J3`, hàn dây mềm trực tiếp để đồng hồ gọn đẹp nhất). Hỗ trợ cả **in 3D SLA Resin lẫn FDM (PLA / PETG / ABS)**.

---

## 1. Các điểm nổi bật của Phiên bản 3

- **Nắp trên phẳng mượt & màn hình căn chính giữa tâm (`KxWatch_BatHdr_Lid`):**
  - Đã bỏ hẳn phần chụp gồ `J1` (do tháo header pin `J1` hàn dây trực tiếp) → mặt trên phẳng vát cạnh đều 4 phía (`Z_BEZEL_TOP = +21.55 mm`), màn hình `P169H002-CTP` nằm chính giữa tâm (`X = 0, Y = 0`) đối xứng hoàn hảo với 4 vít M2 đầu chìm ở 4 góc.
  - Gờ định vị viền nắp chạy liền kín cả 4 cạnh, chống bụi và tự căn tâm khi đóng nắp.
- **Khay giữa tích hợp Khoang Pin Cách Ly + Ổ Tròn Giữ Buzzer (`KxWatch_BatHdr_BatTray`):**
  - Thả thẳng từ trên xuống *sau* khi đã đặt `sensBoard` → lòng đáy `Base` trống 100%, thả thẳng `sensBoard` không vướng Buzzer.
  - **Sàn đáy nhựa kín dày `1.00 mm`** (hở `0.39 mm` trên đỉnh `D1` của `sensBoard`) + **4 vách bao kín cao `6.50 mm`** → cách ly cơ học tuyệt đối túi pin Li-Po (`602728` hoặc `502728`) khỏi chân hàn `sensBoard`, còn dư **`+2.05 mm`** dưới lưng kim loại ESP32-S3.
- **2 chốt định vị `Ø1.55 mm` chống xô khi cắm USB-C:**
  - Ăn khớp đúng vào 2 lỗ góc dưới `Ø1.80 mm` của `mainBoard`, chịu trọn lực cắm/rút cáp USB-C mà không cần thêm ốc vít.
- **Quai cầu liền khe xỏ `23.0 × 3.0 mm`:**
  - Thanh cầu tròn đặc `3.0 × 3.2 mm` siêu cứng — xỏ trực tiếp mọi loại **dây dán Velcro / dây vải dù NATO / dây thun 20 mm hoặc 22 mm** rẻ tiền (10k–20k Shopee).

---

## 2. Danh sách File Xuất (`out/`)

| Tệp | Thể tích | Khối lượng SLA (`1.18`) / FDM PLA (`1.24`) | Chức năng |
| :--- | :---: | :---: | :--- |
| [`KxWatch_BatHdr_Base.stl`](out/KxWatch_BatHdr_Base.stl) / [`.step`](out/KxWatch_BatHdr_Base.step) | `13.55 cm³` | **~16.0 g** / **~16.8 g** | **Khay đáy mở nắp trên** (`48.0 × 55.0 mm`, phủ bì quai `67.0 mm`, dày thân phẳng `25.95 mm`) liền 2 quai cầu xỏ dây + 4 chốt `sensBoard` + 4 gờ đỡ & **2 chốt chống xô USB-C cho `mainBoard`** |
| [`KxWatch_BatHdr_Lid.stl`](out/KxWatch_BatHdr_Lid.stl) / [`.step`](out/KxWatch_BatHdr_Lid.step) | `5.52 cm³` | **~6.5 g** / **~6.8 g** | **Nắp viền mặt trên phẳng đối xứng** giữ màn hình `P169H002-CTP` căn giữa tâm + 4 lỗ vít M2 đầu chìm + 4 chốt ép giữ `mainBoard` |
| [`KxWatch_BatHdr_BatTray.stl`](out/KxWatch_BatHdr_BatTray.stl) / [`.step`](out/KxWatch_BatHdr_BatTray.step) | `2.37 cm³` | **~2.8 g** / **~2.9 g** | **Khay giữa tích hợp Khoang Pin Cách Ly + Ổ Tròn Giữ Buzzer** (sàn kín `1.0 mm` + 4 vách cao `6.5 mm` + ổ Buzzer góc dưới-phải) |
| [`KxWatch_BatHdr_SideButton.stl`](out/KxWatch_BatHdr_SideButton.stl) / [`.step`](out/KxWatch_BatHdr_SideButton.step) | `0.19 cm³` | **~0.23 g** / **~0.24 g** | **Nút hông 3 giờ** thả thẳng từ trên xuống rãnh chữ U |
| **Tổng 4 mảnh** | **`21.62 cm³`** | **~25.5 g** / **~26.8 g** | — |
| [`KxWatch_BatHdr_Assembly.step`](out/KxWatch_BatHdr_Assembly.step) / [`.glb`](out/KxWatch_BatHdr_Preview.glb) | — | — | Cụm lắp ráp 4 mảnh vỏ + màn hình + pin |
| [`KxWatch_BatHdr_Full_Master_Assembly.step`](out/KxWatch_BatHdr_Full_Master_Assembly.step) | — | — | Cụm lắp ráp đầy đủ gồm 4 mảnh vỏ + `mainBoard` + `sensBoard` + Màn hình + Pin + Buzzer |

---

## 3. Trình tự Lắp ráp (Xếp tầng thẳng từ trên xuống — 6 bước)

1. **Tầng 1 — Thả thẳng `sensBoard`:** Thả thẳng đứng `sensBoard` xuống đáy `KxWatch_BatHdr_Base` sập vào 4 chốt `Ø1.6 mm` & hốc `MAX30102`, cắm sẵn cáp FPC 10-pin luồn hướng lên cạnh 12 giờ.
2. **Tầng 2 — Thả thẳng Khay Pin + Buzzer (`KxWatch_BatHdr_BatTray`):** Thả thẳng khay giữa xuống lòng `Base`, đặt **Buzzer Ø9×4.5 mm** vào ổ tròn góc dưới phải của khay.
3. **Đặt Pin Li-Po (`602728` hoặc `502728`):** Đặt pin lọt gọn vào lòng khay pin, mạch PCM hướng sang trái (9 giờ), luồn 2 dây pin qua khe hở bên trái khay chạy dọc rãnh thành trái lên hàn trực tiếp vào pad `J1` (hoặc giắc nối mềm nằm ngang trong rãnh trái).
4. **Tầng 3 — Thả thẳng `mainBoard`:** Hạ thẳng `mainBoard` xuống 4 gờ đỡ để 2 lỗ dưới `Ø1.8 mm` sập vào 2 chốt `Ø1.55 mm` (khóa cứng chống xô khi cắm USB-C), cắm cáp FPC 10-pin cảm biến (`J4`).
5. **Thả thẳng `KxWatch_BatHdr_SideButton`** từ trên xuống rãnh chữ U cạnh 3 giờ.
6. **Tầng 4 — Đậy nắp phẳng `KxWatch_BatHdr_Lid`:** Dán màn hình `P169H002-CTP` vào nắp, cắm cáp FPC 18-pin vào `J3`, đậy thẳng nắp xuống và siết **4 vít M2 × 8 mm** (hoặc `M2×6`/`M2×10`) đầu chìm từ mặt trên!
