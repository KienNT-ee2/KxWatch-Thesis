import argparse
import os

# Giới hạn số luồng BLAS/OpenMP trước khi import numpy/sklearn để tránh nghẽn CPU
os.environ.setdefault('OMP_NUM_THREADS', '1')
os.environ.setdefault('OPENBLAS_NUM_THREADS', '1')
os.environ.setdefault('MKL_NUM_THREADS', '1')
os.environ.setdefault('NUMEXPR_NUM_THREADS', '1')

import time
from typing import Optional

from source import utils
from source.analysis.classification.classifier_summary_builder import (
    SleepWakeClassifierSummaryBuilder,
    ThreeClassClassifierSummaryBuilder,
)
from source.analysis.figures.curve_plot_builder import CurvePlotBuilder
from source.analysis.figures.performance_plot_builder import PerformancePlotBuilder
from source.analysis.setup.feature_type import FeatureType
from source.analysis.setup.subject_builder import SubjectBuilder
from source.analysis.tables.table_builder import TableBuilder
from source.constants import Constants
from source.dreamt.dreamt_data_service import DreamtDataService
from source.dreamt.dreamt_ppg_stress import DreamtPpgStressEvaluator


def figures_leave_one_out_sleep_wake_performance():
    attributed_classifier = utils.get_default_neural_net(solver='lbfgs', max_iter=1000)
    feature_sets = [[FeatureType.count, FeatureType.heart_rate, FeatureType.cosine]]

    if Constants.VERBOSE:
        print('Running ' + attributed_classifier.name + '...')
    classifier_summary = SleepWakeClassifierSummaryBuilder.build_leave_one_out(attributed_classifier, feature_sets)
    PerformancePlotBuilder.make_histogram_with_thresholds(classifier_summary)
    PerformancePlotBuilder.make_single_threshold_histograms(classifier_summary)


def figures_leave_one_out_three_class_performance():
    attributed_classifier = utils.get_default_neural_net(solver='lbfgs', max_iter=1000)
    feature_sets = utils.get_base_feature_sets()

    if Constants.VERBOSE:
        print('Running ' + attributed_classifier.name + '...')
    classifier_summary = ThreeClassClassifierSummaryBuilder.build_leave_one_out(attributed_classifier, feature_sets)
    PerformancePlotBuilder.make_bland_altman(classifier_summary)


def figure_leave_one_out_roc_and_pr(include_hgb: bool = True):
    classifiers = utils.get_classifiers(include_hgb=include_hgb)
    feature_sets = utils.get_base_feature_sets()
    classifier_summaries = []

    for attributed_classifier in classifiers:
        if Constants.VERBOSE:
            print('Running ' + attributed_classifier.name + '...')
        classifier_summary = SleepWakeClassifierSummaryBuilder.build_leave_one_out(attributed_classifier, feature_sets)
        classifier_summaries.append(classifier_summary)

        CurvePlotBuilder.make_roc_sw(classifier_summary)
        CurvePlotBuilder.make_pr_sw(classifier_summary)
        TableBuilder.print_table_sw(classifier_summary)
        TableBuilder.print_table_sleep_metrics(classifier_summary)

    TableBuilder.print_table_sleep_metrics_combined(classifier_summaries)
    CurvePlotBuilder.combine_plots_as_grid(classifiers, len(SubjectBuilder.get_all_subject_ids()), '_sw_pr')
    CurvePlotBuilder.combine_plots_as_grid(classifiers, len(SubjectBuilder.get_all_subject_ids()), '_sw_roc')


def tables_leave_one_out_sleep_metrics(classifiers=None, feature_sets=None, include_hgb: bool = True):
    """Chạy LOSO 31 đối tượng và chỉ xuất các bảng tổng hợp TST, TIB, WASO (AASM), SE."""
    if classifiers is None:
        classifiers = utils.get_classifiers(include_hgb=include_hgb)
    if feature_sets is None:
        feature_sets = utils.get_base_feature_sets()

    classifier_summaries = []
    for attributed_classifier in classifiers:
        if Constants.VERBOSE:
            print('Running sleep metrics (LOSO) for ' + attributed_classifier.name + '...')
        classifier_summary = SleepWakeClassifierSummaryBuilder.build_leave_one_out(attributed_classifier, feature_sets)
        classifier_summaries.append(classifier_summary)
        TableBuilder.print_table_sleep_metrics(classifier_summary)

    TableBuilder.print_table_sleep_metrics_combined(classifier_summaries)
    return classifier_summaries


