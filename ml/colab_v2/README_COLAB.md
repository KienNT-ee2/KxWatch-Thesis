# Sleep Classifiers v2 — Kiến trúc GitHub (Code) + Google Drive 5TB (Data & Experiments)

Thư mục `colab_v2/` là phiên bản **nâng cấp độc lập** (bản cũ trong `source/` ở thư mục gốc trên máy được giữ nguyên 100%).

---

## 1. Phân vai chuẩn giữa GitHub và Google Drive 5TB

| Thành phần | Nơi lưu trữ | Lý do |
| :--- | :--- | :--- |
| **Mã nguồn (`source/`), unit tests (`test/`), notebook (`run_on_colab.ipynb`), docs** | **GitHub** (`KxWatch-Thesis`) | Đọc/sửa bằng IDE trên máy, quản lý lịch sử commit/branch, sang Colab chỉ cần `git pull`. |
| **Dữ liệu thô Apple Watch (~2.24 GB), DREAMT (~20–40 GB), MESA** | **Google Drive 5TB** (`02_data_raw/`) | Quá nặng cho GitHub; lưu bất biến (chỉ đọc) trên Drive. |
| **Cache đặc trưng (`apple_watch_features/`, `dreamt_features_npz/`)** | **Google Drive 5TB** (`03_data_processed/`) | Trích xuất 1 lần, các phiên Colab sau copy sang `/content/` nạp trong vài giây. |
| **Kết quả từng đợt thí nghiệm (`figures/`, `tables/`, `logs/`, `run_metadata.json`)** | **Google Drive 5TB** (`04_experiments/`) | Tách theo `YYYY-MM-DD_HHMM_<TAG>_<git_commit>` → truy vết chính xác commit sinh ra từng bảng/hình. |

---

## 2. Cấu trúc trên Google Drive (`MyDrive/sleep_research/`)

```text
MyDrive/sleep_research/
├── 00_docs_and_papers/                 # Bài báo gốc (Walch 2019, DREAMT 2024), đề cương, tài liệu AASM
├── 02_data_raw/                        # CHỈ ĐỌC (Immutable)
│   ├── apple_watch/                    # (Tùy chọn) apple_watch_raw.zip (heart_rate, labels, motion)
│   ├── dreamt/                         # Bộ DREAMT từ PhysioNet
│   │   ├── participant_info.csv
│   │   ├── data_64Hz/                  # S002_whole_df.csv ... S101_whole_df.csv
│   │   └── data_100Hz/
│   └── mesa/                           # (Tùy chọn) bộ MESA từ NSRR
├── 03_data_processed/                  # Cache đặc trưng nhẹ, dùng lại nhiều lần
│   ├── apple_watch_cropped/
│   ├── apple_watch_features/           # 155 file *.out (~1.24 MB)
│   └── dreamt_features_npz/            # 100 file S*_dreamt_features.npz
├── 04_experiments/                     # Tách riêng từng đợt chạy kèm git_commit
│   └── 2026-12-08_1930_aw_loso_5models_<commit>/
│       ├── run_metadata.json           # Tự lưu git_repo, git_branch, git_commit, sklearn/Python, command
│       ├── logs/run.log
│       ├── figures/
│       └── tables/
└── 05_thesis_exports/                  # Hình & bảng bản chốt cho luận văn/báo cáo
```

> Không còn cần thư mục `01_code/` hay file `.zip` trên Drive nữa vì toàn bộ code nằm gọn trên GitHub `KxWatch-Thesis`!

---

## 3. Quy trình làm việc hằng ngày (cực gọn)

1. **Đưa `colab_v2/` vào repo `KxWatch-Thesis`** (ví dụ đặt ở `KxWatch-Thesis/colab_v2/` — đã có sẵn `.gitignore` chặn file nặng và `.zip`) rồi `git push`.
2. **Mở notebook trực tiếp từ GitHub trên Google Colab**:
   - Truy cập `https://colab.research.google.com/github/KienNT-ee2/KxWatch-Thesis/blob/main/colab_v2/run_on_colab.ipynb` (nếu repo Public) hoặc tải `run_on_colab.ipynb` mở trên Colab.
   - Nếu repo là **Private**: bật `IS_PRIVATE_REPO = True` ở Cell 2 và thêm GitHub Personal Access Token vào mục **Secrets** (biểu tượng hình chìa khóa bên trái Colab) với tên `GITHUB_TOKEN` (tuyệt đối không dán token trực tiếp vào code!).
3. **Vòng lặp phát triển:**
   - Đọc & sửa code trên máy bằng IDE → chạy test local → `git commit && git push`.
   - Sang Colab chỉ cần chạy lại **Cell 2 (`git pull`)** → chạy **Cell 4** → kết quả + `git_commit` tự động lưu vào `04_experiments/` trên Drive.
