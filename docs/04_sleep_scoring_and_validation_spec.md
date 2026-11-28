# 04. Đặc tả Module Đánh giá Chất lượng Giấc ngủ & Kiểm định Thực nghiệm

- **Phiên bản:** v1.0 (Spec Freeze)
- **Nguyên tắc khoa học:** **Phi chẩn đoán (Non-diagnostic)**, **Đa chiều (Multidimensional)** dựa trên khuyến nghị **NSF**, khung **RU-SATED (Buysse, 2014)**, cá nhân hóa bằng **Đường nền trượt (Rolling Baseline)**, và phân tích **đối chiếu khách quan–chủ quan (CSD & PSQI)**.

---

## 1. Xác định Phiên ngủ chính (Main Sleep Session) & Time in Bed (TIB)

### 1.1. Quy tắc xác định biên `TIB`

1. **Nguồn ưu tiên #1 (Chủ động trên KxWatch):**
   - $t_{\text{bed}} = \text{tib\_start\_ts}$ và $t_{\text{out}} = \text{tib\_end\_ts}$ từ `kx_session_header_t` (kích hoạt bởi **Hotkey nhấn giữ 2s** hoặc **Nút Sleep/Wake cảm ứng ST7789**).
2. **Nguồn dự phòng #2 (Auto-Fallback nếu người dùng quên bấm nút):**
   - Tìm chuỗi ngủ dài nhất trong cửa sổ 24 giờ (ưu tiên khung đêm) cho phép các khoảng tỉnh xen giữa ≤ 60 phút; đặt `t_bed_est` = 10 phút trước epoch ngủ đầu tiên (nếu thiết bị đang tĩnh) và `t_out_est` = epoch thức dậy cuối.
   - Đánh dấu cờ `tib_source = AUTO_FALLBACK` trên App để người dùng xác nhận/điều chỉnh nhanh trong nhật ký **CSD** buổi sáng.

### 1.2. Công thức 4 chỉ số giấc ngủ cốt lõi (từ chuỗi nhãn 30 giây $y_i \in \{0: \text{Wake},\; 1: \text{Sleep}\}$)

Gọi mỗi epoch có độ dài $\Delta t = 0.5$ phút (30 giây), xét tất cả các epoch nằm trong $[t_{\text{bed}}, t_{\text{out}}]$:

- **Time in Bed (TIB):** $\text{TIB} = (t_{\text{out}} - t_{\text{bed}}) / 60$ (phút)
- **Sleep Onset ($t_{\text{onset}}$):** Thời điểm bắt đầu của **chuỗi đầu tiên gồm ≥ 10 epoch liên tiếp (= 5 phút) được gán nhãn `Sleep`** sau $t_{\text{bed}}$ (giúp tránh nhận nhầm 1 epoch tĩnh đơn lẻ thành đã ngủ).
- **Final Awakening ($t_{\text{wake}}$):** Thời điểm kết thúc của **epoch `Sleep` cuối cùng** thuộc phiên ngủ chính trước $t_{\text{out}}$ (nằm trong cụm ngủ ≥ 5 phút).
- **Sleep Onset Latency (SOL):** $\text{SOL} = (t_{\text{onset}} - t_{\text{bed}}) / 60$ (phút)
- **Total Sleep Time (TST):** $\text{TST} = 0.5 \times \sum_{i \in [t_{\text{onset}},\, t_{\text{wake}}]} \mathbb{I}(y_i = 1)$ (phút)
- **Wake After Sleep Onset (WASO):** $\text{WASO} = 0.5 \times \sum_{i \in [t_{\text{onset}},\, t_{\text{wake}}]} \mathbb{I}(y_i = 0)$ (phút)
- **Sleep Efficiency (SE):** $\text{SE} = (\text{TST} / \text{TIB}) \times 100\%$

*(Lưu ý: Thời gian tỉnh sau khi thức dậy hẳn nhưng vẫn nằm trên giường gọi là **TASAFA** $= (t_{\text{out}} - t_{\text{wake}}) / 60$; thỏa mãn $\text{TIB} = \text{SOL} + \text{TST} + \text{WASO} + \text{TASAFA}$.)*

---

## 2. Chỉ số Đều đặn Giấc ngủ (Main Sleep Regularity) & Rolling Baseline 14 ngày

### 2.1. Xử lý thời gian vòng tròn (Circular Time) qua nửa đêm

Do giờ đi ngủ có thể rơi vào `23:30` hoặc `00:45`, mọi thời điểm trong ngày phải quy đổi về **phút tương đối quanh mốc 00:00** (ví dụ `23:30` → `-30`, `00:45` → `+45`) hoặc sử dụng trung bình góc vòng tròn trước khi tính độ lệch để tránh lỗi nhảy mốc 24 giờ.

