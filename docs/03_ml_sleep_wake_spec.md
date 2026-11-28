# 03. Đặc tả Pipeline ML/DL Phân loại `Sleep/Wake` (Epoch 30 giây)

- **Phiên bản:** v1.0 (Spec Freeze)
- **Mục tiêu:** Xây dựng mô hình phân loại nhị phân **Sleep (`1`) vs Wake (`0`)** theo từng **epoch 30 giây** sử dụng 3 kênh cảm biến có trên **KxWatch** (`LIS2DW12` Gia tốc + `MAX30102` PPG/HR/IBI + `TMP117` Nhiệt độ da), tối ưu khả năng tổng quát hóa giữa phần cứng công khai và phần cứng KxWatch (**Domain Shift resilience**).

---

## 1. Chuẩn hóa Bộ dữ liệu (Data Harmonization)

### 1.1. Ánh xạ kênh tín hiệu về không gian chung của KxWatch

| Bộ dữ liệu | Quy mô & Nhóm đối tượng | Kênh giữ lại | Kênh bắt buộc loại bỏ | Quy đổi đơn vị & Tần số chung |
| :--- | :--- | :--- | :--- | :--- |
| **DREAMT 2.2.0** (`data_64Hz`) | 100 người, phòng lab giấc ngủ ĐH Duke (nhiều ca OSA, tuổi TB 56.2) | `ACC_X/Y/Z`, `BVP`/`HR`/`IBI`, `TEMP` | **`EDA` (bỏ hoàn toàn vì KxWatch không có EDA)** | `ACC` từ `1/64 g` → chia `64.0` ra đơn vị **`g`**, resample về **25 Hz**; `HR` @ 1 Hz; `TEMP` lấy trung bình mỗi epoch 30s (`°C`) |
| **PhysioNet Sleep-Accel** | 31 người (Apple Watch, người trẻ khỏe hơn) | `ACC_X/Y/Z`, `HR` | Không có Temp & Raw PPG | `ACC` (đơn vị `g`) resample về **25 Hz**; `HR` nội suy tuyến tính nhẹ về 1 Hz (đánh dấu `NaN` nếu khoảng trống > 30s) |
| **KxWatch (`gerber-kxwatch_Y2`)** | Dữ liệu thực địa đối chiếu Garmin & CSD/PSQI | `LIS2DW12` (25 Hz, `g`), `MAX30102` (50 Hz → HR/IBI/RMSSD), `TMP117` (1/30s, `°C`) | — | Trích xuất trực tiếp `kx_epoch_record_t` (32 bytes/epoch) khớp 1-1 công thức với Python |

### 1.2. Ánh xạ nhãn PSG chuẩn

- **DREAMT 2.2.0:**
  - **Loại bỏ hoàn toàn** các epoch nhãn `P` (Preparation — trước khi tắt đèn) và `Missing`.
  - `W` → **`0` (Wake)**
  - `N1`, `N2`, `N3`, `R` → **`1` (Sleep)**
- **PhysioNet Sleep-Accel:**
  - Loại bỏ nhãn `< 0` (unscored / missing).
  - `0` (Wake) → **`0` (Wake)**
  - `{1, 2, 3, 5}` (N1, N2, N3, REM) → **`1` (Sleep)**

---

## 2. Thiết kế Đặc trưng Bền vững trước Domain Shift (Hardware-Invariant Features)

Mọi đặc trưng được chia thành **2 tầng**:

- **Tầng 1 (Epoch Features — tính trực tiếp trên ESP32-S3 và Python):** Chỉ sử dụng đơn vị vật lý chuẩn (`g`, `deg`, `bpm`, `ms`, `°C`).
- **Tầng 2 (Within-Night Normalization & Multi-Scale Context — tính trên Backend từ chuỗi `kx_epoch_record_t` của cả phiên ngủ):** Loại bỏ chênh lệch phần cứng/cá nhân và cung cấp ngữ cảnh thời gian cho mô hình bảng (RF/LightGBM).

### 2.1. Bảng đặc trưng Tầng 1 (Epoch 30 giây — khớp 1-1 với `kx_epoch_record_t`)

