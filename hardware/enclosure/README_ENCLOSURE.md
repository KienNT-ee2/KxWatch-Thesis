# KxWatch — Bộ Vỏ Đồng Hồ 3D (Cảm hứng Huawei Watch Fit 4, Dây 22 mm Quick-Release)

Thiết kế cơ khí 3D tham số bằng **Build123d / OpenCASCADE B-Rep**, căn chỉnh trực tiếp theo hai file mạch thật `mainBoard.step` và `sensBoard.step`, tối ưu cho công nghệ **in 3D Resin (SLA/DLP)**.

---

## 1. Danh sách File Xuất (`out/`)

| Tệp | Chức năng | Ghi chú in 3D SLA |
| :--- | :--- | :--- |
| [`KxWatch_MainBody.stl`](out/KxWatch_MainBody.stl) / [`.step`](out/KxWatch_MainBody.step) | **Thân vỏ liền viền (v2.0)** kiểu Huawei Watch Fit 4 + 4 tai dây 22 mm hạ thấp + cổng USB-C & khe gạt ngang **SK12D07** ở cạnh 6h + khe nút hông 3h + rãnh thoát âm Buzzer + **4 chốt chặn trần `mainBoard`** (lòng dưới trống hoàn toàn để thả mạch dễ dàng) | In nghiêng 30–45°, mặt bezel hướng lên trên, chống support bên trong khoang mạch & hốc kính |
| [`KxWatch_Caseback.stl`](out/KxWatch_Caseback.stl) / [`.step`](out/KxWatch_Caseback.step) | **Nắp đáy cảm biến kín (v2.0)** có ụ bo cong lồi 1.35 mm + cửa sổ quang MAX30102 (kèm bậc mica 0.5 mm) + lỗ nhiệt TMP117 Ø5 mm + lỗ chọc SIM S2/S3 + 4 lỗ vít M2 đầu chìm + **ổ giữ Buzzer & 4 chân ép giữ `mainBoard`** | In nghiêng 30°, mặt ngoài ụ cảm biến hướng lên để bề mặt tiếp xúc cổ tay mịn nhất |
| [`KxWatch_SideButton.stl`](out/KxWatch_SideButton.stl) / [`.step`](out/KxWatch_SideButton.step) | **Nút hông 3 giờ kiểu thanh dài Fit 4** có gờ giữ trong + tay nêm 30° chuyển lực nhấn ngang thành nhấn thẳng xuống nút `S4 (HOTKEY)` | In nằm ngang, rửa sạch kỹ để mặt nêm trượt mượt |
| [`KxWatch_PowerSlider.stl`](out/KxWatch_PowerSlider.stl) / [`.step`](out/KxWatch_PowerSlider.step) | **Nút gạt nối dài ngang cho công tắc `SK12D07`** chụp lên đầu cần ngang 2×2 mm (có miệng vát phễu tự dẫn hướng khi nghiêng lắp mạch, tương thích bản G3=3mm & G4=4mm), trượt gọn trên cạnh 6h | In nằm ngang (miệng lỗ chụp hướng lên), rửa sạch kỹ lòng lỗ 2.25×2.25 mm |
| [`KxWatch_Enclosure_Assembly.step`](out/KxWatch_Enclosure_Assembly.step) | Cụm lắp ráp 4 mảnh vỏ + mô hình màn hình `P169H002-CTP` | Dùng xem tổng thể / chỉnh sửa trên SolidWorks, Fusion 360, FreeCAD |
| [`KxWatch_Full_Master_Assembly.step`](out/KxWatch_Full_Master_Assembly.step) | Cụm lắp ráp hoàn chỉnh gồm **4 mảnh vỏ + `mainBoard.step` + `sensBoard.step` + Màn hình + Pin 602728 + Buzzer** | Dùng đối chiếu vị trí linh kiện và kiểm tra dung sai |

---

## 2. Thông số Kích thước & Tương thích Linh kiện

- **Kích thước thân vỏ:** `43.6 × 52.0 mm` (phủ bì tai dây `62.0 mm`), độ dày thân phẳng `23.45 mm` (+ ụ cảm biến bo cong `1.35 mm` giúp ôm cổ tay, vát 2 tầng kiểu Watch Fit 4 làm gọn thị giác cạnh hông).
- **Thể tích & khối lượng 4 mảnh in 3D (SLA Resin `~1.18 g/cm³`):** Tổng `12.22 cm³` (**~14.4 g**: `MainBody` 9.48 g + `Caseback` 4.66 g + `SideButton` 0.24 g + `PowerSlider` 0.04 g).
- **Ngàm dây đeo:** **22 mm Quick-Release Spring Bar** (khe tai rộng `22.4 mm`, lỗ chốt `Ø1.35 mm` sâu `2.4 mm`, khoảng hở tới thành vỏ `2.9 mm`).
  - *Từ khóa mua Shopee:* **"dây đồng hồ 22mm chốt thông minh"** (nên chọn dây vải nylon loop hoặc silicone mềm để đeo ngủ cả đêm êm tay).
