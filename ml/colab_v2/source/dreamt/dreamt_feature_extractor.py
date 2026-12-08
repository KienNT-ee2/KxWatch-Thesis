import numpy as np
import pandas as pd
from scipy.signal import butter, filtfilt, find_peaks

from source.analysis.setup.feature_type import FeatureType
from source.dreamt.dreamt_config import DreamtConfig
from source.preprocessing.activity_count.activity_count_collection import ActivityCountCollection
from source.preprocessing.activity_count.activity_count_feature_service import ActivityCountFeatureService
from source.preprocessing.activity_count.activity_count_service import ActivityCountService
from source.preprocessing.epoch import Epoch
from source.preprocessing.heart_rate.heart_rate_collection import HeartRateCollection
from source.preprocessing.heart_rate.heart_rate_feature_service import HeartRateFeatureService
from source.preprocessing.time.time_based_feature_service import TimeBasedFeatureService
from source.sleep_stage import SleepStage


class DreamtFeatureExtractor:
    """
    Trích xuất đồng bộ cả 2 nhóm đặc trưng từ DataFrame DREAMT:
    1) Nhóm tương thích 100% Apple Watch: `count`, `heart_rate`, `cosine`, `time`
       (cho phép kiểm thử chéo trực tiếp Apple Watch <-> DREAMT).
    2) Nhóm mở rộng đa cảm biến Empatica E4: `hrv` (RMSSD, SDNN), `eda` (mean, std),
       `temperature` (mean, slope).
    """

    @staticmethod
    def map_stage_value(raw_value) -> int:
        if pd.isna(raw_value):
            return SleepStage.unscored.value
        key = str(raw_value).strip().upper()
        # Xử lý số dạng float string như "0.0", "5.0"
        if key.endswith('.0'):
            key = key[:-2]
        return DreamtConfig.STAGE_MAP.get(key, SleepStage.unscored.value)

    @staticmethod
    def normalize_acc_to_g(acc_x: np.ndarray, acc_y: np.ndarray, acc_z: np.ndarray) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
        """
        Tự động phát hiện đơn vị gia tốc của Empatica E4 (1/64 g so với g).
        Nếu độ lớn trung vị > 10, tự động chia cho 64 để đưa về đúng đơn vị `g` như Apple Watch.
        """
        ax = np.asarray(acc_x, dtype=float)
        ay = np.asarray(acc_y, dtype=float)
        az = np.asarray(acc_z, dtype=float)
        magnitude = np.sqrt(ax ** 2 + ay ** 2 + az ** 2)
        finite_mag = magnitude[np.isfinite(magnitude)]
        if finite_mag.size > 0 and float(np.median(finite_mag)) > DreamtConfig.RAW_ACC_DETECTION_THRESHOLD:
            scale = DreamtConfig.E4_RAW_ACC_SCALE
            return ax / scale, ay / scale, az / scale
        return ax, ay, az

    @staticmethod
    def compute_activity_counts_in_memory(timestamps: np.ndarray, acc_z_in_g: np.ndarray) -> np.ndarray:
        """
        Chạy đúng thuật toán Oakley/actant của `ActivityCountService` trực tiếp trong RAM
        (50 Hz -> bandpass 3-11 Hz -> 128 bin [0, 5] -> max2epochs 15s -> (c - 18) * 3.07).
        """
        mask = np.isfinite(timestamps) & np.isfinite(acc_z_in_g)
        ts = timestamps[mask]
        z = acc_z_in_g[mask]
        if ts.size < 100 or (ts[-1] - ts[0]) < 15.0:
            return np.empty((0, 2), dtype=float)

        fs = 50
        time_50hz = np.arange(ts[0], ts[-1], 1.0 / fs)
        z_data = np.interp(time_50hz, ts, z)

        w1 = 3.0 / (fs / 2.0)
        w2 = 11.0 / (fs / 2.0)
        b, a = butter(5, [w1, w2], btype='bandpass')
        z_filt = np.abs(filtfilt(b, a, z_data))

        bin_edges = np.linspace(0.0, 5.0, 129)
        binned = np.digitize(z_filt, bin_edges)
        counts = ActivityCountService.max2epochs(binned, fs, epoch=15)
        counts = (counts - 18.0) * 3.07
        counts[counts < 0] = 0.0

        time_counts = np.linspace(ts[0], ts[-1], counts.shape[0])
        return np.column_stack((time_counts, counts))

    @staticmethod
    def _downsample_1hz(timestamps: np.ndarray, values: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
        mask = np.isfinite(timestamps) & np.isfinite(values)
        ts = timestamps[mask]
        vals = values[mask]
        if ts.size == 0:
            return np.array([], dtype=float), np.array([], dtype=float)
        sec_bins = np.floor(ts).astype(np.int64)
        df_tmp = pd.DataFrame({'sec': sec_bins, 'val': vals})
        grouped = df_tmp.groupby('sec', sort=True)['val'].mean()
        return grouped.index.to_numpy(dtype=float), grouped.to_numpy(dtype=float)

    @staticmethod
    def _robust_zscore(values: np.ndarray) -> np.ndarray:
        arr = np.asarray(values, dtype=float)
        finite = arr[np.isfinite(arr)]
        if finite.size == 0:
            return np.zeros_like(arr)
        med = float(np.median(finite))
        iqr = float(np.percentile(finite, 75) - np.percentile(finite, 25))
        scale = iqr if iqr > 1e-6 else (float(np.std(finite)) if float(np.std(finite)) > 1e-6 else 1.0)
        out = (arr - med) / scale
        return np.nan_to_num(out, nan=0.0, posinf=0.0, neginf=0.0)

    @staticmethod
    def extract_valid_epochs_and_labels(df: pd.DataFrame) -> tuple[list[Epoch], np.ndarray]:
        """
        Gom dữ liệu theo từng epoch 30 giây, loại bỏ giai đoạn chuẩn bị `P` / `unscored`
        và các epoch thiếu hoàn toàn HR hoặc ACC.
        """
        timestamps = df[DreamtConfig.TIMESTAMP_COL].to_numpy(dtype=float)
        stages_raw = df[DreamtConfig.STAGE_COL].to_numpy()
        mapped_stages = np.fromiter(
            (DreamtFeatureExtractor.map_stage_value(v) for v in stages_raw),
            dtype=int,
            count=len(stages_raw),
        )

        valid_stage_mask = mapped_stages != SleepStage.unscored.value
        if not np.any(valid_stage_mask):
            return [], np.empty((0, 1), dtype=float)

        # Căn mốc epoch 30s từ timestamp đầu tiên có nhãn ngủ/thức hợp lệ (bỏ toàn bộ đoạn `P` đầu bản ghi)
        t0 = float(timestamps[valid_stage_mask][0])
        epoch_indices = np.floor((timestamps - t0) / Epoch.DURATION).astype(np.int64)

        hr_vals = df[DreamtConfig.HR_COL].to_numpy(dtype=float) if DreamtConfig.HR_COL in df.columns else None
        acc_z_vals = df[DreamtConfig.ACC_Z_COL].to_numpy(dtype=float) if DreamtConfig.ACC_Z_COL in df.columns else None

        work = pd.DataFrame({
            'epoch_idx': epoch_indices,
            'stage': mapped_stages,
            'has_hr': (np.isfinite(hr_vals) & (hr_vals > 0)) if hr_vals is not None else True,
            'has_acc': np.isfinite(acc_z_vals) if acc_z_vals is not None else True,
        })
        work = work[work['epoch_idx'] >= 0]

        valid_epochs = []
        labels = []
        for ep_idx, grp in work.groupby('epoch_idx', sort=True):
            stage_vals = grp['stage'].to_numpy()
            valid_in_ep = stage_vals[stage_vals != SleepStage.unscored.value]
            if valid_in_ep.size == 0:
                continue
            if not grp['has_hr'].any() or not grp['has_acc'].any():
                continue

            # Lấy nhãn xuất hiện nhiều nhất trong epoch 30 giây
            vals, counts = np.unique(valid_in_ep, return_counts=True)
            dominant_stage = int(vals[np.argmax(counts)])
            ep_timestamp = t0 + int(ep_idx) * Epoch.DURATION
            valid_epochs.append(Epoch(timestamp=ep_timestamp, index=len(valid_epochs)))
            labels.append(float(dominant_stage))

        return valid_epochs, np.asarray(labels, dtype=float).reshape(-1, 1)

    @staticmethod
    def _extract_ibi_events(df: pd.DataFrame) -> tuple[np.ndarray, np.ndarray]:
        """Lấy chuỗi sự kiện IBI (giây); nếu cột IBI khuyết, ước lượng dự phòng từ đỉnh BVP."""
        timestamps = df[DreamtConfig.TIMESTAMP_COL].to_numpy(dtype=float)
        if DreamtConfig.IBI_COL in df.columns:
            ibi = pd.to_numeric(df[DreamtConfig.IBI_COL], errors='coerce').to_numpy(dtype=float)
            valid = (
                np.isfinite(timestamps)
                & np.isfinite(ibi)
                & (ibi >= DreamtConfig.IBI_MIN_SECONDS)
                & (ibi <= DreamtConfig.IBI_MAX_SECONDS)
            )
            if np.count_nonzero(valid) >= 10:
                ts_v = timestamps[valid]
                ibi_v = ibi[valid]
                # Trong file 64Hz upsampled, IBI thường bị lặp giống nhau ở các mẫu liên tiếp -> lọc giữ điểm đổi giá trị
                change_mask = np.concatenate(([True], np.diff(ibi_v) != 0))
                if np.count_nonzero(change_mask) >= 10:
                    return ts_v[change_mask], ibi_v[change_mask]
                return ts_v, ibi_v

        # Dự phòng từ tín hiệu PPG/BVP nếu IBI không có
        if DreamtConfig.BVP_COL in df.columns and timestamps.size > 100:
            bvp = pd.to_numeric(df[DreamtConfig.BVP_COL], errors='coerce').to_numpy(dtype=float)
            dt = float(np.nanmedian(np.diff(timestamps[: min(2000, len(timestamps))])))
            if dt > 0:
                fs = 1.0 / dt
                min_dist = max(1, int(DreamtConfig.IBI_MIN_SECONDS * fs))
                clean_bvp = np.nan_to_num(bvp, nan=0.0)
                peaks, _ = find_peaks(clean_bvp, distance=min_dist)
                if peaks.size >= 10:
                    peak_ts = timestamps[peaks]
                    rr = np.diff(peak_ts)
                    valid_rr = (rr >= DreamtConfig.IBI_MIN_SECONDS) & (rr <= DreamtConfig.IBI_MAX_SECONDS)
                    return peak_ts[1:][valid_rr], rr[valid_rr]

        return np.array([], dtype=float), np.array([], dtype=float)

    @staticmethod
    def build_hrv_feature(df: pd.DataFrame, valid_epochs: list[Epoch]) -> np.ndarray:
        """Tính đặc trưng HRV theo từng epoch (2 cột: RMSSD, SDNN chuẩn hóa theo từng đêm)."""
        ibi_ts, ibi_vals = DreamtFeatureExtractor._extract_ibi_events(df)
        n_epochs = len(valid_epochs)
        if ibi_ts.size < 5 or n_epochs == 0:
            return np.zeros((n_epochs, 2), dtype=float)

        rmssd_list = np.zeros(n_epochs, dtype=float)
        sdnn_list = np.zeros(n_epochs, dtype=float)
        half = DreamtConfig.WINDOW_HALF_SECONDS

        for idx, ep in enumerate(valid_epochs):
            start_t = ep.timestamp - half
            end_t = ep.timestamp + Epoch.DURATION + half
            left = int(np.searchsorted(ibi_ts, start_t, side='left'))
            right = int(np.searchsorted(ibi_ts, end_t, side='right'))
            window_ibi = ibi_vals[left:right]
            if window_ibi.size >= 3:
                diffs = np.diff(window_ibi)
                rmssd_list[idx] = float(np.sqrt(np.mean(diffs ** 2)))
                sdnn_list[idx] = float(np.std(window_ibi))
            else:
                rmssd_list[idx] = np.nan
                sdnn_list[idx] = np.nan

        rmssd_norm = DreamtFeatureExtractor._robust_zscore(rmssd_list)
        sdnn_norm = DreamtFeatureExtractor._robust_zscore(sdnn_list)
        return np.column_stack((rmssd_norm, sdnn_norm))

    @staticmethod
    def build_eda_feature(df: pd.DataFrame, valid_epochs: list[Epoch]) -> np.ndarray:
        """Tính đặc trưng điện trở da EDA (2 cột: mean, std trong cửa sổ 600s, chuẩn hóa theo đêm)."""
        n_epochs = len(valid_epochs)
        if DreamtConfig.EDA_COL not in df.columns or n_epochs == 0:
            return np.zeros((n_epochs, 2), dtype=float)

        ts_1hz, eda_1hz = DreamtFeatureExtractor._downsample_1hz(
            df[DreamtConfig.TIMESTAMP_COL].to_numpy(dtype=float),
            pd.to_numeric(df[DreamtConfig.EDA_COL], errors='coerce').to_numpy(dtype=float),
        )
        if ts_1hz.size == 0:
            return np.zeros((n_epochs, 2), dtype=float)

        eda_z = DreamtFeatureExtractor._robust_zscore(eda_1hz)
        means = np.zeros(n_epochs, dtype=float)
        stds = np.zeros(n_epochs, dtype=float)
        half = DreamtConfig.WINDOW_HALF_SECONDS

        for idx, ep in enumerate(valid_epochs):
            left = int(np.searchsorted(ts_1hz, ep.timestamp - half, side='left'))
            right = int(np.searchsorted(ts_1hz, ep.timestamp + Epoch.DURATION + half, side='right'))
            win = eda_z[left:right]
            if win.size > 0:
                means[idx] = float(np.mean(win))
                stds[idx] = float(np.std(win))

        return np.column_stack((means, stds))

    @staticmethod
    def build_temperature_feature(df: pd.DataFrame, valid_epochs: list[Epoch]) -> np.ndarray:
        """Tính đặc trưng nhiệt độ da TEMP (2 cột: mean chuẩn hóa, độ dốc tuyến tính trong cửa sổ 600s)."""
        n_epochs = len(valid_epochs)
        if DreamtConfig.TEMP_COL not in df.columns or n_epochs == 0:
            return np.zeros((n_epochs, 2), dtype=float)

        ts_1hz, temp_1hz = DreamtFeatureExtractor._downsample_1hz(
            df[DreamtConfig.TIMESTAMP_COL].to_numpy(dtype=float),
            pd.to_numeric(df[DreamtConfig.TEMP_COL], errors='coerce').to_numpy(dtype=float),
        )
        if ts_1hz.size == 0:
            return np.zeros((n_epochs, 2), dtype=float)

        temp_z = DreamtFeatureExtractor._robust_zscore(temp_1hz)
        means = np.zeros(n_epochs, dtype=float)
        slopes = np.zeros(n_epochs, dtype=float)
        half = DreamtConfig.WINDOW_HALF_SECONDS

        for idx, ep in enumerate(valid_epochs):
            left = int(np.searchsorted(ts_1hz, ep.timestamp - half, side='left'))
            right = int(np.searchsorted(ts_1hz, ep.timestamp + Epoch.DURATION + half, side='right'))
            win_t = ts_1hz[left:right]
            win_v = temp_z[left:right]
            if win_v.size > 0:
                means[idx] = float(np.mean(win_v))
            if win_v.size >= 5:
                t_centered = (win_t - win_t[0]) / 60.0  # phút
                var_t = float(np.var(t_centered))
                if var_t > 1e-8:
                    slopes[idx] = float(np.cov(t_centered, win_v, bias=True)[0, 1] / var_t)

        return np.column_stack((means, slopes))

    @staticmethod
    def extract_all_features(subject_id: str, df: pd.DataFrame) -> tuple[np.ndarray, dict[FeatureType, np.ndarray]]:
        """Trích xuất toàn bộ nhãn và từ điển đặc trưng (tương thích hoàn toàn với `Subject`)."""
        valid_epochs, labels = DreamtFeatureExtractor.extract_valid_epochs_and_labels(df)
        if len(valid_epochs) == 0:
            return labels, {}

        timestamps = df[DreamtConfig.TIMESTAMP_COL].to_numpy(dtype=float)

        # 1. Activity count (từ ACC_Z quy đổi về g)
        _, _, acc_z_g = DreamtFeatureExtractor.normalize_acc_to_g(
            df[DreamtConfig.ACC_X_COL].to_numpy(dtype=float),
            df[DreamtConfig.ACC_Y_COL].to_numpy(dtype=float),
            df[DreamtConfig.ACC_Z_COL].to_numpy(dtype=float),
        )
        counts_array = DreamtFeatureExtractor.compute_activity_counts_in_memory(timestamps, acc_z_g)
        count_collection = ActivityCountCollection(subject_id=subject_id, data=counts_array)
        feature_count = ActivityCountFeatureService.build_from_collection(count_collection, valid_epochs)

        # 2. Heart rate feature (DoG + std, giống hệt pipeline Apple Watch)
        ts_hr, hr_1hz = DreamtFeatureExtractor._downsample_1hz(
            timestamps,
            pd.to_numeric(df[DreamtConfig.HR_COL], errors='coerce').to_numpy(dtype=float),
        )
        valid_hr_mask = hr_1hz > 0
        hr_array = np.column_stack((ts_hr[valid_hr_mask], hr_1hz[valid_hr_mask]))
        hr_collection = HeartRateCollection(subject_id=subject_id, data=hr_array)
        feature_hr = HeartRateFeatureService.build_from_collection(hr_collection, valid_epochs)

        # 3. Đặc trưng thời gian (Cosine & Time)
        feature_cosine = np.asarray(TimeBasedFeatureService.build_cosine(valid_epochs), dtype=float).reshape(-1, 1)
        feature_time = np.asarray(TimeBasedFeatureService.build_time(valid_epochs), dtype=float).reshape(-1, 1)

        # 4. Đặc trưng đa cảm biến Empatica E4 (HRV, EDA, Temperature)
        feature_hrv = DreamtFeatureExtractor.build_hrv_feature(df, valid_epochs)
        feature_eda = DreamtFeatureExtractor.build_eda_feature(df, valid_epochs)
        feature_temp = DreamtFeatureExtractor.build_temperature_feature(df, valid_epochs)

        feature_dictionary = {
            FeatureType.count: np.nan_to_num(feature_count, nan=0.0),
            FeatureType.heart_rate: np.nan_to_num(feature_hr, nan=0.0),
            FeatureType.cosine: np.nan_to_num(feature_cosine, nan=0.0),
            FeatureType.time: np.nan_to_num(feature_time, nan=0.0),
            FeatureType.hrv: np.nan_to_num(feature_hrv, nan=0.0),
            FeatureType.eda: np.nan_to_num(feature_eda, nan=0.0),
            FeatureType.temperature: np.nan_to_num(feature_temp, nan=0.0),
        }
        return labels, feature_dictionary
