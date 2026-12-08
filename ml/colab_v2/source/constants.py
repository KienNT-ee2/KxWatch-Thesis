import os
from multiprocessing import cpu_count
from pathlib import Path


def _get_project_root() -> Path:
    return Path(__file__).parent.parent


def is_running_on_colab() -> bool:
    return bool(os.environ.get('COLAB_RELEASE_TAG') or os.environ.get('COLAB_GPU')) or Path('/content').is_dir()


class Constants:
    # Ngưỡng phân loại (tương thích scikit-learn >= 0.21..1.8+)
    WAKE_THRESHOLD = 0.5
    REM_THRESHOLD = 0.35

    # Tính năng & tái lập kết quả
    INCLUDE_CIRCADIAN = False
    USE_SCALER_PIPELINE = True
    USE_GROUP_CV = True
    RANDOM_STATE = 42

    # Tham số thời gian chuẩn PSG (epoch 30 giây)
    EPOCH_DURATION_IN_SECONDS = 30
    SECONDS_PER_MINUTE = 60
    SECONDS_PER_DAY = 3600 * 24
    SECONDS_PER_HOUR = 3600

    # Nhật ký & tài nguyên CPU
    VERBOSE = True
    # None = tự dùng tối đa số CPU khả dụng (rất phù hợp trên Colab),
    # hoặc đặt biến môi trường SLEEP_NUM_WORKERS=4 để giới hạn trên máy cá nhân.
    NUM_WORKERS = None

    # Font mặc định đa nền tảng (có sẵn trên Linux/Colab, Windows và macOS)
    FONT_NAME = 'DejaVu Sans'

    # Đường dẫn thư mục động theo gốc dự án
    PROJECT_ROOT = _get_project_root()
    CROPPED_FILE_PATH = PROJECT_ROOT.joinpath('outputs/cropped/')
    FEATURE_FILE_PATH = PROJECT_ROOT.joinpath('outputs/features/')
    FIGURE_FILE_PATH = PROJECT_ROOT.joinpath('outputs/figures/')
    TABLE_FILE_PATH = PROJECT_ROOT.joinpath('outputs/tables/')
    DREAMT_DATA_PATH = PROJECT_ROOT.joinpath('data/dreamt/')
    DREAMT_FEATURE_PATH = PROJECT_ROOT.joinpath('outputs/features_dreamt/')

    LOWER_BOUND = -0.2
    MATLAB_PATH = '/Applications/MATLAB_R2019a.app/bin/matlab'

    @staticmethod
    def get_num_workers() -> int:
        available_cpus = max(1, cpu_count())
        env_workers = os.environ.get('SLEEP_NUM_WORKERS')
        if env_workers:
            try:
                return max(1, min(int(env_workers), available_cpus))
            except ValueError:
                pass
        if Constants.NUM_WORKERS is not None:
            return max(1, min(int(Constants.NUM_WORKERS), available_cpus))
        if is_running_on_colab():
            return available_cpus
        return max(1, min(4, available_cpus))

    @staticmethod
    def ensure_output_dirs() -> None:
        for directory in (
            Constants.CROPPED_FILE_PATH,
            Constants.FEATURE_FILE_PATH,
            Constants.FIGURE_FILE_PATH,
            Constants.TABLE_FILE_PATH,
            Constants.DREAMT_FEATURE_PATH,
        ):
            directory.mkdir(parents=True, exist_ok=True)
