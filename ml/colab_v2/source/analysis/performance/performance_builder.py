import numpy as np
from sklearn.metrics import accuracy_score, auc, cohen_kappa_score, precision_score, recall_score, roc_curve

from source.analysis.performance.epoch_performance import SleepWakePerformance
from source.analysis.setup.sleep_label import SleepWakeLabel, ThreeClassLabel
from source.analysis.setup.sleep_labeler import SleepLabeler


class PerformanceBuilder:

    @staticmethod
    def build_with_sleep_threshold(raw_performance, sleep_threshold):
        if np.shape(raw_performance.class_probabilities)[1] > 2:
            raw_performance = SleepLabeler.convert_three_class_to_two(raw_performance)

        false_positive_rates, true_positive_rates, _ = roc_curve(
            raw_performance.true_labels,
            raw_performance.class_probabilities[:, SleepWakeLabel.sleep.value],
            pos_label=SleepWakeLabel.sleep.value,
            drop_intermediate=False,
        )
        auc_value = float(auc(false_positive_rates, true_positive_rates))

        predicted_labels = PerformanceBuilder.apply_threshold_sleep_wake(raw_performance, sleep_threshold)

        kappa = float(cohen_kappa_score(raw_performance.true_labels, predicted_labels))
        accuracy = float(accuracy_score(raw_performance.true_labels, predicted_labels))
        wake_correct = float(
            recall_score(
                raw_performance.true_labels,
                predicted_labels,
                pos_label=SleepWakeLabel.wake.value,
                zero_division=0,
            )
        )
        sleep_correct = float(
            recall_score(
                raw_performance.true_labels,
                predicted_labels,
                pos_label=SleepWakeLabel.sleep.value,
                zero_division=0,
            )
        )
        sleep_predictive_value = float(
            precision_score(
                raw_performance.true_labels,
                predicted_labels,
                pos_label=SleepWakeLabel.sleep.value,
                zero_division=0,
            )
        )
        wake_predictive_value = float(
            precision_score(
                raw_performance.true_labels,
                predicted_labels,
                pos_label=SleepWakeLabel.wake.value,
                zero_division=0,
            )
        )

        return SleepWakePerformance(
            accuracy=accuracy,
            wake_correct=wake_correct,
            sleep_correct=sleep_correct,
            kappa=kappa,
            auc=auc_value,
            sleep_predictive_value=sleep_predictive_value,
            wake_predictive_value=wake_predictive_value,
        )

    @staticmethod
    def get_sleep_threshold_for_tpr(raw_performance, true_positive_threshold):
        _, true_positive_rates, thresholds = roc_curve(
            raw_performance.true_labels,
            raw_performance.class_probabilities[:, SleepWakeLabel.sleep.value],
            pos_label=SleepWakeLabel.sleep.value,
            drop_intermediate=False,
        )
        return float(np.interp(true_positive_threshold, true_positive_rates, thresholds))

    @staticmethod
    def build_with_true_positive_rate_threshold(raw_performance, true_positive_threshold):
        sleep_threshold = PerformanceBuilder.get_sleep_threshold_for_tpr(raw_performance, true_positive_threshold)
        return PerformanceBuilder.build_with_sleep_threshold(raw_performance, sleep_threshold)

    @staticmethod
    def apply_threshold_sleep_wake(raw_performance, sleep_threshold):
        probs = np.asarray(raw_performance.class_probabilities)
        return np.where(probs[:, 1] >= sleep_threshold, SleepWakeLabel.sleep.value, SleepWakeLabel.wake.value)

    @staticmethod
    def apply_threshold_three_class(raw_performance, wake_threshold, rem_threshold):
        probs = np.asarray(raw_performance.class_probabilities)
        predicted = np.full(probs.shape[0], ThreeClassLabel.nrem.value, dtype=int)
        is_wake = probs[:, 0] >= wake_threshold
        is_rem = (~is_wake) & (probs[:, 2] >= rem_threshold)
        predicted[is_wake] = ThreeClassLabel.wake.value
        predicted[is_rem] = ThreeClassLabel.rem.value
        return predicted
