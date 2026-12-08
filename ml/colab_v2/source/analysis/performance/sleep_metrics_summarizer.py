import numpy as np

from source.analysis.performance.performance_builder import PerformanceBuilder
from source.analysis.performance.raw_performance import RawPerformance
from source.analysis.performance.sleep_metrics_calculator import SleepMetricsCalculator
from source.analysis.setup.sleep_labeler import SleepLabeler
from source.constants import Constants


class MetricErrorStats(object):
    def __init__(self, metric_name, unit, actual_mean, actual_sd, predicted_mean, predicted_sd,
                 bias, bias_sd, mae, rmse):
        self.metric_name = metric_name
        self.unit = unit
        self.actual_mean = actual_mean
        self.actual_sd = actual_sd
        self.predicted_mean = predicted_mean
        self.predicted_sd = predicted_sd
        self.bias = bias
        self.bias_sd = bias_sd
        self.mae = mae
        self.rmse = rmse


class SleepMetricsThresholdSummary(object):
    def __init__(self, threshold_mode, threshold_value, threshold_label, subject_count,
                 tib: MetricErrorStats, tst: MetricErrorStats, waso: MetricErrorStats, se: MetricErrorStats):
        self.threshold_mode = threshold_mode
        self.threshold_value = threshold_value
        self.threshold_label = threshold_label
        self.subject_count = subject_count
        self.tib = tib
        self.tst = tst
        self.waso = waso
        self.se = se

    def as_list(self):
        return [self.tib, self.tst, self.waso, self.se]


