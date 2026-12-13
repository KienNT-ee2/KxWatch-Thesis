# PROJECT CONTEXT — Sleep Classifiers v2 (`KxWatch-Thesis`)

> **Hướng dẫn sử dụng cho trợ lý AI ở cuộc trò chuyện mới:** Đọc file này đầu tiên để nắm toàn bộ bối cảnh đề tài, quyết định kiến trúc đã thống nhất, trạng thái mã nguồn `colab_v2/` và các bước tiếp theo.  
> *(Cuộc trò chuyện gốc lưu đầy đủ chi tiết lịch sử trao đổi có ID: `67dd907a-1279-4ea4-a9d0-8a9a76ecb859`.)*

---

## 1. Tổng quan đề tài & Nguồn gốc mã nguồn

- **Mục tiêu đề tài:** Phân loại giai đoạn giấc ngủ từ cảm biến đeo cổ tay (gia tốc 3 trục MEMS, nhịp tim PPG, và mở rộng đa cảm biến) đối chiếu với chuẩn vàng đo đa ký giấc ngủ (PSG, epoch 30 giây), phục vụ hệ thống **KxWatch**:
  - Phân loại **2 lớp**: `Wake (0)` vs `Sleep (1)`.
  - Phân loại **3 lớp**: `Wake (0)` vs `NREM (1)` vs `REM (2)`.
  - Tính bộ chỉ số kiến trúc giấc ngủ vĩ mô theo từng đêm chuẩn **strict AASM**: `TIB` (phút), `TST` (phút), `WASO` (phút — chỉ đếm Wake nằm giữa epoch ngủ đầu và epoch ngủ cuối, loại trừ Final Wake), `SE` (%), kèm thống kê `Actual (Mean ± SD)`, `Predicted (Mean ± SD)`, `Bias`, `MAE`, `RMSE` xuất tự động ra `.csv` và `.tex`.
- **Repo Git chung của dự án:** `https://github.com/KienNT-ee2/KxWatch-Thesis.git`.
- **Nguyên tắc giữ bản cũ:** Bản mã nguồn cũ (gốc từ Walch et al., 2019 đã tùy chỉnh thêm `SleepMetricsCalculator`, `SleepMetricsSummarizer`, `TableBuilder` và giới hạn CPU) được giữ nguyên 100% trên máy cá nhân tại thư mục gốc `sleep_classifiers-main/source/`. Toàn bộ phát triển mới nằm độc lập trong `colab_v2/`.

---

## 2. Kiến trúc triển khai chuẩn (GitHub + Google Drive 5TB + Google Colab)

Chủ dự án có **gói Google Drive 5 TB** và muốn tổ chức theo chuẩn nghiên cứu ML tách bạch hoàn toàn Code và Dữ liệu:

| Thành phần | Nơi lưu trữ | Ghi chú |
| :--- | :--- | :--- |
| **Code (`source/`), Tests (`test/`), Notebook (`run_on_colab.ipynb`), Docs** | **GitHub** (`KienNT-ee2/KxWatch-Thesis`) | Đọc/sửa bằng IDE trên máy, `git push`, trên Colab chỉ `git pull`. Đã có `.gitignore` chặn dữ liệu nặng & `*.zip`. |
| **Dữ liệu thô bất biến** (`apple_watch`, `dreamt/data_64Hz`, `dreamt/data_100Hz`, `mesa`) | **Google Drive 5TB** (`MyDrive/sleep_research/02_data_raw/`) | Chỉ đọc (immutable), không sửa trực tiếp. |
| **Cache đặc trưng đã trích xuất** (`apple_watch_features/`, `dreamt_features_npz/`) | **Google Drive 5TB** (`MyDrive/sleep_research/03_data_processed/`) | Trích xuất 1 lần; các phiên Colab sau copy sang `/content/` để nạp trong vài giây. |
| **Kết quả từng đợt thí nghiệm** | **Google Drive 5TB** (`MyDrive/sleep_research/04_experiments/`) | Tự tạo thư mục `YYYY-MM-DD_HHMM_<EXP_TAG>_<git_commit>/` gồm `figures/`, `tables/`, `logs/run.log`, `run_metadata.json`. |
| **Hình & bảng bản chốt cho luận văn** | **Google Drive 5TB** (`MyDrive/sleep_research/05_thesis_exports/`) | Chọn lọc từ `04_experiments/` để chèn vào Word/LaTeX. |