def figures_mc_sleep_wake(trial_count: int = 20, include_hgb: bool = True):
    classifiers = utils.get_classifiers(include_hgb=include_hgb)
    feature_sets = utils.get_base_feature_sets()

    for attributed_classifier in classifiers:
        if Constants.VERBOSE:
            print('Running ' + attributed_classifier.name + '...')
        classifier_summary = SleepWakeClassifierSummaryBuilder.build_monte_carlo(
            attributed_classifier, feature_sets, trial_count
        )
        CurvePlotBuilder.make_roc_sw(classifier_summary)
        CurvePlotBuilder.make_pr_sw(classifier_summary)
        TableBuilder.print_table_sw(classifier_summary)

    CurvePlotBuilder.combine_plots_as_grid(classifiers, trial_count, '_sw_pr')
    CurvePlotBuilder.combine_plots_as_grid(classifiers, trial_count, '_sw_roc')


def figures_mc_three_class(trial_count: int = 20, include_hgb: bool = True):
    classifiers = utils.get_classifiers(include_hgb=include_hgb)
    feature_sets = utils.get_base_feature_sets()

    three_class_performance_summaries = []
    for attributed_classifier in classifiers:
        if Constants.VERBOSE:
            print('Running ' + attributed_classifier.name + '...')
        classifier_summary = ThreeClassClassifierSummaryBuilder.build_monte_carlo(
            attributed_classifier, feature_sets, trial_count
        )

        CurvePlotBuilder.make_roc_one_vs_rest(classifier_summary)
        three_class_performance_dictionary = CurvePlotBuilder.make_three_class_roc(classifier_summary)

        classifier_summary.performance_dictionary = three_class_performance_dictionary
        three_class_performance_summaries.append(classifier_summary)

    TableBuilder.print_table_three_class(three_class_performance_summaries)
    CurvePlotBuilder.combine_plots_as_grid(classifiers, trial_count, '_three_class_roc')
    CurvePlotBuilder.combine_plots_as_grid(classifiers, trial_count, '_ovr_rem_roc')
    CurvePlotBuilder.combine_plots_as_grid(classifiers, trial_count, '_ovr_nrem_roc')
    CurvePlotBuilder.combine_plots_as_grid(classifiers, trial_count, '_ovr_wake_roc')


def figures_dreamt_sleep_wake(
    n_splits: int = 5,
    max_subjects: Optional[int] = None,
    include_multimodal: bool = True,
    include_eda: bool = True,
    include_hgb: bool = True,
    use_loso: bool = False,
):
    """Đánh giá phân loại 2 lớp (Sleep/Wake) trên bộ dữ liệu DREAMT (gồm bộ KxWatch không EDA và/hoặc full E4)."""
    dreamt_subjects = DreamtDataService.get_subject_dictionary(max_subjects=max_subjects)
    if len(dreamt_subjects) < 2:
        raise RuntimeError(
            f'Không tìm thấy đủ đối tượng DREAMT trong {Constants.DREAMT_DATA_PATH} '
            f'hoặc cache {Constants.DREAMT_FEATURE_PATH} (hiện có {len(dreamt_subjects)}).'
        )

    classifiers = utils.get_classifiers(include_hgb=include_hgb)
    feature_sets = utils.get_dreamt_feature_sets(include_multimodal=include_multimodal, include_eda=include_eda)
    classifier_summaries = []
    description = '_dreamt'
    trial_count = len(dreamt_subjects) if use_loso else n_splits

    for attributed_classifier in classifiers:
        if Constants.VERBOSE:
            print(f'Running DREAMT SW ({attributed_classifier.name}, n={len(dreamt_subjects)})...')
        if use_loso:
            classifier_summary = SleepWakeClassifierSummaryBuilder.build_leave_one_out(
                attributed_classifier, feature_sets, subject_dictionary=dreamt_subjects
            )
        else:
            classifier_summary = SleepWakeClassifierSummaryBuilder.build_k_fold(
                attributed_classifier, feature_sets, subject_dictionary=dreamt_subjects, n_splits=n_splits
            )

        classifier_summaries.append(classifier_summary)
        CurvePlotBuilder.make_roc_sw(classifier_summary, description)
        CurvePlotBuilder.make_pr_sw(classifier_summary, description)
        TableBuilder.print_table_sw(classifier_summary, description)
        if use_loso:
            TableBuilder.print_table_sleep_metrics(classifier_summary, description)

    if use_loso:
        TableBuilder.print_table_sleep_metrics_combined(classifier_summaries, description)
    CurvePlotBuilder.combine_plots_as_grid(classifiers, trial_count, f'{description}_sw_pr')
    CurvePlotBuilder.combine_plots_as_grid(classifiers, trial_count, f'{description}_sw_roc')


