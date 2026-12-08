import tempfile
from pathlib import Path
from unittest import TestCase, mock

import numpy as np
from PIL import Image
from sklearn.pipeline import Pipeline

from source import utils
from source.analysis.classification.classifier_input_builder import ClassifierInputBuilder
from source.analysis.classification.classifier_service import ClassifierService
from source.analysis.classification.classifier_summary import ClassifierSummary
from source.analysis.classification.classifier_summary_builder import (
    SleepWakeClassifierSummaryBuilder,
    ThreeClassClassifierSummaryBuilder,
)
from source.analysis.classification.parameter_search import ParameterSearch
from source.analysis.figures.curve_plot_builder import CurvePlotBuilder
from source.analysis.figures.performance_plot_builder import PerformancePlotBuilder
from source.analysis.performance.raw_performance import RawPerformance
from source.analysis.performance.sleep_metrics_summarizer import SleepMetricsSummarizer
from source.analysis.setup.feature_set_service import FeatureSetService
from source.analysis.setup.feature_type import FeatureType
from source.analysis.setup.subject import Subject
from source.analysis.setup.train_test_splitter import TrainTestSplitter
from source.analysis.tables.table_builder import TableBuilder
from source.constants import Constants


def _make_synthetic_subjects(n_subjects: int = 6, epochs_per_subject: int = 80, seed: int = 123) -> dict[str, Subject]:
    rng = np.random.default_rng(seed)
    subjects = {}
    for s in range(n_subjects):
        sid = f'subj_{s:02d}'
        # Đủ cả 3 lớp Wake (0), NREM (2), REM (5) với tỉ lệ 20% / 60% / 20%
        n_w = max(4, epochs_per_subject // 5)
        n_r = max(4, epochs_per_subject // 5)
        n_nrem = epochs_per_subject - n_w - n_r
        labels = np.array([0] * n_w + [2] * n_nrem + [5] * n_r, dtype=float).reshape(-1, 1)
        is_wake = (labels[:, 0] == 0).astype(float)
        is_rem = (labels[:, 0] == 5).astype(float)

        count = (is_wake * 80.0 + rng.normal(10.0, 5.0, epochs_per_subject)).clip(0).reshape(-1, 1)
        hr = (is_wake * 1.2 + is_rem * 0.7 + rng.normal(0.5, 0.2, epochs_per_subject)).reshape(-1, 1)
        cosine = np.cos(np.linspace(0, np.pi, epochs_per_subject)).reshape(-1, 1)
        time_feat = np.linspace(0, 6.0, epochs_per_subject).reshape(-1, 1)

        subjects[sid] = Subject(
            subject_id=sid,
            labeled_sleep=labels,
            feature_dictionary={
                FeatureType.count: count,
                FeatureType.heart_rate: hr,
                FeatureType.cosine: cosine,
                FeatureType.time: time_feat,
            },
        )
    return subjects


class TestV2ModernPipeline(TestCase):

    def test_get_classifiers_includes_five_models_and_scaler_pipelines(self):
        classifiers = utils.get_classifiers(include_hgb=True, use_pipeline=True)
        names = [c.name for c in classifiers]
        self.assertEqual(
            names,
            ['Random Forest', 'Logistic Regression', 'k-Nearest Neighbors', 'Neural Net', 'HistGradientBoosting'],
        )
        by_name = {c.name: c.classifier for c in classifiers}
        self.assertIsInstance(by_name['Logistic Regression'], Pipeline)
        self.assertIsInstance(by_name['k-Nearest Neighbors'], Pipeline)
        self.assertIsInstance(by_name['Neural Net'], Pipeline)

    def test_logistic_regression_grid_switches_for_sklearn_1_8(self):
        clf = utils.get_classifiers(include_hgb=False, use_pipeline=True)[1]
        with mock.patch('source.utils.is_sklearn_1_8_or_newer', return_value=True):
            grid_18 = ParameterSearch.get_parameter_grid('Logistic Regression', clf.classifier, 500, 3)
            self.assertIn('clf__l1_ratio', grid_18)
            self.assertNotIn('clf__penalty', grid_18)
        with mock.patch('source.utils.is_sklearn_1_8_or_newer', return_value=False):
            grid_16 = ParameterSearch.get_parameter_grid('Logistic Regression', clf.classifier, 500, 3)
            self.assertIn('clf__penalty', grid_16)
            self.assertNotIn('clf__l1_ratio', grid_16)

    def test_train_test_splitter_reproducible_and_non_mutating(self):
        original = ['s1', 's2', 's3', 's4', 's5', 's6', 's7', 's8']
        snapshot = original.copy()

        splits_a = TrainTestSplitter.by_fraction(original, test_fraction=0.25, number_of_splits=5, random_state=7)
        splits_b = TrainTestSplitter.by_fraction(original, test_fraction=0.25, number_of_splits=5, random_state=7)

        self.assertEqual(original, snapshot)
        for a, b in zip(splits_a, splits_b):
            self.assertEqual(a.training_set, b.training_set)
            self.assertEqual(a.testing_set, b.testing_set)
            self.assertEqual(len(set(a.training_set) & set(a.testing_set)), 0)

        kfolds = TrainTestSplitter.k_fold(original, n_splits=4, random_state=7)
        self.assertEqual(len(kfolds), 4)
        covered_tests = [sid for split in kfolds for sid in split.testing_set]
        self.assertEqual(sorted(covered_tests), sorted(original))

    def test_input_builder_returns_subject_groups_for_group_cv(self):
        subjects = _make_synthetic_subjects(n_subjects=4, epochs_per_subject=30)
        x, y, groups = ClassifierInputBuilder.get_sleep_wake_inputs_with_groups(
            list(subjects.keys()), subjects, [FeatureType.count, FeatureType.heart_rate]
        )
        self.assertEqual(x.shape, (120, 2))
        self.assertEqual(y.shape, (120,))
        self.assertEqual(groups.shape, (120,))
        self.assertEqual(len(np.unique(groups)), 4)

    def test_all_five_classifiers_train_and_predict_sw_and_three_class_without_mutation(self):
        subjects = _make_synthetic_subjects(n_subjects=5, epochs_per_subject=60)
        feature_sets = [[FeatureType.count, FeatureType.heart_rate, FeatureType.cosine]]

        orig_workers = Constants.NUM_WORKERS
        orig_verbose = Constants.VERBOSE
        Constants.NUM_WORKERS = 1
        Constants.VERBOSE = False
        try:
            classifiers = utils.get_classifiers(include_hgb=True, use_pipeline=True)
            for ac in classifiers:
                # 2-class K-Fold
                summary_sw = SleepWakeClassifierSummaryBuilder.build_k_fold(
                    ac, feature_sets, subject_dictionary=subjects, n_splits=3
                )
                raw_list = summary_sw.performance_dictionary[tuple(feature_sets[0])]
                self.assertEqual(len(raw_list), 3)
                self.assertEqual(raw_list[0].class_probabilities.shape[1], 2)
                # Estimator gốc không bị fit/mutate tại chỗ
                self.assertFalse(hasattr(ac.classifier, 'classes_'))

                # 3-class K-Fold
                summary_3c = ThreeClassClassifierSummaryBuilder.build_k_fold(
                    ac, feature_sets, subject_dictionary=subjects, n_splits=3
                )
                raw_3c = summary_3c.performance_dictionary[tuple(feature_sets[0])]
                self.assertEqual(len(raw_3c), 3)
                self.assertEqual(raw_3c[0].class_probabilities.shape[1], 3)
        finally:
            Constants.NUM_WORKERS = orig_workers
            Constants.VERBOSE = orig_verbose

    def test_plotting_five_model_grid_and_cross_platform_histograms(self):
        classifiers = utils.get_classifiers(include_hgb=True, use_pipeline=True)
        feature_set = (FeatureType.count, FeatureType.heart_rate, FeatureType.cosine)

        raw_perfs = [
            RawPerformance(
                true_labels=np.array([0, 0, 1, 1, 1, 0, 1, 1, 1, 1]),
                class_probabilities=np.array([
                    [0.85, 0.15],
                    [0.70, 0.30],
                    [0.20, 0.80],
                    [0.10, 0.90],
                    [0.15, 0.85],
                    [0.65, 0.35],
                    [0.25, 0.75],
                    [0.10, 0.90],
                    [0.05, 0.95],
                    [0.12, 0.88],
                ]),
            )
            for _ in range(3)
        ]

        with tempfile.TemporaryDirectory() as tmpdir:
            tmp_path = Path(tmpdir)
            orig_fig_path = Constants.FIGURE_FILE_PATH
            orig_tbl_path = Constants.TABLE_FILE_PATH
            orig_verbose = Constants.VERBOSE
            Constants.FIGURE_FILE_PATH = tmp_path / 'figures'
            Constants.TABLE_FILE_PATH = tmp_path / 'tables'
            Constants.VERBOSE = False
            try:
                summaries = []
                for ac in classifiers:
                    cs = ClassifierSummary(ac, {feature_set: raw_perfs})
                    summaries.append(cs)
                    CurvePlotBuilder.make_roc_sw(cs)
                    CurvePlotBuilder.make_pr_sw(cs)
                    TableBuilder.print_table_sw(cs)
                    TableBuilder.print_table_sleep_metrics(cs)

                # Kiểm tra ghép lưới 5 mô hình (3 cột x 2 hàng) không cắt mất mô hình thứ 5
                grid_path = CurvePlotBuilder.combine_plots_as_grid(classifiers, len(raw_perfs), '_sw_roc')
                self.assertTrue(grid_path.is_file())
                with Image.open(grid_path) as grid_img:
                    # 3 cột x 2 hàng => chiều rộng > chiều cao rõ rệt
                    self.assertGreater(grid_img.size[0], grid_img.size[1])

                # Kiểm tra histogram ngưỡng với fallback font đa nền tảng
                PerformancePlotBuilder.make_histogram_with_thresholds(summaries[0])
                PerformancePlotBuilder.make_single_threshold_histograms(summaries[0])
                self.assertTrue((Constants.FIGURE_FILE_PATH / 'figure_threshold_histogram.png').is_file())

                # Kiểm tra bảng gộp sleep metrics
                csv_path, tex_path = TableBuilder.print_table_sleep_metrics_combined(summaries)
                self.assertTrue(csv_path.is_file())
                self.assertTrue(tex_path.is_file())
                self.assertIsNotNone(FeatureSetService.get_label([FeatureType.hrv, FeatureType.eda]))
            finally:
                Constants.FIGURE_FILE_PATH = orig_fig_path
                Constants.TABLE_FILE_PATH = orig_tbl_path
                Constants.VERBOSE = orig_verbose