- **Lưu ý Runtime Google Colab:** Chọn **CPU** (hoặc High-RAM CPU) vì toàn bộ 5 mô hình `scikit-learn` hiện tại chạy thuần CPU (bật GPU không tăng tốc). Chỉ chuyển sang GPU nếu giai đoạn sau phát triển thêm mô hình Deep Learning chuỗi thời gian (1D-CNN / BiLSTM / Transformer).
- **Lưu ý bảo mật Repo Private:** Nếu `KxWatch-Thesis` là Private, bật `IS_PRIVATE_REPO = True` trong Cell 2 của `run_on_colab.ipynb` và lưu token trong **Colab Secrets** với tên `GITHUB_TOKEN` (tuyệt đối không hardcode token vào notebook).

---

## 3. Các nâng cấp đã hoàn tất trong `colab_v2/`

### A. Tương thích Python 3.10–3.13+, NumPy 2.x, scikit-learn 1.5–1.8+ & Linux/Colab
- **`source/utils.py` & `source/analysis/classification/parameter_search.py`**:
  - Bỏ tham số `multi_class='auto'` (đã bị xóa ở scikit-learn 1.8).
  - Chuyển `LogisticRegression` sang `solver='saga'` (hỗ trợ cả L1/L2 và đa lớp multinomial) và tự động chọn grid `penalty` (`sklearn < 1.8`) hoặc `l1_ratio` (`sklearn >= 1.8`).
- **`source/analysis/performance/curve_performance.py`**: Sửa `from numpy import ndarray` (tương thích NumPy 2.x).
- **Không cần cài thêm gói ngoài trên Colab**: Đã chuyển `docx2txt` (`source/preprocessing/psg/psg_report_processor.py`) và `pyedflib` (`source/mesa/mesa_heart_rate_service.py`) sang lazy-import; sửa `SyntaxWarning` chuỗi escape trong `metadata_service.py`.
- **Đồ họa đa nền tảng**:
  - `performance_plot_builder.py`: Bỏ hardcode `C:/Windows/Fonts/arial.ttf`, dùng `Constants.FONT_NAME = 'DejaVu Sans'` + `_load_pil_font()` tự fallback trên Linux/Colab/Windows/macOS.
  - `curve_plot_builder.py`: `combine_plots_as_grid()` tự động ghép lưới `2×2` cho 2–4 mô hình và **`3×2` cho 5–6 mô hình** (không cắt mất mô hình thứ 5).
  - Tự động gọi `Constants.ensure_output_dirs()` trước khi lưu file.
- **Đọc CSV đặc trưng**: Các loader trong `source/preprocessing/` đã bổ sung `header=None` để không bị mất epoch đầu tiên.

### B. Chuẩn hóa kỹ thuật Machine Learning & Thêm mô hình mới
- **Chuẩn hóa đặc trưng chống rò rỉ**: Bọc `Logistic Regression`, `k-Nearest Neighbors`, `Neural Net` trong `Pipeline([('scaler', StandardScaler()), ('clf', ...)])` (`Constants.USE_SCALER_PIPELINE = True`).
- **Sửa lỗi huấn luyện**: `ClassifierService.train_classifier()` dùng `sklearn.base.clone()` (không mutate estimator gốc) và chỉ gán `class_weight='balanced'` cho mô hình thực sự hỗ trợ (`Random Forest`, `Logistic Regression`, `HistGradientBoosting`).
- **Chống subject leakage trong `GridSearchCV`**: `ClassifierInputBuilder.get_*_inputs_with_groups()` trả thêm vector `groups` theo `subject_id`; `ParameterSearch` dùng **`StratifiedGroupKFold`** (`Constants.USE_GROUP_CV = True`).
- **Tái lập kết quả**: Cố định `Constants.RANDOM_STATE = 42` trong `TrainTestSplitter` (không mutate list đầu vào, thêm `k_fold()`) và các mô hình.
- **Tối ưu tốc độ Neural Net**: Cấu hình `MLPClassifier(max_iter=500, tol=1e-3, n_iter_no_change=15)` giảm thời gian mỗi split từ >100s xuống ~4–8s trong khi vẫn đạt AUC cao nhất (~0.891 trên smoke test).
- **Mô hình thứ 5**: Bổ sung **`HistGradientBoosting`** (tốc độ cao, chịu được giá trị thiếu `NaN` của cảm biến đeo tay). Có cờ `--no-hgb` nếu muốn chỉ chạy đúng 4 mô hình gốc để đối chiếu.
- **CLI linh hoạt (`source/analysis/analysis_runner.py`)**: Hỗ trợ `--mode`: `quick`, `loso_sw`, `mc_sw`, `sleep_metrics`, `mc_3class`, `loso_3class`, `dreamt_sw`, `dreamt_3class`, `dreamt_tier1_sw`, `dreamt_tier1_3class`, `dreamt_ppg_stress`, `cross_aw_to_dreamt`, `all_apple_watch_sw`.