| Nhóm | Tên đặc trưng | Công thức chuẩn hóa | Lý do bền vững với Domain Shift |
| :--- | :--- | :--- | :--- |
| **Gia tốc (ACC @ 25 Hz)** | `acc_enmo` | `mean(max(0, ‖a‖ − 1.0 g))` | Chuẩn hóa theo trọng lực 1g, ít phụ thuộc nhiễu DC |
| **Gia tốc** | `acc_mad` | `mean(\|‖a‖ − mean(‖a‖)\|)` | Độ lệch biên độ trung bình quanh trọng lực tức thời, bất biến với hướng đeo & offset DC |
| **Gia tốc** | `acc_activity_cnt` | Tổng biên độ vượt ngưỡng sau lọc thông dải 0.25–2.5 Hz (kiểu actigraphy) | Bất biến với hướng đeo cổ tay |
| **Gia tốc** | `acc_max_g` | `max(\|‖a‖ − 1.0\|)` | Đỉnh biên độ gia tốc động trong 30s, bắt cử động ngắn/giật mình |
| **Gia tốc** | `acc_z_angle` | `atan2(a_z, √(a_x² + a_y²))` (độ) | Tư thế cổ tay (phương pháp van Hees / Walch) |
| **Gia tốc** | `acc_angle_chg` | `Σ \|Δθ_z\|` (tổng trị tuyệt đối thay đổi góc cổ tay trong 30s) | Phản ánh xoay trở cổ tay, bất biến với biên độ tuyệt đối của cảm biến |
| **PPG / Nhịp tim** | `hr_mean`, `hr_std` | Trung bình & độ lệch chuẩn nhịp tim hợp lệ trong 30s | Bắt sự giảm nhịp tim khi vào giấc và dao động khi tỉnh |
| **PPG / HRV** | `rmssd_ms` | `√(mean(ΔIBI²))` (khi `ibi_count >= 10` và `ppg_sqi >= 60`) | Phản ánh hoạt tính phó giao cảm khi ngủ (nếu thiếu đặt `NaN`) |
| **Nhiệt độ da** | `temp_c` | Nhiệt độ da cổ tay trung bình 30s | Dùng để tính đặc trưng tương đối ở Tầng 2 (không đưa trực tiếp trị tuyệt đối vào cây quyết định!) |

### 2.2. Bảng đặc trưng Tầng 2 (Chuẩn hóa theo phiên ngủ & Ngữ cảnh thời gian)

1. **Chuẩn hóa nội đêm (Within-Night Normalization — cực kỳ quan trọng chống Domain Shift):**
   - `hr_rel_p20 = hr_mean - percentile_20(hr_mean_night)` và `hr_zscore_night = (hr_mean - median_night) / (IQR_night + 1e-3)`.
   - `temp_delta_night = temp_c - median(temp_c_night)` và `temp_slope_10m` (độ dốc tuyến tính 10 phút gần nhất = 20 epoch) — bắt tín hiệu **giãn mạch ngoại vi tăng nhiệt độ da cổ tay** khi vào giấc, hoàn toàn miễn nhiễm với sai số offset giữa Empatica E4 và TMP117!
   - `acc_enmo_log = log1p(acc_enmo * 1000)` để nén đuôi phân bố khi cử động mạnh.
2. **Đặc trưng ngữ cảnh đa thang thời gian (Multi-Scale Rolling Context):**
   - Với các tín hiệu chính (`acc_enmo_log`, `acc_angle_chg`, `hr_rel_p20`, `temp_delta_night`): tính `mean`, `std`, `max`, `min` trên các cửa sổ **±2.5 phút (11 epochs)** và **±5 phút (21 epochs)** (chế độ centered cho Backend A2; thêm nhánh causal quá khứ 5 phút cho nâng cấp A3 on-device).
3. **Đặc trưng thời gian trong phiên (Session Relative Time):**
   - `mins_from_tib_start` và `frac_of_session` *(chỉ dùng cẩn thận kèm ablation test để tránh mô hình học vẹt khung giờ cố định của phòng lab Duke!)*.

---

## 3. Ma trận Mô hình ML & DL cần thực nghiệm

