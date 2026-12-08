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

    # Cửa sổ trích xuất đặc trưng 600 giây (khớp với ActivityCountFeatureService & HeartRateFeatureService)
    WINDOW_HALF_SECONDS = 10 * 30 - 15  # 285 giây mỗi phía quanh epoch 30s -> tổng 600s