### C. Khung tích hợp bộ dữ liệu DREAMT & Tầng 1 KxWatch (`source/dreamt/`)
Đã thiết kế và cài đặt hoàn chỉnh các module cho bộ dữ liệu **DREAMT** (PhysioNet — Duke University Sleep Disorder Lab, 100 bệnh nhân lâm sàng đeo Empatica E4 + PSG 30s), bao gồm **Tầng 1 KxWatch (ACC-First, PPG-Optional, Missing-Aware)**:
- `dreamt_config.py`: Cấu hình cột `TIMESTAMP, BVP, ACC_X/Y/Z, EDA, TEMP, HR, IBI, Sleep_Stage`, ngưỡng sinh lý `HR [35, 180] bpm`, `TEMP [25, 42] °C`, cắt outlier `[-5, 5]` và ngưỡng bất động GGIR (`ENMO < 0.02g`, `dangleZ < 5°`).
- `dreamt_loader.py`: Tự tìm file trong `data/dreamt/data_64Hz/` (ưu tiên) hoặc `data_100Hz/`, đọc `participant_info.csv` (AHI, chẩn đoán OSA).
- `dreamt_feature_extractor.py`:
  - **Tự phát hiện & quy đổi đơn vị gia tốc Empatica E4** (`1/64 g` → `g` khi độ lớn trung vị > 10) trước khi tính đặc trưng.
  - Trích xuất 4 đặc trưng tương thích Apple Watch: `count`, `heart_rate` (DoG + std), `cosine`, `time`.
  - Trích xuất 3 nhóm Empatica E4 đã chống outlier (`[-5, 5]`): `hrv` (`RMSSD`, `SDNN`), `eda` (`mean`, `std`), và `temperature` (3 cột chuẩn `TMP117`: `temp_z_mean_600s`, `temp_slope_z_600s`, `temp_delta_onset`).
  - **Trích xuất 2 nhóm Tầng 1 KxWatch**:
    - `FeatureType.acc_3axis` (16 cột chuẩn `LIS2DW12` theo van Hees 2015/2018 & Sundararajan 2021): `ENMO`, `MAD`, `angleZ`, `dangleZ`, `inactivity_ratio` trên 3 cửa sổ (`30s / 270s / 600s`) + `lag/lead` ($t\pm 1, t\pm 2$).
    - `FeatureType.hr_robust` (5 cột chuẩn `MAX30102` cổ tay, **giữ `NaN` thật** để `HistGradientBoosting` rẽ nhánh Missing-Aware): `hr_z_mean_30s`, `hr_z_mean_300s`, `hr_std_300s`, `hr_slope_300s`, `hr_valid_ratio_30s`.
- `dreamt_subject_builder.py` & `dreamt_data_service.py`: Đóng gói `Subject`, tự lưu/nạp cache `.npz` tại `outputs/features_dreamt/` kèm **phiên bản hóa `CACHE_SCHEMA_VERSION = 2`** (tự phát hiện cache v1 cũ để nâng cấp).
- `dreamt_ppg_stress.py`: Module đánh giá độ bền trước suy giảm PPG giả lập của `MAX30102` cổ tay (0% → 100% dropout ưu tiên lúc cử động tay + nhiễu Gaussian + tùy chọn PPG dropout augmentation lúc train), xuất CSV/LaTeX (kèm AASM MAE `TST/WASO/SE`) và biểu đồ.
- **Chuẩn hóa Pipeline mới (`source/utils.py`):** `LR`, `NN`, `kNN` dùng `SimpleImputer(median) + RobustScaler`; `RF` dùng `SimpleImputer(median)`; riêng `HistGradientBoosting` giữ `NaN` tự nhiên (Missing-Aware). `MLP` mở rộng `alpha` lên `[10.0, 1.0, 0.1, 0.01, 0.001]`. `TableBuilder` tự động nhận diện caption dataset (`DREAMT` / `Apple Watch` / `MESA`) và hỗ trợ xuất bảng AASM theo từng bệnh nhân ngay trong K-fold (`build_k_fold_with_per_subject`).