def figures_dreamt_three_class(
    n_splits: int = 5,
    max_subjects: Optional[int] = None,
    include_multimodal: bool = True,
    include_eda: bool = True,
    include_hgb: bool = True,
):
    """Đánh giá phân loại 3 lớp (Wake/NREM/REM) trên bộ dữ liệu DREAMT."""
    dreamt_subjects = DreamtDataService.get_subject_dictionary(max_subjects=max_subjects)
    if len(dreamt_subjects) < 2:
        raise RuntimeError(
            f'Không tìm thấy đủ đối tượng DREAMT trong {Constants.DREAMT_DATA_PATH} '
            f'hoặc cache {Constants.DREAMT_FEATURE_PATH}.'
        )

    classifiers = utils.get_classifiers(include_hgb=include_hgb)
    feature_sets = utils.get_dreamt_feature_sets(include_multimodal=include_multimodal, include_eda=include_eda)
    description = '_dreamt'
    three_class_summaries = []

    for attributed_classifier in classifiers:
        if Constants.VERBOSE:
            print(f'Running DREAMT 3-Class ({attributed_classifier.name}, n={len(dreamt_subjects)})...')
        classifier_summary = ThreeClassClassifierSummaryBuilder.build_k_fold(
            attributed_classifier, feature_sets, subject_dictionary=dreamt_subjects, n_splits=n_splits
        )
        CurvePlotBuilder.make_roc_one_vs_rest(classifier_summary, description)
        three_class_dict = CurvePlotBuilder.make_three_class_roc(classifier_summary, description)
        classifier_summary.performance_dictionary = three_class_dict
        three_class_summaries.append(classifier_summary)

    TableBuilder.print_table_three_class(three_class_summaries, description)
    CurvePlotBuilder.combine_plots_as_grid(classifiers, n_splits, f'{description}_three_class_roc')


def figures_dreamt_tier1_sleep_wake(
    n_splits: int = 5,
    max_subjects: Optional[int] = None,
    include_hrv: bool = True,
    include_hgb: bool = True,
):
    """
    Đánh giá Tầng 1 KxWatch (ACC-First, PPG-Optional, Missing-Aware) cho bài toán 2 lớp trên DREAMT:
    - Fit 1 lần mỗi fold -> xuất đồng thời ROC/PR, bảng Sleep/Wake (theo fold) và bảng AASM TIB/TST/WASO/SE (theo từng bệnh nhân).
    """
    dreamt_subjects = DreamtDataService.get_subject_dictionary(max_subjects=max_subjects)
    if len(dreamt_subjects) < 2:
        raise RuntimeError(
            f'Không tìm thấy đủ đối tượng DREAMT v2 trong {Constants.DREAMT_DATA_PATH} '
            f'hoặc cache {Constants.DREAMT_FEATURE_PATH} (hiện có {len(dreamt_subjects)}).'
        )

    classifiers = utils.get_classifiers(include_hgb=include_hgb)
    feature_sets = utils.get_kxwatch_tier1_feature_sets(include_hrv=include_hrv)
    description = '_dreamt_tier1'
    subject_summaries = []

    for attributed_classifier in classifiers:
        if Constants.VERBOSE:
            print(f'Running DREAMT Tier 1 SW ({attributed_classifier.name}, n={len(dreamt_subjects)})...')
        fold_summary, subject_summary = SleepWakeClassifierSummaryBuilder.build_k_fold_with_per_subject(
            attributed_classifier,
            feature_sets,
            subject_dictionary=dreamt_subjects,
            n_splits=n_splits,
        )
        subject_summaries.append(subject_summary)

        CurvePlotBuilder.make_roc_sw(fold_summary, description)
        CurvePlotBuilder.make_pr_sw(fold_summary, description)
        TableBuilder.print_table_sw(fold_summary, description)
        TableBuilder.print_table_sleep_metrics(subject_summary, description)

    TableBuilder.print_table_sleep_metrics_combined(subject_summaries, description)
    CurvePlotBuilder.combine_plots_as_grid(classifiers, n_splits, f'{description}_sw_pr')
    CurvePlotBuilder.combine_plots_as_grid(classifiers, n_splits, f'{description}_sw_roc')


