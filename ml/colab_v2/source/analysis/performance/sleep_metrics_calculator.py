import numpy as np

from source.analysis.performance.sleep_metrics import SleepMetrics
from source.constants import Constants


class SleepMetricsCalculator(object):

    @staticmethod
    def _to_1d_array(labels):
        return np.asarray(labels).ravel()

    @staticmethod
    def _epochs_to_minutes(epoch_count):
        return float(epoch_count) * Constants.EPOCH_DURATION_IN_SECONDS / Constants.SECONDS_PER_MINUTE

    @staticmethod
    def get_tib(labels):
        """Time in Bed (phút) tính trên chuỗi epoch hợp lệ của 1 đêm."""
        arr = SleepMetricsCalculator._to_1d_array(labels)
        return SleepMetricsCalculator._epochs_to_minutes(arr.size)

    @staticmethod
    def get_tst(labels):
        """Total Sleep Time (phút): tổng thời lượng các epoch có nhãn > 0."""
        arr = SleepMetricsCalculator._to_1d_array(labels)
        sleep_epochs = int(np.count_nonzero(arr > 0))
        return SleepMetricsCalculator._epochs_to_minutes(sleep_epochs)

    @staticmethod
    def get_wake_after_sleep_onset(labels, strict_aasm=True):
        """
        Wake After Sleep Onset (phút).
        - strict_aasm=True (chuẩn AASM chặt chẽ): chỉ đếm các epoch Wake (== 0)
          nằm giữa epoch ngủ đầu tiên (first_sleep_idx) và epoch ngủ cuối cùng
          (last_sleep_idx), không tính giai đoạn đã tỉnh hẳn cuối sáng (Final Wake).
        - strict_aasm=False (kiểu repo gốc): đếm mọi epoch Wake sau first_sleep_idx
          cho đến hết bản ghi.
        """
        arr = SleepMetricsCalculator._to_1d_array(labels)
        sleep_indices = np.flatnonzero(arr > 0)

        if sleep_indices.size == 0:
            if strict_aasm:
                return 0.0
            return SleepMetricsCalculator._epochs_to_minutes(arr.size)

        first_sleep_idx = int(sleep_indices[0])
        if strict_aasm:
            last_sleep_idx = int(sleep_indices[-1])
            sleep_period = arr[first_sleep_idx:last_sleep_idx + 1]
            waso_epochs = int(np.count_nonzero(sleep_period == 0))
        else:
            after_onset = arr[first_sleep_idx + 1:]
            waso_epochs = int(np.count_nonzero(after_onset == 0))

        return SleepMetricsCalculator._epochs_to_minutes(waso_epochs)

    @staticmethod
    def get_final_wake_time(labels):
        """Wake After Final Awakening (phút): thời gian thức sau epoch ngủ cuối cùng."""
        arr = SleepMetricsCalculator._to_1d_array(labels)
        sleep_indices = np.flatnonzero(arr > 0)
        if sleep_indices.size == 0:
            return 0.0
        last_sleep_idx = int(sleep_indices[-1])
        return SleepMetricsCalculator._epochs_to_minutes(arr.size - 1 - last_sleep_idx)

    @staticmethod
    def get_sleep_efficiency(labels, as_percent=False):
        """
        Sleep Efficiency = TST / TIB.
        - as_percent=False: trả về tỉ lệ trong [0, 1] (tương thích ngược).
        - as_percent=True: trả về phần trăm trong [0, 100].
        """
        arr = SleepMetricsCalculator._to_1d_array(labels)
        if arr.size == 0:
            return 0.0
        tst = SleepMetricsCalculator.get_tst(arr)
        tib = SleepMetricsCalculator.get_tib(arr)
        sleep_efficiency = tst / tib
        return sleep_efficiency * 100.0 if as_percent else sleep_efficiency

    @staticmethod
    def get_sleep_onset_latency(labels):
        """Sleep Onset Latency (phút): thời gian từ đầu bản ghi đến epoch ngủ đầu tiên."""
        arr = SleepMetricsCalculator._to_1d_array(labels)
        sleep_indices = np.flatnonzero(arr > 0)
        if sleep_indices.size > 0:
            return SleepMetricsCalculator._epochs_to_minutes(int(sleep_indices[0]))
        return SleepMetricsCalculator._epochs_to_minutes(arr.size)

    @staticmethod
    def get_time_in_rem(labels):
        arr = SleepMetricsCalculator._to_1d_array(labels)
        rem_epochs = int(np.count_nonzero(arr == 2))
        return SleepMetricsCalculator._epochs_to_minutes(rem_epochs)

    @staticmethod
    def get_time_in_nrem(labels):
        arr = SleepMetricsCalculator._to_1d_array(labels)
        nrem_epochs = int(np.count_nonzero(arr == 1))
        return SleepMetricsCalculator._epochs_to_minutes(nrem_epochs)

    @staticmethod
    def calculate_all(labels, strict_aasm=True) -> SleepMetrics:
        """Tính trọn bộ chỉ số giấc ngủ (TIB, TST, SOL, WASO, SE, Final Wake, REM, NREM)."""
        arr = SleepMetricsCalculator._to_1d_array(labels)
        return SleepMetrics(
            tst=SleepMetricsCalculator.get_tst(arr),
            tib=SleepMetricsCalculator.get_tib(arr),
            sol=SleepMetricsCalculator.get_sleep_onset_latency(arr),
            waso=SleepMetricsCalculator.get_wake_after_sleep_onset(arr, strict_aasm=strict_aasm),
            sleep_efficiency=SleepMetricsCalculator.get_sleep_efficiency(arr, as_percent=False),
            time_in_rem=SleepMetricsCalculator.get_time_in_rem(arr),
            time_in_nrem=SleepMetricsCalculator.get_time_in_nrem(arr),
            final_wake_time=SleepMetricsCalculator.get_final_wake_time(arr),
        )

