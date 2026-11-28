# ML/DL Sleep/Wake Classification Pipeline (`ml/`)

Pipeline huấn luyện, đánh giá và thực nghiệm phân loại **Sleep (`1`) vs Wake (`0`)** theo từng **epoch 30 giây** trên 3 kênh cảm biến của KxWatch (`ACC` + `PPG/HR/IBI` + `Skin Temp`).

## Thành phần dự kiến (Giai đoạn 2)

- `data_loader.py` — Chuẩn hóa dữ liệu **DREAMT 2.2.0** (bỏ EDA, resample ACC 25 Hz) và **PhysioNet Sleep-Accel** về không gian kênh chung của KxWatch
- `features.py` — Trích xuất đặc trưng **Tầng 1** (khớp 1-1 `kx_epoch_record_t`) và **Tầng 2** (Within-Night Normalization + Multi-Scale Rolling Context)
- `models/` — Baseline quy tắc (Cole-Kripke/Sadeh), Random Forest, LightGBM, Compact 1D-CNN / BiGRU (PyTorch)
- `postprocess.py` — Tối ưu ngưỡng, làm mượt + Minimum Bout Rule (Webster), HMM 2 trạng thái (Viterbi)
- `evaluate.py` — 5-Fold GroupKFold / LOSO, Ablation (`ACC` vs `ACC+PPG` vs `ACC+PPG+Temp`), Cross-Dataset Domain Shift, Epoch-level & Night-level metrics (MAE/RMSE/Bland-Altman)

Xem đặc tả đầy đủ tại [`../docs/03_ml_sleep_wake_spec.md`](../docs/03_ml_sleep_wake_spec.md).
