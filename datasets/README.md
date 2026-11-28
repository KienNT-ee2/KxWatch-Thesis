# Datasets (Local Only — Ignored by Git)

Thư mục này dùng để lưu trữ các bộ dữ liệu công khai và dữ liệu thực địa trên máy cá nhân. Toàn bộ nội dung bên trong `datasets/*` (trừ file `README.md` này) đều bị `.gitignore` bỏ qua để tránh đẩy dữ liệu dung lượng lớn lên GitHub.

## Cấu trúc thư mục khuyến nghị

```text
datasets/
├── README.md
├── dreamt_2.2.0/          # DREAMT 2.2.0 (data_64Hz/, participant_info.csv) — bỏ cột EDA
├── sleep_accel/           # PhysioNet Motion and Heart Rate from a Wrist-Worn Wearable (Walch et al., 2019)
└── kxwatch_field/         # Dữ liệu thực địa (.kxb), đối chiếu Garmin Forerunner 165, nhật ký CSD/PSQI
```

Xem chi tiết quy tắc chuẩn hóa kênh tín hiệu và ánh xạ nhãn PSG tại [`../docs/03_ml_sleep_wake_spec.md`](../docs/03_ml_sleep_wake_spec.md).
