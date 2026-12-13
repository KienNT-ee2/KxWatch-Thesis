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
from source.dreamt.dreamt_ppg_stress import DreamtPpgStressEvaluator, PpgDegradationScenario
from source.dreamt.dreamt_subject_builder import DreamtSubjectBuilder
from source.analysis.tables.table_builder import TableBuilder
from sklearn.pipeline import Pipeline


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
                    FeatureType.acc_3axis,
                ):
                    self.assertIn(ftype, first_subj.feature_dictionary)
                    self.assertEqual(first_subj.feature_dictionary[ftype].shape[0], 25)
                    self.assertTrue(np.all(np.isfinite(first_subj.feature_dictionary[ftype])))
                self.assertIn(FeatureType.hr_robust, first_subj.feature_dictionary)
                self.assertEqual(first_subj.feature_dictionary[FeatureType.acc_3axis].shape, (25, 16))
                self.assertEqual(first_subj.feature_dictionary[FeatureType.hr_robust].shape, (25, 5))
                self.assertEqual(first_subj.feature_dictionary[FeatureType.temperature].shape, (25, 3))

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

    def test_kxwatch_tier1_feature_sets_and_labels(self):
        sets_with_hrv = utils.get_kxwatch_tier1_feature_sets(include_hrv=True)
        sets_no_hrv = utils.get_kxwatch_tier1_feature_sets(include_hrv=False)
        self.assertEqual(len(sets_with_hrv), 6)
        self.assertEqual(len(sets_no_hrv), 5)
        self.assertTrue(any(FeatureType.acc_3axis in fs for fs in sets_with_hrv))
        self.assertTrue(any(FeatureType.hr_robust in fs for fs in sets_with_hrv))
        for fs in sets_with_hrv:
            self.assertTrue(len(FeatureSetService.get_label(fs)) > 0)

    def test_acc_3axis_rotation_invariance_and_temperature_clipping(self):
        with tempfile.TemporaryDirectory() as tmpdir:
            csv_path = Path(tmpdir) / 'S099_whole_df.csv'
            _write_synthetic_dreamt_csv(csv_path, n_valid_epochs=20, raw_e4_units=True, seed=77)
            df = DreamtLoader.load_subject_dataframe(csv_path)

            # Chèn outlier cực đoan vào TEMP (rơi khỏi tay 12°C, lỗi cảm biến 60°C, nhảy bậc)
            df.loc[:500, 'TEMP'] = 12.0
            df.loc[501:600, 'TEMP'] = 60.0
            df.loc[1000:1500, 'TEMP'] = 39.5

            valid_epochs, _ = DreamtFeatureExtractor.extract_valid_epochs_and_labels(df)
            temp_feat = DreamtFeatureExtractor.build_temperature_feature(df, valid_epochs)
            self.assertEqual(temp_feat.shape, (20, 3))
            self.assertTrue(np.all(np.isfinite(temp_feat)))
            self.assertLessEqual(float(np.max(np.abs(temp_feat))), 5.0 + 1e-6)

            # Kiểm tra bất biến xoay 90° của ENMO/MAD (hoán đổi trục X và Z)
            acc_orig = DreamtFeatureExtractor.build_acc_3axis_feature(df, valid_epochs)
            df_rot = df.copy()
            df_rot['ACC_X'], df_rot['ACC_Z'] = df['ACC_Z'].to_numpy(), df['ACC_X'].to_numpy()
            acc_rot = DreamtFeatureExtractor.build_acc_3axis_feature(df_rot, valid_epochs)
            self.assertEqual(acc_orig.shape, (20, 16))
            # Các cột ENMO & MAD (0, 1, 2, 6, 7, 8, 10, 12..15) phải bất biến hoàn toàn khi xoay trục
            for col in (0, 1, 2, 6, 7, 8, 10, 12, 13, 14, 15):
                np.testing.assert_allclose(acc_orig[:, col], acc_rot[:, col], atol=1e-6)

    def test_cache_schema_v2_invalidates_v1_cache(self):
        with tempfile.TemporaryDirectory() as tmpdir:
            root = Path(tmpdir)
            data_64 = root / 'data_64Hz'
            cache_dir = root / 'cache'
            data_64.mkdir(parents=True)
            cache_dir.mkdir(parents=True)

            csv_path = data_64 / 'S010_whole_df.csv'
            _write_synthetic_dreamt_csv(csv_path, n_valid_epochs=20, raw_e4_units=True, seed=21)

            # Ghi giả một file cache v1 cũ (không có schema_version và thiếu acc_3axis)
            v1_path = DreamtSubjectBuilder.get_cache_path('S010', cache_dir=cache_dir)
            np.savez_compressed(
                str(v1_path),
                labeled_sleep=np.zeros((20, 1)),
                feat__count=np.zeros((20, 1)),
            )
            self.assertEqual(DreamtSubjectBuilder.get_cache_schema_version('S010', cache_dir=cache_dir), 1)
            self.assertFalse(DreamtSubjectBuilder.has_valid_cache('S010', cache_dir=cache_dir))

            # build_from_csv phải tự phát hiện v1 và trích xuất lại lên v2
            subj = DreamtSubjectBuilder.build_from_csv(csv_path, use_cache=True, save_to_cache=True, cache_dir=cache_dir)
            self.assertIsNotNone(subj)
            self.assertEqual(DreamtSubjectBuilder.get_cache_schema_version('S010', cache_dir=cache_dir), 2)
            self.assertTrue(DreamtSubjectBuilder.has_valid_cache('S010', cache_dir=cache_dir))
            self.assertIn(FeatureType.acc_3axis, subj.feature_dictionary)
            self.assertIn(FeatureType.hr_robust, subj.feature_dictionary)

    def test_tier1_missing_aware_nan_all_classifiers_and_ppg_stress(self):
        orig_workers = Constants.NUM_WORKERS
        orig_verbose = Constants.VERBOSE
        orig_fig = Constants.FIGURE_FILE_PATH
        orig_tbl = Constants.TABLE_FILE_PATH
        Constants.NUM_WORKERS = 1
        Constants.VERBOSE = False

        try:
            with tempfile.TemporaryDirectory() as tmpdir:
                root = Path(tmpdir)
                data_64 = root / 'data_64Hz'
                cache_dir = root / 'cache'
                data_64.mkdir(parents=True)
                Constants.FIGURE_FILE_PATH = root / 'figures'
                Constants.TABLE_FILE_PATH = root / 'tables'

                for idx in range(4):
                    csv_path = data_64 / f'S02{idx}_whole_df.csv'
                    _write_synthetic_dreamt_csv(csv_path, n_valid_epochs=24, raw_e4_units=True, seed=30 + idx)
                    # Tạo đoạn mất tín hiệu HR thực tế ở 25% bản ghi để kiểm tra giữ nguyên NaN
                    df = pd.read_csv(csv_path)
                    df.loc[df.index[len(df) // 4 : len(df) // 2], 'HR'] = np.nan
                    df.to_csv(csv_path, index=False)

                subjects = DreamtDataService.get_subject_dictionary(
                    data_dir=root, cache_dir=cache_dir, use_cache=True, save_to_cache=True
                )
                self.assertEqual(len(subjects), 4)
                # Xác nhận `hr_robust` bảo toàn NaN thật (không bị lấp 0.0)
                self.assertTrue(
                    any(np.isnan(s.feature_dictionary[FeatureType.hr_robust][:, 0]).any() for s in subjects.values())
                )

                # Xác nhận HGB không bọc SimpleImputer (Missing-Aware) còn 4 mô hình kia có Pipeline imputer
                classifiers = utils.get_classifiers(include_hgb=True, use_pipeline=True)
                by_name = {c.name: c.classifier for c in classifiers}
                self.assertNotIsInstance(by_name['HistGradientBoosting'], Pipeline)
                for name in ('Random Forest', 'Logistic Regression', 'k-Nearest Neighbors', 'Neural Net'):
                    self.assertIsInstance(by_name[name], Pipeline)
                    self.assertIn('imputer', by_name[name].named_steps)

                tier1_full = [
                    FeatureType.acc_3axis,
                    FeatureType.hr_robust,
                    FeatureType.temperature,
                    FeatureType.cosine,
                    FeatureType.time,
                ]

                # Chạy build_k_fold_with_per_subject trên cả 5 mô hình với dữ liệu có NaN
                for ac in classifiers:
                    fold_sum, subj_sum = SleepWakeClassifierSummaryBuilder.build_k_fold_with_per_subject(
                        ac, [tier1_full], subject_dictionary=subjects, n_splits=2
                    )
                    self.assertEqual(len(fold_sum.performance_dictionary[tuple(tier1_full)]), 2)
                    self.assertEqual(len(subj_sum.performance_dictionary[tuple(tier1_full)]), 4)

                # Kiểm tra caption LaTeX đã tự nhận đúng DREAMT (không ghi nhầm Apple Watch)
                TableBuilder.print_table_sw(fold_sum, description='_dreamt_tier1')
                tex_files = list((root / 'tables').glob('*_dreamt_tier1_sw_table.tex'))
                self.assertEqual(len(tex_files), 1)
                tex_content = tex_files[0].read_text(encoding='utf-8')
                self.assertIn('DREAMT dataset', tex_content)
                self.assertNotIn('Apple Watch', tex_content)

                # Chạy PPG Stress Test với kịch bản gồm cả 100% PPG loss
                mini_scenarios = [
                    PpgDegradationScenario('Clean', 0.0, 0.0),
                    PpgDegradationScenario('MAX30102 40%', 0.40, 0.60),
                    PpgDegradationScenario('Total Loss 100%', 1.0, 0.0),
                ]
                hgb_and_lr = [c for c in classifiers if c.name in ('HistGradientBoosting', 'Logistic Regression')]
                rows, csv_path, tex_path, fig_path = DreamtPpgStressEvaluator.run(
                    subject_dictionary=subjects,
                    classifiers=hgb_and_lr,
                    scenarios=mini_scenarios,
                    n_splits=2,
                    train_with_augmentation=True,
                )
                self.assertEqual(len(rows), 6)
                self.assertTrue(csv_path.is_file())
                self.assertTrue(tex_path.is_file())
                self.assertTrue(fig_path.is_file())
        finally:
            Constants.NUM_WORKERS = orig_workers
            Constants.VERBOSE = orig_verbose
            Constants.FIGURE_FILE_PATH = orig_fig
            Constants.TABLE_FILE_PATH = orig_tbl
