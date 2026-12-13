from source.sleep_stage import SleepStage


class DreamtConfig:
    """
    Cấu hình chuẩn cho bộ dữ liệu DREAMT (PhysioNet - Duke University Sleep Disorder Lab).
    Hỗ trợ cả hai thư mục chuẩn trên PhysioNet: `data_64Hz/` (khuyến nghị) và `data_100Hz/`.
    """

    # Ánh xạ nhãn Sleep_Stage của DREAMT -> chuẩn SleepStage integer của pipeline
    STAGE_MAP = {
        'W': SleepStage.wake.value,
        'WAKE': SleepStage.wake.value,
        '0': SleepStage.wake.value,
        'N1': SleepStage.n1.value,
        '1': SleepStage.n1.value,
        'N2': SleepStage.n2.value,
        '2': SleepStage.n2.value,
        'N3': SleepStage.n3.value,
        '3': SleepStage.n3.value,
        'N4': SleepStage.n4.value,
        '4': SleepStage.n4.value,
        'R': SleepStage.rem.value,
        'REM': SleepStage.rem.value,
        '5': SleepStage.rem.value,
        # Giai đoạn chuẩn bị (Preparation) và khuyết nhãn -> loại bỏ khỏi valid_epochs
        'P': SleepStage.unscored.value,
        'MISSING': SleepStage.unscored.value,
        'UNKNOWN': SleepStage.unscored.value,
        '-1': SleepStage.unscored.value,
        '': SleepStage.unscored.value,
    }

    # Các tên cột tiêu chuẩn trong file CSV của DREAMT (data_64Hz / data_100Hz)
    TIMESTAMP_COL = 'TIMESTAMP'
    ACC_X_COL = 'ACC_X'
    ACC_Y_COL = 'ACC_Y'
    ACC_Z_COL = 'ACC_Z'
    BVP_COL = 'BVP'
    EDA_COL = 'EDA'
    TEMP_COL = 'TEMP'
    HR_COL = 'HR'
    IBI_COL = 'IBI'
    STAGE_COL = 'Sleep_Stage'

    # Empatica E4 lưu gia tốc gốc theo đơn vị 1/64 g (trọng lực ~64 thay vì ~1 g)
    E4_RAW_ACC_SCALE = 64.0
    RAW_ACC_DETECTION_THRESHOLD = 10.0

    # Ngưỡng sinh lý hợp lệ cho khoảng RR/IBI (giây): tương ứng 30–200 nhịp/phút
    IBI_MIN_SECONDS = 0.30
    IBI_MAX_SECONDS = 2.00

    # Ngưỡng sinh lý hợp lệ cho HR (bpm) và nhiệt độ da cổ tay (°C)
    HR_MIN_BPM = 35.0
    HR_MAX_BPM = 180.0
    TEMP_MIN_CELSIUS = 25.0
    TEMP_MAX_CELSIUS = 42.0

    # Ngưỡng cắt outlier sau robust z-score (chống méo thang đo trên MLP/LR/kNN)
    ROBUST_Z_CLIP = 5.0

    # Cửa sổ trích xuất đặc trưng (giây mỗi phía quanh epoch 30s)
    WINDOW_HALF_SECONDS = 10 * 30 - 15  # 285 giây mỗi phía -> tổng 600s (10 phút)
    ACC_MEDIUM_HALF_SECONDS = 120.0     # 120 giây mỗi phía -> tổng 270s (4.5 phút)
    HR_MEDIUM_HALF_SECONDS = 135.0      # 135 giây mỗi phía -> tổng 300s (5 phút)

    # Ngưỡng bất động chuẩn GGIR / van Hees cho gia tốc 3 trục
    ENMO_INACTIVITY_THRESHOLD_G = 0.02
    ANGLEZ_INACTIVITY_THRESHOLD_DEG = 5.0