---

## 4. Trạng thái kiểm thử đã xác nhận

Đã kiểm thử trên môi trường cục bộ (**Python 3.12.2, scikit-learn 1.6.1, NumPy 2.2.3, Pandas 2.2.3**):
- `python -m unittest discover -s test/v2 -v`: **8/8 PASSED** (bao gồm giả lập chuyển đổi `l1_ratio` cho sklearn 1.8+, cả 5 mô hình 2 lớp & 3 lớp, lưới 5 mô hình `3×2`, font fallback, và end-to-end DREAMT CSV → quy đổi `1/64 g` → lọc nhãn `P` → cache `.npz` → K-fold đa cảm biến & cross-dataset + AASM sleep metrics).
- Bộ test chỉ số giấc ngủ AASM (`test_sleep_metrics*`): **15/15 PASSED**.
- Smoke test thực tế trên 31 đối tượng Apple Watch (`colab_v2/outputs/features/`, 3-fold trên 6 đối tượng, `Motion + HR + Cosine`):
  - `Neural Net`: AUC `0.891` | `Random Forest`: `0.882` | `k-Nearest Neighbors`: `0.876` | `HistGradientBoosting`: `0.870` | `Logistic Regression`: `0.852`.

---

## 5. Các bước tiếp theo dự kiến (Next Steps)

1. **Chuyển `colab_v2/` vào repo `KxWatch-Thesis`** và đẩy lên GitHub (chú ý cấu hình biến `PROJECT_SUBDIR` ở Cell 2 của `run_on_colab.ipynb` khớp với đường dẫn thực tế trong repo).
2. **Chạy thực nghiệm bộ Apple Watch (31 đối tượng) trên Google Colab**:
   - Chạy thử `MODE = 'quick'` → kiểm tra kết quả tự lưu vào `MyDrive/sleep_research/04_experiments/`.
   - Chạy đầy đủ `loso_sw` (5 mô hình + bảng AASM `TIB/TST/WASO/SE`), `mc_sw` và `mc_3class`; so sánh với kết quả bản cũ trên máy (có thể chạy thêm `--no-hgb` nếu cần bảng đối chiếu 4 mô hình).
3. **Tải và triển khai bộ dữ liệu DREAMT từ PhysioNet** *(yêu cầu tài khoản PhysioNet xác thực + ký DUA)*:
   - Đặt `data_64Hz/` và `participant_info.csv` vào `MyDrive/sleep_research/02_data_raw/dreamt/`.
   - Chạy trích xuất đặc trưng 1 lần lưu cache `.npz` về `03_data_processed/dreamt_features_npz/`.
   - Thực hiện 3 nhóm thí nghiệm cho luận văn:
     1. `dreamt_sw` & `dreamt_3class`: so sánh đặc trưng cơ bản (`Motion + HR + Cosine`) vs đa cảm biến (`+ HRV + EDA + TEMP`) trên 100 bệnh nhân.
     2. `cross_aw_to_dreamt`: kiểm thử chéo thiết bị & quần thể (train Apple Watch người khỏe mạnh → test DREAMT bệnh nhân lâm sàng).
     3. Phân tích sai số `TIB`, `TST`, `WASO`, `SE` phân tầng theo mức độ ngưng thở khi ngủ (AHI) từ `participant_info.csv`.
4. **(Hướng mở rộng nâng cao sau khi có baseline tốt):** Bổ sung mô hình chuỗi thời gian (HMM/CRF hậu xử lý hoặc 1D-CNN/BiLSTM/Transformer trên GPU Colab) để cải thiện sâu bài toán phân loại 3 lớp (`Wake/NREM/REM`) và 4 lớp (`Wake/Light/Deep/REM`).