def figures_dreamt_tier1_three_class(
    n_splits: int = 5,
    max_subjects: Optional[int] = None,
    include_hrv: bool = True,
    include_hgb: bool = True,
):
    """Đánh giá Tầng 1 KxWatch cho bài toán 3 lớp (Wake/NREM/REM) trên bộ dữ liệu DREAMT."""
    dreamt_subjects = DreamtDataService.get_subject_dictionary(max_subjects=max_subjects)
    if len(dreamt_subjects) < 2:
        raise RuntimeError(
            f'Không tìm thấy đủ đối tượng DREAMT v2 trong {Constants.DREAMT_DATA_PATH} '
            f'hoặc cache {Constants.DREAMT_FEATURE_PATH}.'
        )

    classifiers = utils.get_classifiers(include_hgb=include_hgb)
    feature_sets = utils.get_kxwatch_tier1_feature_sets(include_hrv=include_hrv)
    description = '_dreamt_tier1'
    three_class_summaries = []

    for attributed_classifier in classifiers:
        if Constants.VERBOSE:
            print(f'Running DREAMT Tier 1 3-Class ({attributed_classifier.name}, n={len(dreamt_subjects)})...')
        classifier_summary = ThreeClassClassifierSummaryBuilder.build_k_fold(
            attributed_classifier, feature_sets, subject_dictionary=dreamt_subjects, n_splits=n_splits
        )
        CurvePlotBuilder.make_roc_one_vs_rest(classifier_summary, description)
        three_class_dict = CurvePlotBuilder.make_three_class_roc(classifier_summary, description)
        classifier_summary.performance_dictionary = three_class_dict
        three_class_summaries.append(classifier_summary)

    TableBuilder.print_table_three_class(three_class_summaries, description)
    CurvePlotBuilder.combine_plots_as_grid(classifiers, n_splits, f'{description}_three_class_roc')


def figures_dreamt_ppg_stress(
    n_splits: int = 5,
    max_subjects: Optional[int] = None,
    include_hgb: bool = True,
    train_with_augmentation: bool = True,
):
    """Đánh giá độ bền mô hình KxWatch Tầng 1 dưới các mức suy giảm PPG giả lập của MAX30102 cổ tay."""
    dreamt_subjects = DreamtDataService.get_subject_dictionary(max_subjects=max_subjects)
    if len(dreamt_subjects) < 2:
        raise RuntimeError(
            f'Không tìm thấy đủ đối tượng DREAMT v2 trong {Constants.DREAMT_DATA_PATH} '
            f'hoặc cache {Constants.DREAMT_FEATURE_PATH}.'
        )

    classifiers = utils.get_classifiers(include_hgb=include_hgb)
    rows, csv_path, tex_path, fig_path = DreamtPpgStressEvaluator.run(
        subject_dictionary=dreamt_subjects,
        classifiers=classifiers,
        n_splits=n_splits,
        train_with_augmentation=train_with_augmentation,
    )
    if Constants.VERBOSE:
        print(f'Saved PPG stress test results ({len(rows)} rows): {csv_path}, {tex_path}, {fig_path}')


def figures_cross_apple_watch_to_dreamt(max_subjects: Optional[int] = None, include_hgb: bool = True):
    """Kiểm thử chéo: huấn luyện trên 31 đối tượng Apple Watch, đánh giá theo từng đêm trên DREAMT."""
    apple_watch_subjects = SubjectBuilder.get_subject_dictionary()
    dreamt_subjects = DreamtDataService.get_subject_dictionary(max_subjects=max_subjects)
    if len(dreamt_subjects) < 1:
        raise RuntimeError(f'Không tìm thấy đối tượng DREAMT trong {Constants.DREAMT_DATA_PATH}.')

    classifiers = utils.get_classifiers(include_hgb=include_hgb)
    feature_sets = utils.get_base_feature_sets()  # 4 bộ đặc trưng chung giữa Apple Watch và DREAMT
    description = '_aw_to_dreamt'
    classifier_summaries = []

    for attributed_classifier in classifiers:
        if Constants.VERBOSE:
            print(f'Running Cross-Dataset AW -> DREAMT ({attributed_classifier.name})...')
        classifier_summary = SleepWakeClassifierSummaryBuilder.build_cross_dataset(
            attributed_classifier,
            feature_sets,
            train_subjects=apple_watch_subjects,
            test_subjects=dreamt_subjects,
            per_subject_test=True,
        )
        classifier_summaries.append(classifier_summary)
        CurvePlotBuilder.make_roc_sw(classifier_summary, description)
        CurvePlotBuilder.make_pr_sw(classifier_summary, description)
        TableBuilder.print_table_sw(classifier_summary, description)
        TableBuilder.print_table_sleep_metrics(classifier_summary, description)

    TableBuilder.print_table_sleep_metrics_combined(classifier_summaries, description)
    CurvePlotBuilder.combine_plots_as_grid(classifiers, len(dreamt_subjects), f'{description}_sw_pr')
    CurvePlotBuilder.combine_plots_as_grid(classifiers, len(dreamt_subjects), f'{description}_sw_roc')