### 2.2. Công thức Đều đặn Phiên ngủ chính (thay thế SRI 24h)

Trên cửa sổ trượt $W$ phiên ngủ chính gần nhất (với $W = 14$ ngày, yêu cầu tối thiểu $N_{\min} = 5$ đêm hợp lệ trong 14 ngày):

- **Điểm giữa giấc ngủ (*Mid-sleep time*):** $t_{\text{mid}} = t_{\text{onset}} + (t_{\text{wake}} - t_{\text{onset}}) / 2$.
- **Độ lệch giờ ngủ đêm $k$ so với đường nền cá nhân:**
  $$\Delta_{\text{onset},k} = \left|t_{\text{onset},k} - \text{median}_{14d}(t_{\text{onset}})\right| \; ; \quad \Delta_{\text{wake},k} = \left|t_{\text{wake},k} - \text{median}_{14d}(t_{\text{wake}})\right|$$
- **Chỉ số đều đặn tổng hợp phiên ngủ (Nightly Regularity Deviation):**
  $$\text{RegDev}_k = \frac{\Delta_{\text{onset},k} + \Delta_{\text{wake},k}}{2} \quad (\text{phút})$$
- **Chỉ số ổn định cửa sổ 14 ngày:** Độ lệch chuẩn/IQR của $t_{\text{onset}}$ và $t_{\text{wake}}$ trong 14 đêm (khớp trực tiếp với tiêu chí **±60 phút** của RU-SATED và khuyến nghị NSF 2023).

### 2.3. Quy tắc Đường nền trượt (Rolling Baseline 14 ngày)

- **Ngày 1 – 6 (Giai đoạn khởi động — Cold Start):** Chưa đủ 7 đêm → hiển thị nhãn **"Đang học đường nền cá nhân (n/7 đêm)"**, đánh giá tạm theo khung tham chiếu độ tuổi của **NSF**.
- **Từ ngày 7 trở đi (Cá nhân hóa):** Tính **Median** và **IQR (P25–P75)** trên tối đa **14 phiên ngủ chính gần nhất** cho các chỉ số: `TST`, `SE`, `SOL`, `WASO`, `t_onset`, `t_wake`, `HR_sleep_mean`, `Temp_sleep_median`.
- **Cảnh báo xu hướng lệch đường nền (Personal Drift):** Chỉ phát gợi ý mềm trên App khi một chỉ số lệch khỏi vùng bình thường cá nhân (`Median ± 1.5 × IQR` hoặc vượt ngưỡng NSF) trong **≥ 3 đêm liên tiếp**, tránh gây lo âu vì 1 đêm đơn lẻ.

---

## 3. Khung Đánh giá Đa chiều 6 trục RU-SATED + Ngưỡng NSF

Thay vì gộp thành một điểm số mơ hồ hay nhãn "Tốt/Xấu", hệ thống trình bày **hồ sơ 6 trục độc lập** (mỗi trục **0–2 điểm** theo thang Buysse gốc và quy đổi **0–100%** để vẽ biểu đồ Radar/6 thanh trực quan trên Flutter App):

| Trục | Nguồn dữ liệu | 2 điểm (Tối ưu) | 1 điểm (Trung bình) | 0 điểm (Cần cải thiện) |
| :--- | :--- | :--- | :--- | :--- |
| **R — Regularity** *(Đều đặn)* | KxWatch (14 ngày) | `RegDev_k` ≤ 60 phút | 60 < `RegDev_k` ≤ 90 phút | `RegDev_k` > 90 phút |
| **S — Satisfaction** *(Hài lòng)* | App — CSD sáng (thang 1–5) | 4 hoặc 5 | 3 | 1 hoặc 2 |
| **A — Alertness** *(Tỉnh táo ban ngày)* | App — Check-in cuối ngày (1–5) | 4 hoặc 5 (không buồn ngủ) | 3 (mệt nhẹ) | 1 hoặc 2 (buồn ngủ nhiều) |
| **T — Timing** *(Thời điểm)* | KxWatch (`t_onset`, `t_wake`) | Đang ngủ phủ trọn khung **02:00–04:00** | Phủ một phần khung 02:00–04:00 | Không ngủ trong khung 02:00–04:00 |
| **E — Efficiency** *(Hiệu suất)* | KxWatch (`SE`, `SOL`, `WASO`) | `SE` ≥ 85% và `(SOL + WASO)` ≤ 30 phút | 75% ≤ `SE` < 85% hoặc tỉnh 31–60 phút | `SE` < 75% hoặc tỉnh > 60 phút |
| **D — Duration** *(Thời lượng)* | KxWatch (`TST` + NSF tuổi 18–64) | **7–9 giờ** (420–540 phút) | 6–7 giờ hoặc 9–10 giờ | < 6 giờ hoặc > 10 giờ |

