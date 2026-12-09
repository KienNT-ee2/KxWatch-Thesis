import tempfile
from pathlib import Path
from unittest import TestCase

import numpy as np
import pandas as pd

from source import utils
from source.analysis.classification.classifier_summary_builder import (
    SleepWakeClassifierSummaryBuilder,
    ThreeClassClassifierSummaryBuilder,
)
from source.analysis.performance.sleep_metrics_summarizer import SleepMetricsSummarizer
from source.analysis.setup.feature_set_service import FeatureSetService
from source.analysis.setup.feature_type import FeatureType
from source.constants import Constants
from source.dreamt.dreamt_data_service import DreamtDataService
from source.dreamt.dreamt_feature_extractor import DreamtFeatureExtractor
from source.dreamt.dreamt_loader import DreamtLoader
from source.dreamt.dreamt_subject_builder import DreamtSubjectBuilder


def _write_synthetic_dreamt_csv(csv_path: Path, n_valid_epochs: int = 30, raw_e4_units: bool = True, seed: int = 0):
    """Tạo file CSV mô phỏng đúng cấu trúc `data_64Hz/Sxxx_whole_df.csv` của bộ DREAMT."""
    rng = np.random.default_rng(seed)
    fs = 64
    prep_epochs = 2  # 2 epoch chuẩn bị 'P' đầu bản ghi để kiểm tra bộ lọc bỏ 'P'
    total_epochs = prep_epochs + n_valid_epochs
    total_sec = total_epochs * 30
    n_samples = total_sec * fs

    timestamps = np.arange(n_samples, dtype=float) / fs

    # Xây chuỗi nhãn 30s: P, P, W..., N2..., R..., W...
    stage_per_epoch = ['P'] * prep_epochs
    n_w = max(4, n_valid_epochs // 5)
    n_r = max(4, n_valid_epochs // 5)
    n_n2 = n_valid_epochs - n_w - n_r
    stage_per_epoch.extend(['W'] * (n_w // 2))
    stage_per_epoch.extend(['N2'] * n_n2)
    stage_per_epoch.extend(['R'] * n_r)
    stage_per_epoch.extend(['W'] * (n_w - n_w // 2))

    stages = np.repeat(stage_per_epoch, 30 * fs)
    is_wake = (stages == 'W').astype(float)
    is_rem = (stages == 'R').astype(float)

    # Gia tốc 3 trục: Empatica E4 gốc là 1/64 g (trọng lực ~64 trên trục Z)
    scale = 64.0 if raw_e4_units else 1.0
    motion_wave = (0.25 * is_wake + 0.02) * np.sin(2 * np.pi * 5.0 * timestamps)
    acc_x = (rng.normal(0.0, 0.02, n_samples) + motion_wave) * scale
    acc_y = rng.normal(0.0, 0.02, n_samples) * scale
    acc_z = (1.0 + motion_wave + rng.normal(0.0, 0.01, n_samples)) * scale

    hr = 60.0 + 14.0 * is_wake + 6.0 * is_rem + rng.normal(0.0, 1.5, n_samples)
    ibi = np.clip(60.0 / hr, 0.4, 1.5)
    bvp = np.sin(2 * np.pi * 1.1 * timestamps)
    eda = 0.5 + 0.4 * is_wake + rng.normal(0.0, 0.05, n_samples)
    temp = 33.5 - 0.5 * (timestamps / max(1.0, total_sec)) + rng.normal(0.0, 0.02, n_samples)

    df = pd.DataFrame({
        'TIMESTAMP': timestamps,
        'BVP': bvp,
        'ACC_X': acc_x,
        'ACC_Y': acc_y,
        'ACC_Z': acc_z,
        'EDA': eda,
        'TEMP': temp,
        'HR': hr,
        'IBI': ibi,
        'Sleep_Stage': stages,
    })
    df.to_csv(csv_path, index=False)


class TestV2DreamtPipeline(TestCase):

    def test_kxwatch_dreamt_feature_sets_and_eda_toggle(self):
        kxwatch_set = [
            FeatureType.count,
            FeatureType.heart_rate,
            FeatureType.cosine,
            FeatureType.hrv,
            FeatureType.temperature,
        ]
        all_sets = utils.get_dreamt_feature_sets(include_multimodal=True, include_eda=True)
        self.assertEqual(len(all_sets), 7)
        self.assertIn(kxwatch_set, all_sets)
        self.assertTrue(any(FeatureType.eda in fs for fs in all_sets))

        no_eda_sets = utils.get_dreamt_feature_sets(include_multimodal=True, include_eda=False)
        self.assertEqual(len(no_eda_sets), 6)
        self.assertIn(kxwatch_set, no_eda_sets)
        self.assertFalse(any(FeatureType.eda in fs for fs in no_eda_sets))

        self.assertIn('KxWatch', FeatureSetService.get_label(kxwatch_set))
        self.assertEqual(FeatureSetService.get_color(kxwatch_set), '#ff6f00')

    def test_acc_unit_auto_normalization(self):
        n = 100
        # Trường hợp 1: Empatica E4 raw (1/64 g -> vector magnitude ~64)
        ax, ay, az = DreamtFeatureExtractor.normalize_acc_to_g(
            np.zeros(n), np.zeros(n), np.full(n, 64.0)
        )
        self.assertAlmostEqual(float(np.median(az)), 1.0, places=3)

        # Trường hợp 2: Đã quy đổi sẵn sang g (~1.0)
        ax2, ay2, az2 = DreamtFeatureExtractor.normalize_acc_to_g(
            np.zeros(n), np.zeros(n), np.full(n, 1.0)
        )
        self.assertAlmostEqual(float(np.median(az2)), 1.0, places=3)

    def test_dreamt_end_to_end_extraction_caching_and_classification(self):
        orig_workers = Constants.NUM_WORKERS
        orig_verbose = Constants.VERBOSE
        Constants.NUM_WORKERS = 1
        Constants.VERBOSE = False

        try:
            with tempfile.TemporaryDirectory() as tmpdir:
                root = Path(tmpdir)
                data_64 = root / 'data_64Hz'
                cache_dir = root / 'cache'
                data_64.mkdir(parents=True)

                # Tạo 4 đối tượng DREAMT giả lập
                for idx in range(4):
                    _write_synthetic_dreamt_csv(
                        data_64 / f'S00{idx + 2}_whole_df.csv',
                        n_valid_epochs=25,
                        raw_e4_units=(idx % 2 == 0),
                        seed=10 + idx,
                    )

                # 1. Nạp & trích xuất đặc trưng lần đầu + tự động cache .npz
                subjects = DreamtDataService.get_subject_dictionary(
                    data_dir=root, cache_dir=cache_dir, use_cache=True, save_to_cache=True
                )
                self.assertEqual(len(subjects), 4)
                first_subj = subjects['S002']
                # Đã lọc bỏ 2 epoch chuẩn bị 'P' -> còn đúng 25 epoch hợp lệ
                self.assertEqual(first_subj.labeled_sleep.shape, (25, 1))
                for ftype in (
                    FeatureType.count,
                    FeatureType.heart_rate,
                    FeatureType.cosine,
                    FeatureType.time,
                    FeatureType.hrv,
                    FeatureType.eda,
                    FeatureType.temperature,
                ):
                    self.assertIn(ftype, first_subj.feature_dictionary)
                    self.assertEqual(first_subj.feature_dictionary[ftype].shape[0], 25)
                    self.assertTrue(np.all(np.isfinite(first_subj.feature_dictionary[ftype])))

                # 2. Kiểm tra nạp lại chỉ từ thư mục cache .npz (không cần file CSV)
                empty_data_dir = root / 'empty_data'
                empty_data_dir.mkdir()
                cached_subjects = DreamtDataService.get_subject_dictionary(
                    data_dir=empty_data_dir, cache_dir=cache_dir
                )
                self.assertEqual(set(cached_subjects.keys()), set(subjects.keys()))
                np.testing.assert_allclose(
                    cached_subjects['S002'].feature_dictionary[FeatureType.hrv],
                    first_subj.feature_dictionary[FeatureType.hrv],
                )

                # 3. Huấn luyện K-Fold 2 lớp & 3 lớp với đặc trưng đa cảm biến (HistGradientBoosting)
                hgb = utils.get_classifiers(include_hgb=True)[-1]
                multimodal_sets = [
                    [FeatureType.count, FeatureType.heart_rate, FeatureType.cosine],
                    [
                        FeatureType.count,
                        FeatureType.heart_rate,
                        FeatureType.cosine,
                        FeatureType.hrv,
                        FeatureType.eda,
                        FeatureType.temperature,
                    ],
                ]
                sw_summary = SleepWakeClassifierSummaryBuilder.build_k_fold(
                    hgb, multimodal_sets, subject_dictionary=subjects, n_splits=2
                )
                self.assertEqual(len(sw_summary.performance_dictionary), 2)

                three_summary = ThreeClassClassifierSummaryBuilder.build_k_fold(
                    hgb, [multimodal_sets[1]], subject_dictionary=subjects, n_splits=2
                )
                self.assertEqual(three_summary.performance_dictionary[tuple(multimodal_sets[1])][0].class_probabilities.shape[1], 3)

                # 4. Kiểm thử chéo (train trên 2 người, test từng đêm trên 2 người còn lại + tính AASM sleep metrics)
                train_sub = {'S002': subjects['S002'], 'S003': subjects['S003']}
                test_sub = {'S004': subjects['S004'], 'S005': subjects['S005']}
                cross_summary = SleepWakeClassifierSummaryBuilder.build_cross_dataset(
                    hgb, [multimodal_sets[0]], train_subjects=train_sub, test_subjects=test_sub, per_subject_test=True
                )
                raw_cross = cross_summary.performance_dictionary[tuple(multimodal_sets[0])]
                self.assertEqual(len(raw_cross), 2)
                metrics_summary = SleepMetricsSummarizer.summarize_for_fixed_threshold(raw_cross)
                self.assertEqual(metrics_summary.subject_count, 2)
                self.assertGreater(metrics_summary.tib.actual_mean, 0.0)
        finally:
            Constants.NUM_WORKERS = orig_workers
            Constants.VERBOSE = orig_verbose