def figures_mesa_sleep_wake(include_hgb: bool = True):
    classifiers = utils.get_classifiers(include_hgb=include_hgb)
    feature_sets = utils.get_base_feature_sets()

    for attributed_classifier in classifiers:
        if Constants.VERBOSE:
            print('Running ' + attributed_classifier.name + '...')
        classifier_summary = SleepWakeClassifierSummaryBuilder.build_mesa(attributed_classifier, feature_sets)
        CurvePlotBuilder.make_roc_sw(classifier_summary, '_mesa')
        CurvePlotBuilder.make_pr_sw(classifier_summary, '_mesa')
        TableBuilder.print_table_sw(classifier_summary, '_mesa')

    CurvePlotBuilder.combine_plots_as_grid(classifiers, 1, '_mesa_sw_pr')
    CurvePlotBuilder.combine_plots_as_grid(classifiers, 1, '_mesa_sw_roc')


def figures_mesa_three_class(include_hgb: bool = True):
    classifiers = utils.get_classifiers(include_hgb=include_hgb)
    feature_sets = utils.get_base_feature_sets()
    three_class_performance_summaries = []

    for attributed_classifier in classifiers:
        if Constants.VERBOSE:
            print('Running ' + attributed_classifier.name + '...')
        classifier_summary = ThreeClassClassifierSummaryBuilder.build_mesa_leave_one_out(
            attributed_classifier, feature_sets
        )
        PerformancePlotBuilder.make_bland_altman(classifier_summary, '_mesa')
        PerformancePlotBuilder.make_single_threshold_histograms(classifier_summary, '_mesa')

    for attributed_classifier in classifiers:
        if Constants.VERBOSE:
            print('Running ' + attributed_classifier.name + '...')
        classifier_summary = ThreeClassClassifierSummaryBuilder.build_mesa_all_combined(
            attributed_classifier, feature_sets
        )
        three_class_performance_dictionary = CurvePlotBuilder.make_three_class_roc(classifier_summary, '_mesa')
        classifier_summary.performance_dictionary = three_class_performance_dictionary
        three_class_performance_summaries.append(classifier_summary)
        CurvePlotBuilder.combine_sw_and_three_class_plots(attributed_classifier, 1, 'mesa')

    TableBuilder.print_table_three_class(three_class_performance_summaries, '_mesa')
    CurvePlotBuilder.combine_plots_as_grid(classifiers, 1, '_mesa_three_class_roc')