| Nhóm mô hình | Mô hình cụ thể | Mục đích trong đồ án | Tương thích Phase 2 (A3 Edge) |
| :--- | :--- | :--- | :--- |
| **Baseline Quy tắc** | Cole-Kripke / Sadeh đơn giản (ACC only) | Mốc đối chứng tối thiểu chứng minh giá trị của ML đa cảm biến | Có |
| **ML Nhẹ #1 (Chính)** | **Random Forest** (`scikit-learn`) | Ứng viên chính #1, chống overfitting tốt, dễ giải thích SHAP | Có (`emlearn` / `m2cgen`) |
| **ML Nhẹ #2 (Chính)** | **LightGBM** (`lightgbm`) | Ứng viên chính #2, hỗ trợ tự nhiên giá trị thiếu `NaN` (khi PPG bị motion artifact!), tốc độ & độ chính xác cao | Có (`m2cgen` / `treelite` C code) |
| **DL Chuỗi thời gian (So sánh A2)** | **Compact 1D-CNN / BiGRU** (`PyTorch`, đầu vào chuỗi Tầng 1 của cả đêm: `[N_epochs, F_features]`) | Học tự động cấu trúc chuyển trạng thái giấc ngủ xuyên suốt cả đêm mà không cần cửa sổ rolling thủ công; so sánh trực tiếp với RF/LightGBM + Hậu xử lý | Chạy trên Backend (A2) |

---

## 4. Hậu xử lý Chuỗi thời gian (Temporal Post-Processing)

Đầu ra xác suất từng epoch $p_t = P(\text{Sleep}_t)$ từ RF / LightGBM thường có hiện tượng rung nhiễu (1–2 epoch Wake lẻ loi giữa giấc ngủ sâu), làm sai lệch nặng **SOL** và **WASO**. Thực nghiệm so sánh 3 kỹ thuật hậu xử lý:

1. **Ngưỡng tối ưu theo F1 / Balanced Accuracy** (tối ưu trên tập validation, không giữ cứng `0.5` vì lớp Sleep chiếm ~75–85% gây lệch lớp).
2. **Làm mượt xác suất (Gaussian / Moving Average 3–5 epochs)** kết hợp **quy tắc đoạn tối thiểu (Minimum Bout Rule)** (kiểu Webster rescoring: không công nhận đoạn ngủ đơn lẻ < 2 epoch sau đoạn tỉnh dài).
3. **Hidden Markov Model (HMM 2 trạng thái)** học ma trận chuyển trạng thái $P(S_t \mid S_{t-1})$ trên tập train để giải mã chuỗi tối ưu bằng Viterbi.

---

## 5. Kịch bản Đánh giá & Chống Gian lận Thực nghiệm (Validation Protocol)

1. **Chia tập theo đối tượng (Subject-Independent):**
   - **DREAMT 2.2.0 (100 người):** **5-Fold GroupKFold** theo `subject_id` (phân tầng theo nhóm AHI nếu có trong `participant_info.csv`).
   - **PhysioNet Sleep-Accel (31 người):** **5-Fold GroupKFold** hoặc **Leave-One-Subject-Out (LOSO)** để đối chiếu trực tiếp với kết quả bài báo gốc của Walch et al. (2019).
2. **Thí nghiệm Ablation (Chứng minh đóng góp từng cảm biến KxWatch):**
   - `Exp-1`: Chỉ Gia tốc (`ACC`)
   - `Exp-2`: Gia tốc + PPG (`ACC + HR/IBI`)
   - `Exp-3`: Đầy đủ 3 cảm biến KxWatch (`ACC + HR/IBI + Skin Temp`)
3. **Thí nghiệm Cross-Dataset Domain Shift:**
   - Huấn luyện nhánh `ACC + HR` trên **DREAMT 2.2.0** → kiểm thử zero-shot trên **PhysioNet Sleep-Accel** (và ngược lại). Đo độ suy giảm hiệu năng trước và sau khi áp dụng **Within-Night Normalization**.
4. **Bộ chỉ số đánh giá 2 cấp độ:**
   - **Cấp độ Epoch 30s:** `Balanced Accuracy`, `Macro-F1`, `Cohen's Kappa`, `Sleep Sensitivity (Recall Sleep)`, `Wake Specificity (Recall Wake — cực kỳ quan trọng!)`, `ROC-AUC`, `PR-AUC`.
   - **Cấp độ Lâm sàng theo Đêm (Night-Level Metrics):** `MAE`, `RMSE`, `Bias (Bland-Altman)` cho **TST (phút), SOL (phút), SE (%), WASO (phút)**.