class SleepMetricsSummarizer(object):
    DEFAULT_TARGET_TPRS = [0.8, 0.9, 0.93, 0.95]

    @staticmethod
    def _ensure_two_class(raw_performance: RawPerformance) -> RawPerformance:
        if np.shape(raw_performance.class_probabilities)[1] > 2:
            copied = RawPerformance(
                true_labels=np.array(raw_performance.true_labels, copy=True),
                class_probabilities=np.array(raw_performance.class_probabilities, copy=True),
            )
            return SleepLabeler.convert_three_class_to_two(copied)
        return raw_performance

    @staticmethod
    def _compute_error_stats(metric_name, unit, actual_values, predicted_values) -> MetricErrorStats:
        actual = np.asarray(actual_values, dtype=float)
        predicted = np.asarray(predicted_values, dtype=float)

        if actual.size == 0:
            return MetricErrorStats(
                metric_name=metric_name,
                unit=unit,
                actual_mean=0.0,
                actual_sd=0.0,
                predicted_mean=0.0,
                predicted_sd=0.0,
                bias=0.0,
                bias_sd=0.0,
                mae=0.0,
                rmse=0.0,
            )

        ddof = 1 if actual.size > 1 else 0
        diff = predicted - actual

        return MetricErrorStats(
            metric_name=metric_name,
            unit=unit,
            actual_mean=float(np.mean(actual)),
            actual_sd=float(np.std(actual, ddof=ddof)),
            predicted_mean=float(np.mean(predicted)),
            predicted_sd=float(np.std(predicted, ddof=ddof)),
            bias=float(np.mean(diff)),
            bias_sd=float(np.std(diff, ddof=ddof)),
            mae=float(np.mean(np.abs(diff))),
            rmse=float(np.sqrt(np.mean(diff ** 2))),
        )

    @staticmethod
    def summarize_predictions(actual_metrics_list, predicted_metrics_list,
                              threshold_mode, threshold_value, threshold_label) -> SleepMetricsThresholdSummary:
        subject_count = len(actual_metrics_list)

        tib_stats = SleepMetricsSummarizer._compute_error_stats(
            metric_name='TIB',
            unit='min',
            actual_values=[m.tib for m in actual_metrics_list],
            predicted_values=[m.tib for m in predicted_metrics_list],
        )
        tst_stats = SleepMetricsSummarizer._compute_error_stats(
            metric_name='TST',
            unit='min',
            actual_values=[m.tst for m in actual_metrics_list],
            predicted_values=[m.tst for m in predicted_metrics_list],
        )
        waso_stats = SleepMetricsSummarizer._compute_error_stats(
            metric_name='WASO',
            unit='min',
            actual_values=[m.waso for m in actual_metrics_list],
            predicted_values=[m.waso for m in predicted_metrics_list],
        )
        se_stats = SleepMetricsSummarizer._compute_error_stats(
            metric_name='SE',
            unit='%',
            actual_values=[m.sleep_efficiency_percent for m in actual_metrics_list],
            predicted_values=[m.sleep_efficiency_percent for m in predicted_metrics_list],
        )

        return SleepMetricsThresholdSummary(
            threshold_mode=threshold_mode,
            threshold_value=threshold_value,
            threshold_label=threshold_label,
            subject_count=subject_count,
            tib=tib_stats,
            tst=tst_stats,
            waso=waso_stats,
            se=se_stats,
        )

    @staticmethod
    def summarize_for_fixed_threshold(raw_performances: [RawPerformance], sleep_threshold=None,
                                      strict_aasm=True) -> SleepMetricsThresholdSummary:
        if sleep_threshold is None:
            sleep_threshold = round(1.0 - Constants.WAKE_THRESHOLD, 6)

        actual_metrics_list = []
        predicted_metrics_list = []

        for raw_performance in raw_performances:
            rp = SleepMetricsSummarizer._ensure_two_class(raw_performance)
            predicted_labels = PerformanceBuilder.apply_threshold_sleep_wake(rp, sleep_threshold)
            actual_metrics_list.append(
                SleepMetricsCalculator.calculate_all(rp.true_labels, strict_aasm=strict_aasm)
            )
            predicted_metrics_list.append(
                SleepMetricsCalculator.calculate_all(predicted_labels, strict_aasm=strict_aasm)
            )

        return SleepMetricsSummarizer.summarize_predictions(
            actual_metrics_list=actual_metrics_list,
            predicted_metrics_list=predicted_metrics_list,
            threshold_mode='fixed',
            threshold_value=sleep_threshold,
            threshold_label=f'Fixed ({sleep_threshold:g})',
        )

    @staticmethod
    def summarize_for_target_tpr(raw_performances: [RawPerformance], target_tpr,
                                 strict_aasm=True) -> SleepMetricsThresholdSummary:
        actual_metrics_list = []
        predicted_metrics_list = []

        for raw_performance in raw_performances:
            rp = SleepMetricsSummarizer._ensure_two_class(raw_performance)
            sleep_threshold = PerformanceBuilder.get_sleep_threshold_for_tpr(rp, target_tpr)
            predicted_labels = PerformanceBuilder.apply_threshold_sleep_wake(rp, sleep_threshold)
            actual_metrics_list.append(
                SleepMetricsCalculator.calculate_all(rp.true_labels, strict_aasm=strict_aasm)
            )
            predicted_metrics_list.append(
                SleepMetricsCalculator.calculate_all(predicted_labels, strict_aasm=strict_aasm)
            )

        return SleepMetricsSummarizer.summarize_predictions(
            actual_metrics_list=actual_metrics_list,
            predicted_metrics_list=predicted_metrics_list,
            threshold_mode='target_tpr',
            threshold_value=target_tpr,
            threshold_label=f'TPR = {target_tpr:g}',
        )

    @staticmethod
    def summarize_all_thresholds(raw_performances: [RawPerformance],
                                 fixed_sleep_threshold=None,
                                 target_tprs=None,
                                 include_fixed=True,
                                 include_target_tprs=True,
                                 strict_aasm=True) -> [SleepMetricsThresholdSummary]:
        summaries = []

        if include_fixed:
            summaries.append(
                SleepMetricsSummarizer.summarize_for_fixed_threshold(
                    raw_performances,
                    sleep_threshold=fixed_sleep_threshold,
                    strict_aasm=strict_aasm,
                )
            )

        if include_target_tprs:
            tpr_list = SleepMetricsSummarizer.DEFAULT_TARGET_TPRS if target_tprs is None else target_tprs
            for target_tpr in tpr_list:
                summaries.append(
                    SleepMetricsSummarizer.summarize_for_target_tpr(
                        raw_performances,
                        target_tpr=target_tpr,
                        strict_aasm=strict_aasm,
                    )
                )

        return summaries

    @staticmethod
    def summarize_ground_truth(label_sequences, strict_aasm=True) -> SleepMetricsThresholdSummary:
        """Tính tổng hợp Mean ± SD cho dữ liệu chuẩn PSG (Actual) trên nhiều đêm."""
        actual_metrics_list = [
            SleepMetricsCalculator.calculate_all(labels, strict_aasm=strict_aasm)
            for labels in label_sequences
        ]
        return SleepMetricsSummarizer.summarize_predictions(
            actual_metrics_list=actual_metrics_list,
            predicted_metrics_list=actual_metrics_list,
            threshold_mode='ground_truth',
            threshold_value=0.0,
            threshold_label='PSG Ground Truth',
        )