def parse_args():
    parser = argparse.ArgumentParser(
        description='Sleep Classifiers v2 (Python 3.10–3.13+, scikit-learn 1.5–1.8+, Google Colab & DREAMT ready)'
    )
    parser.add_argument(
        '--mode',
        choices=[
            'quick',
            'loso_sw',
            'mc_sw',
            'sleep_metrics',
            'mc_3class',
            'loso_3class',
            'dreamt_sw',
            'dreamt_3class',
            'dreamt_tier1_sw',
            'dreamt_tier1_3class',
            'dreamt_ppg_stress',
            'cross_aw_to_dreamt',
            'all_apple_watch_sw',
        ],
        default='loso_sw',
        help='Chế độ thí nghiệm muốn chạy (mặc định: loso_sw).',
    )
    parser.add_argument('--no-hgb', action='store_true', help='Chỉ chạy 4 mô hình gốc (bỏ HistGradientBoosting).')
    parser.add_argument('--trials', type=int, default=20, help='Số lượt Monte Carlo (mặc định: 20).')
    parser.add_argument('--folds', type=int, default=5, help='Số fold cho K-Fold DREAMT (mặc định: 5).')
    parser.add_argument('--dreamt-loso', action='store_true', help='Dùng LOSO thay vì K-Fold cho DREAMT SW.')
    parser.add_argument('--exclude-eda', action='store_true', help='Loại bỏ tổ hợp có EDA trên DREAMT (chỉ giữ tới bộ KxWatch: ACC+HR+Cosine+HRV+Temp).')
    parser.add_argument('--exclude-hrv', action='store_true', help='Bỏ tổ hợp có HRV ở chế độ dreamt_tier1_* (chỉ giữ ACC3 + HR chịu nhiễu + Temp).')
    parser.add_argument('--no-ppg-aug', action='store_true', help='Tắt PPG dropout augmentation khi huấn luyện ở chế độ dreamt_ppg_stress.')
    parser.add_argument('--max-dreamt-subjects', type=int, default=None, help='Giới hạn số đối tượng DREAMT để test nhanh.')
    parser.add_argument('--workers', type=int, default=None, help='Ghi đè số nhân CPU chạy song song.')
    return parser.parse_args()


def main():
    args = parse_args()
    if args.workers is not None:
        Constants.NUM_WORKERS = args.workers
    Constants.ensure_output_dirs()
    include_hgb = not args.no_hgb

    start_time = time.time()
    print(
        f'Mode: {args.mode} | Workers: {Constants.get_num_workers()} '
        f'| ScalerPipeline: {Constants.USE_SCALER_PIPELINE} '
        f'| GroupCV: {Constants.USE_GROUP_CV} | HGB: {include_hgb}'
    )

    if args.mode == 'quick':
        figures_leave_one_out_sleep_wake_performance()
    elif args.mode == 'loso_sw':
        figure_leave_one_out_roc_and_pr(include_hgb=include_hgb)
    elif args.mode == 'mc_sw':
        figures_mc_sleep_wake(trial_count=args.trials, include_hgb=include_hgb)
    elif args.mode == 'sleep_metrics':
        tables_leave_one_out_sleep_metrics(include_hgb=include_hgb)
    elif args.mode == 'mc_3class':
        figures_mc_three_class(trial_count=args.trials, include_hgb=include_hgb)
    elif args.mode == 'loso_3class':
        figures_leave_one_out_three_class_performance()
    elif args.mode == 'dreamt_sw':
        figures_dreamt_sleep_wake(
            n_splits=args.folds,
            max_subjects=args.max_dreamt_subjects,
            include_eda=not args.exclude_eda,
            include_hgb=include_hgb,
            use_loso=args.dreamt_loso,
        )
    elif args.mode == 'dreamt_3class':
        figures_dreamt_three_class(
            n_splits=args.folds,
            max_subjects=args.max_dreamt_subjects,
            include_eda=not args.exclude_eda,
            include_hgb=include_hgb,
        )
    elif args.mode == 'dreamt_tier1_sw':
        figures_dreamt_tier1_sleep_wake(
            n_splits=args.folds,
            max_subjects=args.max_dreamt_subjects,
            include_hrv=not args.exclude_hrv,
            include_hgb=include_hgb,
        )
    elif args.mode == 'dreamt_tier1_3class':
        figures_dreamt_tier1_three_class(
            n_splits=args.folds,
            max_subjects=args.max_dreamt_subjects,
            include_hrv=not args.exclude_hrv,
            include_hgb=include_hgb,
        )
    elif args.mode == 'dreamt_ppg_stress':
        figures_dreamt_ppg_stress(
            n_splits=args.folds,
            max_subjects=args.max_dreamt_subjects,
            include_hgb=include_hgb,
            train_with_augmentation=not args.no_ppg_aug,
        )
    elif args.mode == 'cross_aw_to_dreamt':
        figures_cross_apple_watch_to_dreamt(
            max_subjects=args.max_dreamt_subjects,
            include_hgb=include_hgb,
        )
    elif args.mode == 'all_apple_watch_sw':
        figures_leave_one_out_sleep_wake_performance()
        figure_leave_one_out_roc_and_pr(include_hgb=include_hgb)
        figures_mc_sleep_wake(trial_count=args.trials, include_hgb=include_hgb)

    elapsed_min = (time.time() - start_time) / 60.0
    print(f'Completed mode `{args.mode}` in {elapsed_min:.2f} minutes.')


if __name__ == '__main__':
    main()
