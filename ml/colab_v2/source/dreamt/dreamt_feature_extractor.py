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
    def _robust_zscore(
        values: np.ndarray,
        clip: float = DreamtConfig.ROBUST_Z_CLIP,
        keep_nan: bool = False,
    ) -> np.ndarray:
        arr = np.asarray(values, dtype=float)
        finite_mask = np.isfinite(arr)
        finite = arr[finite_mask]
        if finite.size == 0:
            return np.full_like(arr, np.nan) if keep_nan else np.zeros_like(arr)
        med = float(np.median(finite))
        iqr = float(np.percentile(finite, 75) - np.percentile(finite, 25))
        std = float(np.std(finite))
        scale = iqr if iqr > 1e-6 else (std if std > 1e-6 else 1.0)
        out = (arr - med) / scale
        if clip is not None and clip > 0:
            out = np.where(finite_mask, np.clip(out, -clip, clip), np.nan)
        if keep_nan:
            return np.where(finite_mask, out, np.nan)
        return np.nan_to_num(out, nan=0.0, posinf=0.0, neginf=0.0)

    @staticmethod
    def _aggregate_acc_1hz(
        timestamps: np.ndarray,
        acc_x_g: np.ndarray,
        acc_y_g: np.ndarray,
        acc_z_g: np.ndarray,
    ) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
        """
        Gom gia tốc 3 trục (đơn vị g) về 1 Hz bằng phép toán vector hóa NumPy:
        trả về (secs, enmo_1hz, mad_1hz, anglez_1hz, danglez_1hz).
        """
        mask = (
            np.isfinite(timestamps)
            & np.isfinite(acc_x_g)
            & np.isfinite(acc_y_g)
            & np.isfinite(acc_z_g)
        )
        if not np.any(mask):
            empty = np.array([], dtype=float)
            return empty, empty, empty, empty, empty

        ts = timestamps[mask]
        ax = acc_x_g[mask]
        ay = acc_y_g[mask]
        az = acc_z_g[mask]

        sec_bins = np.floor(ts).astype(np.int64)
        if sec_bins.size > 1 and np.any(np.diff(sec_bins) < 0):
            order = np.argsort(sec_bins, kind='mergesort')
            sec_bins = sec_bins[order]
            ax = ax[order]
            ay = ay[order]
            az = az[order]

        unique_secs, start_idx, counts = np.unique(sec_bins, return_index=True, return_counts=True)
        counts_f = counts.astype(float)

        mag = np.sqrt(ax * ax + ay * ay + az * az)
        enmo_samples = np.maximum(0.0, mag - 1.0)

        enmo_1hz = np.add.reduceat(enmo_samples, start_idx) / counts_f
        mag_mean_1hz = np.add.reduceat(mag, start_idx) / counts_f
        mag_mean_expanded = np.repeat(mag_mean_1hz, counts)
        mad_1hz = np.add.reduceat(np.abs(mag - mag_mean_expanded), start_idx) / counts_f

        ax_1hz = np.add.reduceat(ax, start_idx) / counts_f
        ay_1hz = np.add.reduceat(ay, start_idx) / counts_f
        az_1hz = np.add.reduceat(az, start_idx) / counts_f
        anglez_1hz = np.degrees(np.arctan2(az_1hz, np.sqrt(ax_1hz * ax_1hz + ay_1hz * ay_1hz + 1e-12)))

        if anglez_1hz.size > 1:
            danglez_1hz = np.abs(np.diff(anglez_1hz, prepend=anglez_1hz[0]))
            gap_mask = np.diff(unique_secs, prepend=unique_secs[0]) > 2
            danglez_1hz[gap_mask] = 0.0
        else:
            danglez_1hz = np.zeros_like(anglez_1hz)

        return unique_secs.astype(float), enmo_1hz, mad_1hz, anglez_1hz, danglez_1hz

    @staticmethod
    def build_acc_3axis_feature(df: pd.DataFrame, valid_epochs: list[Epoch]) -> np.ndarray:
        """
        Đặc trưng gia tốc 3 trục chuẩn KxWatch (LIS2DW12) theo van Hees (2015/2018) & Sundararajan (2021):
        16 cột kết hợp ENMO, MAD, góc cổ tay angleZ, tỷ lệ bất động trên 3 cửa sổ (30s / 270s / 600s)
        và ngữ cảnh lân cận lag/lead (t-2, t-1, t+1, t+2).
        """
        n_epochs = len(valid_epochs)
        if n_epochs == 0:
            return np.zeros((0, 16), dtype=float)

        timestamps = df[DreamtConfig.TIMESTAMP_COL].to_numpy(dtype=float)
        ax_g, ay_g, az_g = DreamtFeatureExtractor.normalize_acc_to_g(
            df[DreamtConfig.ACC_X_COL].to_numpy(dtype=float),
            df[DreamtConfig.ACC_Y_COL].to_numpy(dtype=float),
            df[DreamtConfig.ACC_Z_COL].to_numpy(dtype=float),
        )
        secs, enmo_1hz, mad_1hz, anglez_1hz, danglez_1hz = DreamtFeatureExtractor._aggregate_acc_1hz(
            timestamps, ax_g, ay_g, az_g
        )
        if secs.size == 0:
            return np.zeros((n_epochs, 16), dtype=float)

        inactive_1hz = (
            (enmo_1hz < DreamtConfig.ENMO_INACTIVITY_THRESHOLD_G)
            & (danglez_1hz < DreamtConfig.ANGLEZ_INACTIVITY_THRESHOLD_DEG)
        ).astype(float)

        feats = np.zeros((n_epochs, 16), dtype=float)
        med_half = DreamtConfig.ACC_MEDIUM_HALF_SECONDS
        long_half = DreamtConfig.WINDOW_HALF_SECONDS

        for idx, ep in enumerate(valid_epochs):
            t_start = ep.timestamp
            t_end = ep.timestamp + Epoch.DURATION

            # 1. Cửa sổ 30s (tức thời trong epoch)
            l30 = int(np.searchsorted(secs, t_start, side='left'))
            r30 = int(np.searchsorted(secs, t_end, side='right'))
            if r30 > l30:
                e30 = enmo_1hz[l30:r30]
                m30 = mad_1hz[l30:r30]
                a30 = anglez_1hz[l30:r30]
                da30 = danglez_1hz[l30:r30]
                feats[idx, 0] = float(np.log1p(100.0 * np.mean(e30)))
                feats[idx, 1] = float(np.log1p(100.0 * np.max(e30)))
                feats[idx, 2] = float(np.log1p(100.0 * np.mean(m30)))
                feats[idx, 3] = float(np.std(a30))
                feats[idx, 4] = float(np.log1p(np.sum(da30)))
                feats[idx, 5] = float(np.mean(inactive_1hz[l30:r30]))

            # 2. Cửa sổ trung hạn (±120s -> tổng 270s)
            lm = int(np.searchsorted(secs, t_start - med_half, side='left'))
            rm = int(np.searchsorted(secs, t_end + med_half, side='right'))
            if rm > lm:
                em = enmo_1hz[lm:rm]
                mm = mad_1hz[lm:rm]
                dam = danglez_1hz[lm:rm]
                feats[idx, 6] = float(np.log1p(100.0 * np.mean(em)))
                feats[idx, 7] = float(np.log1p(100.0 * np.std(em)))
                feats[idx, 8] = float(np.log1p(100.0 * np.mean(mm)))
                feats[idx, 9] = float(np.log1p(np.mean(dam)))

            # 3. Cửa sổ dài hạn (±285s -> tổng 600s)
            ll = int(np.searchsorted(secs, t_start - long_half, side='left'))
            rl = int(np.searchsorted(secs, t_end + long_half, side='right'))
            if rl > ll:
                feats[idx, 10] = float(np.log1p(100.0 * np.mean(enmo_1hz[ll:rl])))
                feats[idx, 11] = float(np.std(anglez_1hz[ll:rl]))

        # 4. Ngữ cảnh lân cận lag/lead (t-2, t-1, t+1, t+2) trên enmo_mean_30s
        enmo_series = feats[:, 0]
        for col_idx, shift in ((12, -2), (13, -1), (14, 1), (15, 2)):
            if shift < 0:
                k = -shift
                padded = np.concatenate((np.repeat(enmo_series[0], min(k, n_epochs)), enmo_series[: max(0, n_epochs - k)]))
            else:
                k = shift
                padded = np.concatenate((enmo_series[min(k, n_epochs):], np.repeat(enmo_series[-1], min(k, n_epochs))))
            feats[:, col_idx] = padded[:n_epochs]

        return np.nan_to_num(feats, nan=0.0, posinf=0.0, neginf=0.0)

    @staticmethod
    def build_hr_robust_feature(df: pd.DataFrame, valid_epochs: list[Epoch]) -> np.ndarray:
        """
        Đặc trưng nhịp tim chịu nhiễu & Missing-Aware (5 cột) thiết kế cho MAX30102 cổ tay:
        [hr_z_mean_30s, hr_z_mean_300s, hr_std_300s, hr_slope_300s, hr_valid_ratio_30s].
        Giữ nguyên `NaN` ở 4 cột đầu khi epoch thiếu tín hiệu PPG sạch để cây tăng cường tự rẽ nhánh.
        """
        n_epochs = len(valid_epochs)
        if n_epochs == 0:
            return np.zeros((0, 5), dtype=float)
        if DreamtConfig.HR_COL not in df.columns:
            out = np.full((n_epochs, 5), np.nan, dtype=float)
            out[:, 4] = 0.0
            return out

        ts_raw = df[DreamtConfig.TIMESTAMP_COL].to_numpy(dtype=float)
        hr_raw = pd.to_numeric(df[DreamtConfig.HR_COL], errors='coerce').to_numpy(dtype=float)
        valid_hr = (
            np.isfinite(ts_raw)
            & np.isfinite(hr_raw)
            & (hr_raw >= DreamtConfig.HR_MIN_BPM)
            & (hr_raw <= DreamtConfig.HR_MAX_BPM)
        )
        if not np.any(valid_hr):
            out = np.full((n_epochs, 5), np.nan, dtype=float)
            out[:, 4] = 0.0
            return out

        ts_1hz, hr_1hz = DreamtFeatureExtractor._downsample_1hz(ts_raw[valid_hr], hr_raw[valid_hr])
        if ts_1hz.size == 0:
            out = np.full((n_epochs, 5), np.nan, dtype=float)
            out[:, 4] = 0.0
            return out

        hr_z = DreamtFeatureExtractor._robust_zscore(hr_1hz, clip=DreamtConfig.ROBUST_Z_CLIP, keep_nan=True)
        hr_z_30s = np.full(n_epochs, np.nan, dtype=float)
        hr_z_300s = np.full(n_epochs, np.nan, dtype=float)
        hr_std_300s = np.full(n_epochs, np.nan, dtype=float)
        hr_slope_raw = np.full(n_epochs, np.nan, dtype=float)
        hr_valid_ratio = np.zeros(n_epochs, dtype=float)
        half_hr = DreamtConfig.HR_MEDIUM_HALF_SECONDS

        for idx, ep in enumerate(valid_epochs):
            t_start = ep.timestamp
            t_end = ep.timestamp + Epoch.DURATION

            l30 = int(np.searchsorted(ts_1hz, t_start, side='left'))
            r30 = int(np.searchsorted(ts_1hz, t_end, side='right'))
            w30 = hr_z[l30:r30]
            w30_fin = w30[np.isfinite(w30)]
            hr_valid_ratio[idx] = float(min(1.0, w30_fin.size / float(Epoch.DURATION)))
            if w30_fin.size >= 3:
                hr_z_30s[idx] = float(np.mean(w30_fin))

            lm = int(np.searchsorted(ts_1hz, t_start - half_hr, side='left'))
            rm = int(np.searchsorted(ts_1hz, t_end + half_hr, side='right'))
            wm_t = ts_1hz[lm:rm]
            wm_v = hr_z[lm:rm]
            fin_m = np.isfinite(wm_v)
            if np.count_nonzero(fin_m) >= 15:
                v_fin = wm_v[fin_m]
                t_fin = wm_t[fin_m]
                hr_z_300s[idx] = float(np.mean(v_fin))
                hr_std_300s[idx] = float(np.clip(np.std(v_fin), 0.0, DreamtConfig.ROBUST_Z_CLIP))
                t_min = (t_fin - t_fin[0]) / 60.0
                var_t = float(np.var(t_min))
                if var_t > 1e-8:
                    hr_slope_raw[idx] = float(np.cov(t_min, v_fin, bias=True)[0, 1] / var_t)

        hr_slope_z = DreamtFeatureExtractor._robust_zscore(
            hr_slope_raw, clip=DreamtConfig.ROBUST_Z_CLIP, keep_nan=True
        )
        return np.column_stack((hr_z_30s, hr_z_300s, hr_std_300s, hr_slope_z, hr_valid_ratio))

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
            # ACC-First & Missing-Aware: chỉ bắt buộc có ACC hợp lệ; giữ nguyên epoch thiếu HR để
            # không làm méo TIB/TST/WASO và bảo toàn NaN thật cho `hr_robust`.
            if not grp['has_acc'].any():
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
        """Tính đặc trưng điện trở da EDA (2 cột: mean, std trong cửa sổ 600s, chuẩn hóa & clip theo đêm)."""
        n_epochs = len(valid_epochs)
        if DreamtConfig.EDA_COL not in df.columns or n_epochs == 0:
            return np.zeros((n_epochs, 2), dtype=float)

        ts_1hz, eda_1hz = DreamtFeatureExtractor._downsample_1hz(
            df[DreamtConfig.TIMESTAMP_COL].to_numpy(dtype=float),
            pd.to_numeric(df[DreamtConfig.EDA_COL], errors='coerce').to_numpy(dtype=float),
        )
        if ts_1hz.size == 0:
            return np.zeros((n_epochs, 2), dtype=float)

        eda_z = DreamtFeatureExtractor._robust_zscore(eda_1hz, clip=DreamtConfig.ROBUST_Z_CLIP)
        means = np.zeros(n_epochs, dtype=float)
        stds = np.zeros(n_epochs, dtype=float)
        half = DreamtConfig.WINDOW_HALF_SECONDS

        for idx, ep in enumerate(valid_epochs):
            left = int(np.searchsorted(ts_1hz, ep.timestamp - half, side='left'))
            right = int(np.searchsorted(ts_1hz, ep.timestamp + Epoch.DURATION + half, side='right'))
            win = eda_z[left:right]
            if win.size > 0:
                means[idx] = float(np.clip(np.mean(win), -DreamtConfig.ROBUST_Z_CLIP, DreamtConfig.ROBUST_Z_CLIP))
                stds[idx] = float(np.clip(np.std(win), 0.0, DreamtConfig.ROBUST_Z_CLIP))

        return np.column_stack((means, stds))

    @staticmethod
    def build_temperature_feature(df: pd.DataFrame, valid_epochs: list[Epoch]) -> np.ndarray:
        """
        Tính đặc trưng nhiệt độ da TEMP (3 cột chuẩn TMP117, chống outlier):
        [temp_z_mean_600s, temp_slope_z_600s, temp_delta_onset].
        Lọc giá trị ngoài dải sinh lý [25°C, 42°C] và cắt ngưỡng [-5, 5] để không làm méo thang đo MLP/LR.
        """
        n_epochs = len(valid_epochs)
        if DreamtConfig.TEMP_COL not in df.columns or n_epochs == 0:
            return np.zeros((n_epochs, 3), dtype=float)

        ts_raw = df[DreamtConfig.TIMESTAMP_COL].to_numpy(dtype=float)
        temp_raw = pd.to_numeric(df[DreamtConfig.TEMP_COL], errors='coerce').to_numpy(dtype=float)
        phys_mask = (
            np.isfinite(ts_raw)
            & np.isfinite(temp_raw)
            & (temp_raw >= DreamtConfig.TEMP_MIN_CELSIUS)
            & (temp_raw <= DreamtConfig.TEMP_MAX_CELSIUS)
        )
        if not np.any(phys_mask):
            return np.zeros((n_epochs, 3), dtype=float)

        ts_1hz, temp_1hz = DreamtFeatureExtractor._downsample_1hz(ts_raw[phys_mask], temp_raw[phys_mask])
        if ts_1hz.size == 0:
            return np.zeros((n_epochs, 3), dtype=float)

        clip_lim = DreamtConfig.ROBUST_Z_CLIP
        temp_z = DreamtFeatureExtractor._robust_zscore(temp_1hz, clip=clip_lim)
        means = np.zeros(n_epochs, dtype=float)
        slopes_raw = np.zeros(n_epochs, dtype=float)
        half = DreamtConfig.WINDOW_HALF_SECONDS

        for idx, ep in enumerate(valid_epochs):
            left = int(np.searchsorted(ts_1hz, ep.timestamp - half, side='left'))
            right = int(np.searchsorted(ts_1hz, ep.timestamp + Epoch.DURATION + half, side='right'))
            win_t = ts_1hz[left:right]
            win_v = temp_z[left:right]
            if win_v.size > 0:
                means[idx] = float(np.clip(np.mean(win_v), -clip_lim, clip_lim))
            if win_v.size >= 5:
                t_centered = (win_t - win_t[0]) / 60.0  # phút
                var_t = float(np.var(t_centered))
                if var_t > 1e-8:
                    slopes_raw[idx] = float(np.cov(t_centered, win_v, bias=True)[0, 1] / var_t)

        # Chuẩn hóa lại độ dốc theo đêm & tính độ lệch nhiệt độ so với 15 phút đầu đêm (30 epoch đầu)
        slopes_z = DreamtFeatureExtractor._robust_zscore(slopes_raw, clip=clip_lim)
        onset_baseline = float(np.median(means[: min(30, n_epochs)]))
        delta_onset = np.clip(means - onset_baseline, -clip_lim, clip_lim)

        return np.column_stack((means, slopes_z, delta_onset))

    @staticmethod
    def extract_all_features(subject_id: str, df: pd.DataFrame) -> tuple[np.ndarray, dict[FeatureType, np.ndarray]]:
        """Trích xuất toàn bộ nhãn và từ điển đặc trưng (gồm cả baseline Walch và Tầng 1 KxWatch)."""
        valid_epochs, labels = DreamtFeatureExtractor.extract_valid_epochs_and_labels(df)
        if len(valid_epochs) == 0:
            return labels, {}

        timestamps = df[DreamtConfig.TIMESTAMP_COL].to_numpy(dtype=float)

        # 1. Activity count (từ ACC_Z quy đổi về g — tương thích ngược Apple Watch)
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
        if np.count_nonzero(valid_hr_mask) >= 2:
            hr_array = np.column_stack((ts_hr[valid_hr_mask], hr_1hz[valid_hr_mask]))
            hr_collection = HeartRateCollection(subject_id=subject_id, data=hr_array)
            feature_hr = HeartRateFeatureService.build_from_collection(hr_collection, valid_epochs)
        else:
            feature_hr = np.zeros((len(valid_epochs), 1), dtype=float)

        # 3. Đặc trưng thời gian (Cosine & Time)
        feature_cosine = np.asarray(TimeBasedFeatureService.build_cosine(valid_epochs), dtype=float).reshape(-1, 1)
        feature_time = np.asarray(TimeBasedFeatureService.build_time(valid_epochs), dtype=float).reshape(-1, 1)

        # 4. Đặc trưng đa cảm biến Empatica E4 (HRV, EDA, Temperature chống outlier)
        feature_hrv = DreamtFeatureExtractor.build_hrv_feature(df, valid_epochs)
        feature_eda = DreamtFeatureExtractor.build_eda_feature(df, valid_epochs)
        feature_temp = DreamtFeatureExtractor.build_temperature_feature(df, valid_epochs)

        # 5. Đặc trưng Tầng 1 KxWatch: Gia tốc 3 trục đa cửa sổ (16 cột) & HR chịu nhiễu Missing-Aware (5 cột)
        feature_acc_3axis = DreamtFeatureExtractor.build_acc_3axis_feature(df, valid_epochs)
        feature_hr_robust = DreamtFeatureExtractor.build_hr_robust_feature(df, valid_epochs)

        feature_dictionary = {
            FeatureType.count: np.nan_to_num(feature_count, nan=0.0),
            FeatureType.heart_rate: np.nan_to_num(feature_hr, nan=0.0),
            FeatureType.cosine: np.nan_to_num(feature_cosine, nan=0.0),
            FeatureType.time: np.nan_to_num(feature_time, nan=0.0),
            FeatureType.hrv: np.nan_to_num(feature_hrv, nan=0.0),
            FeatureType.eda: np.nan_to_num(feature_eda, nan=0.0),
            FeatureType.temperature: np.nan_to_num(feature_temp, nan=0.0),
            FeatureType.acc_3axis: np.nan_to_num(feature_acc_3axis, nan=0.0),
            # Giữ nguyên NaN thật ở `hr_robust` để HistGradientBoosting xử lý Missing-Aware tự nhiên
            FeatureType.hr_robust: np.where(np.isinf(feature_hr_robust), np.nan, feature_hr_robust),
        }
        return labels, feature_dictionary