*(Với người dùng trưởng thành 18–64 tuổi dùng chuẩn NSF 7–9h; tuổi ≥ 65 dùng 7–8h; thanh thiếu niên 14–17 tuổi dùng 8–10h. Nếu thiếu trục chủ quan S hoặc A trong ngày, hệ thống hiển thị rõ **"Chưa nhập nhật ký"** thay vì tự điền 0 điểm.)*

---

## 4. Tích hợp & Đối chiếu Chủ quan (CSD & PSQI)

### 4.1. Nhật ký Giấc ngủ hàng ngày (CSD — Consensus Sleep Diary rút gọn trên Flutter)

Người dùng điền nhanh buổi sáng (< 30 giây):

1. Giờ lên giường cố gắng ngủ (`t_bed,CSD`) — mặc định điền sẵn từ nút Sleep KxWatch để xác nhận 1 chạm.
2. Cảm nhận mất bao lâu để vào giấc (`SOL_CSD`, phút).
3. Cảm nhận tỉnh giấc giữa đêm tổng bao lâu (`WASO_CSD`, phút).
4. Giờ thức dậy cuối (`t_wake,CSD`).
5. Mức độ hài lòng giấc ngủ (`S`, 1–5) & (buổi tối) Mức độ tỉnh táo ban ngày (`A`, 1–5).

**Phân tích độ lệch Khách quan vs Chủ quan:**

$$\Delta\text{TST} = \text{TST}_{\text{KxWatch}} - \text{TST}_{\text{CSD}} \; ; \quad \Delta\text{SOL} = \text{SOL}_{\text{KxWatch}} - \text{SOL}_{\text{CSD}}$$

- Khi $|\Delta\text{TST}| > 45$ phút hoặc $|\Delta\text{SOL}| > 20$ phút lặp lại nhiều đêm, App hiển thị giải thích trung tính về hiện tượng **lệch cảm nhận giấc ngủ (objective–subjective discrepancy)** — giúp người dùng hiểu sự khác biệt giữa cảm giác chủ quan và đo lường sinh lý.

### 4.2. Bảng hỏi PSQI định kỳ (Chu kỳ 14 hoặc 30 ngày)

- Cài đặt đầy đủ **7 thành phần chuẩn Buysse (1989)**: (C1) Chất lượng chủ quan, (C2) Độ trễ ngủ, (C3) Thời lượng, (C4) Hiệu suất thói quen, (C5) Rối loạn giấc ngủ, (C6) Dùng thuốc hỗ trợ ngủ, (C7) Rối loạn chức năng ban ngày — mỗi thành phần 0–3 điểm, tổng **Global PSQI = 0–21** (ngưỡng `> 5` gợi ý chất lượng chủ quan kém).
- Xuất bảng đối chiếu tương quan giữa **Global PSQI** và trung bình **RU-SATED / SE / TST khách quan** của giai đoạn tương ứng cho báo cáo thực nghiệm.

---

## 5. Kịch bản Kiểm định Thực nghiệm (Đưa vào Chương Thực nghiệm Báo cáo)

1. **Đối chiếu chỉ số sinh lý với Garmin Forerunner 165:**
   - **Điều kiện đo:** Đeo KxWatch và Garmin Forerunner 165 đồng thời (ghi chú rõ vị trí cổ tay trái/phải, kiểm tra hoán đổi tay nếu cần) trong 3 kịch bản: (a) Nghỉ ngơi tĩnh 15 phút, (b) Đi bộ/vận động nhẹ 15 phút, (c) Đo xuyên đêm (≥ 3 đêm).
   - **Chỉ tiêu đánh giá:** Tính **MAE**, **RMSE**, hệ số tương quan **Pearson r**, và vẽ **Biểu đồ Bland-Altman** (Mean Bias & 95% Limits of Agreement: `Bias ± 1.96 × SD`) cho **HR (bpm)**, **SpO2 (%)** và **cường độ chuyển động / bước chân**.
2. **Kiểm định năng lượng thực tế (`gerber-kxwatch_Y2`):**
   - Đo dòng tiêu thụ từng chế độ (`ACTIVE_UI`, `SLEEP_MONITORING`, `WIFI_SYNC`, `OFF_WRIST_DEEP_SLEEP`) và thử nghiệm chạy thực tế xuyên đêm ≥ 10 giờ với pin ~500 mAh, ghi nhận % pin đầu/cuối.
3. **Thử nghiệm thực địa theo chuỗi ngày (7–10 đêm):**
   - Đeo KxWatch liên tục 7–10 đêm, kết hợp bấm nút Sleep (Hotkey/ST7789) + điền CSD mỗi sáng + làm PSQI đầu/cuối đợt → minh họa sự hình thành **Rolling Baseline**, đồ thị 6 trục **RU-SATED** và phân tích độ lệch khách quan–chủ quan thực tế.
