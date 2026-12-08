from enum import Enum


class FeatureType(Enum):
    count = "count"
    motion = "motion"
    heart_rate = "heart rate"
    cosine = "cosine"
    circadian_model = "circadian model"
    time = "time"
    # Các đặc trưng đa cảm biến mở rộng (ví dụ bộ dữ liệu DREAMT / Empatica E4)
    hrv = "hrv"
    eda = "eda"
    temperature = "temperature"
