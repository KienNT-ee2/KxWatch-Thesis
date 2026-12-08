import numpy as np

from source.analysis.performance.raw_performance import RawPerformance
from source.analysis.setup.sleep_label import SleepWakeLabel, ThreeClassLabel


class SleepLabeler:

    @staticmethod
    def label_sleep_wake(raw_sleep_wake):
        arr = np.asarray(raw_sleep_wake).ravel()
        return np.where(arr > 0, SleepWakeLabel.sleep.value, SleepWakeLabel.wake.value)

    @staticmethod
    def label_three_class(raw_sleep_wake):
        arr = np.asarray(raw_sleep_wake).ravel()
        result = np.full(arr.shape, ThreeClassLabel.nrem.value, dtype=int)
        result[arr == 0] = ThreeClassLabel.wake.value
        result[arr == 5] = ThreeClassLabel.rem.value
        return result

    @staticmethod
    def label_one_vs_rest(sleep_wake_labels, positive_class):
        arr = np.asarray(sleep_wake_labels).ravel()
        return np.where(arr == positive_class, 1, 0)

    @staticmethod
    def convert_three_class_to_two(raw_performance: RawPerformance) -> RawPerformance:
        true_labels = SleepLabeler.label_sleep_wake(raw_performance.true_labels)
        probs = np.array(raw_performance.class_probabilities, dtype=float, copy=True)
        probs[:, 1] = probs[:, 1] + probs[:, 2]
        probs = probs[:, :-1]
        return RawPerformance(true_labels=true_labels, class_probabilities=probs)