- **Màn hình:** `P169H002-CTP` (`33.13 × 41.13 × 3.61 mm`, bo góc `R5.0`, kính 2.5D) — hốc kính `33.55 × 41.55 mm` (`R5.2`), mặt kính 2.5D nổi nhẹ `+0.21 mm` trên viền bezel vát.
- **Pin Li-Po:** **602728 / 582728 kèm mạch bảo vệ PCM** (`6.0 × 27.0 × 28.0 mm`, khe khoang pin danh định `6.40 mm` / khoảng trống thực tới lưng ESP32-S3 `6.65 mm`, đặt xoay ngang `28 mm` theo trục X để tránh toàn bộ 4 trụ ốc M2, công tắc `S1` và Buzzer).
- **Buzzer:** Loại tròn mỏng **Ø9 × 4.5 mm** (đặt góc dưới phải `4–5h`, có 3 rãnh thoát âm ngang cạnh hông).
- **Lưu ý hàn mạch trước khi lắp vỏ:** Tháo bỏ 4 vỏ nhựa socket đứng JST-XH (`J1, J5` trên Mainboard; `J2, J3` trên Sensorboard) và hàn dây mềm trực tiếp xuống pad PCB; hàn công tắc trượt ngang **`SK12D07`** sao cho đầu cần gạt hướng thẳng ra cạnh 6 giờ (cùng hướng cổng Type-C).

---

## 3. Vật tư phụ (BOM cơ khí dễ mua trên Shopee)

1. **4× Vít inox đầu chìm M2 × 6 mm** (chuẩn DIN 965 / đầu bằng chìm Ø3.8 mm).
2. **1× Dây đồng hồ 22 mm chốt tháo nhanh** (Quick-Release).
3. **Keo dán màn hình B7000** hoặc băng keo 2 mặt 3M mỏng (`1.5 mm`) để dán cố định viền kính `P169H002-CTP` vào hốc bezel.
4. *(Tùy chọn)* Tấm **mica/kính quang học trong suốt mỏng `0.4–0.5 mm`** cắt kích thước `7.4 × 9.8 mm` (bo góc R1.4) dán vào bậc mặt đáy che mắt `MAX30102`, và miếng **lá đồng/nhôm mỏng `Ø6.4 × 0.5 mm`** dán vào bậc lỗ nhiệt `TMP117`.

---

## 4. Trình tự Lắp ráp (v2.0 — Thông suốt 100%, đã mô phỏng kiểm tra đường lắp 3D)

1. **Úp ngửa `KxWatch_MainBody`** (mặt đáy hướng lên trên), thả **`KxWatch_SideButton` (3 giờ)** và **`KxWatch_PowerSlider` (6 giờ)** từ trong lòng vỏ luồn đầu nút ra ngoài khe (gờ trong giữ cả 2 nút không rơi ra ngoài).
2. **Dán màn hình `P169H002-CTP`** từ mặt trên vào hốc bezel (luồn cáp FPC 18-pin qua cửa sổ giữa xuống khoang trong).
3. **Cắm cáp FPC 18-pin màn hình (`J3`) và cáp FPC 10-pin cảm biến (`J4`)** vào `mainBoard`, sau đó cầm **`mainBoard`** úp mặt `J3`/`S4` xuống phía màn hình, **nghiêng đầu 6 giờ (~20°) đưa vào trước** để cổng USB-C khớp khe 6 giờ và đầu cần ngang **`SK12D07`** lùa theo miệng phễu vào lỗ `2.25×2.25 mm` của `KxWatch_PowerSlider`, rồi **hạ phẳng đầu 12 giờ (ăng-ten ESP32-S3) xuống chạm khít 4 chốt chặn trần** (lòng dưới `MainBody` trống hoàn toàn nên không vướng bất cứ gờ hay trụ nào).
4. **Đặt Pin Li-Po 602728 / 582728** (xoay ngang `28 mm` theo trục X, phần mạch PCM hướng về phía 9 giờ) kèm miếng xốp mỏng cách ly đặt lên lưng ESP32-S3.
5. **Chuẩn bị cụm nắp đáy `KxWatch_Caseback`:** Đặt **`sensBoard`** vào 4 chốt định vị Ø1.6 mm trên `Caseback` (mặt `MAX30102` úp vào cửa sổ quang), sau đó đặt **Buzzer Ø9 × 4.5 mm** vào ổ tròn in sẵn trên `Caseback` (góc dưới phải).
6. **Úp thẳng `Caseback` (đã có `sensBoard` + Buzzer) vào `MainBody`:** 4 chân ép đứng trên `Caseback` sẽ tự trượt sát 2 bên ngoài `sensBoard` & Pin để ép giữ chặt `mainBoard` áp lên 4 chốt chặn trần, đồng thời Buzzer áp đúng 3 rãnh thoát âm cạnh hông. Siết đều **4 vít M2 × 6 mm** đầu chìm là hoàn tất!

---

## 5. Tùy biến nhanh Tham số

Mọi kích thước quan trọng (`BODY_W`, `BODY_L`, `WALL_T`, `SLA_CLEAR`, `DISP_W/L/T`, `STRAP_W`, `BAT_W/L/T`, `BUZ_D/H`, `SCREW_POS`) đều nằm gọn ở đầu tệp [`build_kxwatch_enclosure.py`](build_kxwatch_enclosure.py). Khi đổi kích thước pin, màn hình hoặc chuyển sang in FDM (`SLA_CLEAR = 0.35`, `WALL_T = 1.9`), chỉ cần sửa số và chạy lại script là tự động xuất toàn bộ `.step`/`.stl` kèm kiểm tra va chạm B-Rep.
