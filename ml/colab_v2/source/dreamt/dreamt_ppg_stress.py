import csv
from dataclasses import dataclass
from pathlib import Path
from typing import Optional

import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
import numpy as np

from source import utils
from source.analysis.classification.classifier_input_builder import ClassifierInputBuilder
from source.analysis.classification.classifier_service import ClassifierService
from source.analysis.performance.performance_builder import PerformanceBuilder
from source.analysis.performance.performance_summarizer import PerformanceSummarizer
from source.analysis.performance.raw_performance import RawPerformance
from source.analysis.performance.sleep_metrics_summarizer import SleepMetricsSummarizer
from source.analysis.setup.attributed_classifier import AttributedClassifier
from source.analysis.setup.feature_type import FeatureType
from source.analysis.setup.subject import Subject
from source.analysis.setup.train_test_splitter import TrainTestSplitter
from source.constants import Constants
from source.dreamt.dreamt_config import DreamtConfig


@dataclass(frozen=True)
class PpgDegradationScenario:
    name: str
    dropout_rate: float
    hr_noise_std_z: float
    motion_weighted: bool = True


DEFAULT_PPG_STRESS_SCENARIOS: list[PpgDegradationScenario] = [
    PpgDegradationScenario(name='Clean E4 (0% drop)', dropout_rate=0.0, hr_noise_std_z=0.0),
    PpgDegradationScenario(name='Light Noise (20% drop, ~3 bpm)', dropout_rate=0.20, hr_noise_std_z=0.35),
    PpgDegradationScenario(name='MAX30102 Wrist (40% drop, ~5 bpm)', dropout_rate=0.40, hr_noise_std_z=0.60),
    PpgDegradationScenario(name='Severe Dropout (60% drop, ~8 bpm)', dropout_rate=0.60, hr_noise_std_z=1.00),
    PpgDegradationScenario(name='Total PPG Loss (100% drop)', dropout_rate=1.0, hr_noise_std_z=0.0),
]


KXWATCH_TIER1_FULL_FEATURES: list[FeatureType] = [
    FeatureType.acc_3axis,
    FeatureType.hr_robust,
    FeatureType.temperature,
    FeatureType.cosine,
    FeatureType.time,
]


class DreamtPpgStressEvaluator:
    """
    Đánh giá độ bền của mô hình KxWatch Tầng 1 trước suy giảm tín hiệu PPG từ MAX30102 cổ tay:
    - Giả lập mất tín hiệu HR ưu tiên tại các epoch có cử động tay (ENMO cao) + nhiễu Gaussian trên HR.
    - Hỗ trợ tăng cường dữ liệu PPG dropout ngay trong tập train (không rò rỉ đối tượng) để mô hình học
      cơ chế ACC-First / Missing-Aware.
    - Xuất bảng CSV/LaTeX (AUC, Acc, Wake Spec, Kappa, MAE TST/WASO/SE) và biểu đồ độ bền.
    """

    @staticmethod
    def degrade_subject_ppg(
        subject: Subject,
        scenario: PpgDegradationScenario,
        rng: np.random.Generator,
    ) -> Subject:
        """Tạo bản sao Subject với kênh `hr_robust` bị suy giảm theo kịch bản MAX30102 (không mutate gốc)."""
        new_feat_dict = dict(subject.feature_dictionary)
        if FeatureType.hr_robust not in new_feat_dict:
            return Subject(subject.subject_id, subject.labeled_sleep, new_feat_dict)

        hr_orig = np.array(new_feat_dict[FeatureType.hr_robust], dtype=float, copy=True)
        n_epochs = hr_orig.shape[0]
        if n_epochs == 0 or (scenario.dropout_rate <= 0.0 and scenario.hr_noise_std_z <= 0.0):
            new_feat_dict[FeatureType.hr_robust] = hr_orig
            return Subject(subject.subject_id, subject.labeled_sleep, new_feat_dict)

        clip_lim = DreamtConfig.ROBUST_Z_CLIP
        hr_deg = hr_orig.copy()

        if scenario.dropout_rate >= 1.0:
            hr_deg[:, :4] = np.nan
            hr_deg[:, 4] = 0.0
            new_feat_dict[FeatureType.hr_robust] = hr_deg
            return Subject(subject.subject_id, subject.labeled_sleep, new_feat_dict)

        # 1. Tính xác suất rớt PPG theo từng epoch (ưu tiên rớt khi ENMO cổ tay cao)
        if scenario.dropout_rate > 0.0:
            if scenario.motion_weighted and FeatureType.acc_3axis in new_feat_dict:
                enmo_30s = np.asarray(new_feat_dict[FeatureType.acc_3axis][:, 0], dtype=float)
                # Chuẩn hóa trọng số dương trong [0.4, 2.0] sao cho kỳ vọng tổng tỷ lệ rớt = dropout_rate
                ranks = np.argsort(np.argsort(enmo_30s)).astype(float) / max(1.0, float(n_epochs - 1))
                weights = 0.4 + 1.6 * ranks
                probs = np.clip(scenario.dropout_rate * (weights / np.mean(weights)), 0.0, 0.98)
            else:
                probs = np.full(n_epochs, scenario.dropout_rate, dtype=float)

            drop_mask = rng.random(n_epochs) < probs
        else:
            drop_mask = np.zeros(n_epochs, dtype=bool)

        # 2. Áp dụng dropout trên epoch 30s và lan truyền sang cửa sổ 300s (10 epoch) nếu >50% lân cận bị rớt
        hr_deg[drop_mask, 0] = np.nan
        hr_deg[drop_mask, 4] = 0.0

        if np.any(drop_mask):
            kernel = np.ones(min(10, n_epochs), dtype=float)
            local_drop_frac = np.convolve(drop_mask.astype(float), kernel, mode='same') / float(len(kernel))
            win_drop_mask = local_drop_frac >= 0.5
            hr_deg[win_drop_mask, 1:4] = np.nan

        # 3. Thêm nhiễu Gaussian lên các epoch HR còn sống
        if scenario.hr_noise_std_z > 0.0:
            fin0 = np.isfinite(hr_deg[:, 0])
            hr_deg[fin0, 0] = np.clip(
                hr_deg[fin0, 0] + rng.normal(0.0, scenario.hr_noise_std_z, size=int(np.sum(fin0))),
                -clip_lim,
                clip_lim,
            )
            fin1 = np.isfinite(hr_deg[:, 1])
            hr_deg[fin1, 1] = np.clip(
                hr_deg[fin1, 1] + rng.normal(0.0, 0.5 * scenario.hr_noise_std_z, size=int(np.sum(fin1))),
                -clip_lim,
                clip_lim,
            )
            fin2 = np.isfinite(hr_deg[:, 2])
            hr_deg[fin2, 2] = np.clip(
                hr_deg[fin2, 2] + np.abs(rng.normal(0.0, 0.25 * scenario.hr_noise_std_z, size=int(np.sum(fin2)))),
                0.0,
                clip_lim,
            )

        new_feat_dict[FeatureType.hr_robust] = hr_deg
        return Subject(subject.subject_id, subject.labeled_sleep, new_feat_dict)

    @staticmethod
    def run(
        subject_dictionary: dict[str, Subject],
        classifiers: Optional[list[AttributedClassifier]] = None,
        scenarios: Optional[list[PpgDegradationScenario]] = None,
        feature_set: Optional[list[FeatureType]] = None,
        n_splits: int = 5,
        train_with_augmentation: bool = True,
        random_state: int = Constants.RANDOM_STATE,
        description: str = '_dreamt_tier1',
    ) -> tuple[list[dict], Path, Path, Path]:
        """
        Chạy thí nghiệm đánh giá độ bền PPG trên K-Fold CV theo nhóm bệnh nhân.
        Trả về: (rows, csv_path, tex_path, figure_path).
        """
        if classifiers is None:
            classifiers = utils.get_classifiers(include_hgb=True)
        if scenarios is None:
            scenarios = DEFAULT_PPG_STRESS_SCENARIOS
        if feature_set is None:
            feature_set = KXWATCH_TIER1_FULL_FEATURES

        subject_ids = list(subject_dictionary.keys())
        data_splits = TrainTestSplitter.k_fold(subject_ids, n_splits=n_splits, random_state=random_state)

        # Tạo trước các tập test suy giảm cố định theo seed để so sánh công bằng giữa các mô hình
        degraded_dicts: dict[str, dict[str, Subject]] = {}
        for s_idx, scenario in enumerate(scenarios):
            rng = np.random.default_rng(random_state + 1000 + s_idx)
            degraded_dicts[scenario.name] = {
                sid: DreamtPpgStressEvaluator.degrade_subject_ppg(subj, scenario, rng)
                for sid, subj in subject_dictionary.items()
            }

        # Kịch bản augmentation mặc định dùng cho tập train (40% dropout, ~5 bpm)
        aug_scenario = PpgDegradationScenario(name='train_aug', dropout_rate=0.40, hr_noise_std_z=0.60)
        rows: list[dict] = []

        for attributed_classifier in classifiers:
            if Constants.VERBOSE:
                print(
                    f'Running PPG Stress Test ({attributed_classifier.name}, '
                    f'aug={train_with_augmentation}, folds={n_splits})...'
                )

            per_scenario_folds: dict[str, list[RawPerformance]] = {sc.name: [] for sc in scenarios}
            per_scenario_subjects: dict[str, list[RawPerformance]] = {sc.name: [] for sc in scenarios}

            for fold_idx, data_split in enumerate(data_splits):
                train_x, train_y, train_groups = ClassifierInputBuilder.get_sleep_wake_inputs_with_groups(
                    data_split.training_set, subject_dictionary, feature_set
                )

                if train_with_augmentation:
                    aug_rng = np.random.default_rng(random_state + 5000 + fold_idx)
                    aug_dict = {
                        sid: DreamtPpgStressEvaluator.degrade_subject_ppg(
                            subject_dictionary[sid], aug_scenario, aug_rng
                        )
                        for sid in data_split.training_set
                    }
                    aug_x, aug_y, aug_groups = ClassifierInputBuilder.get_sleep_wake_inputs_with_groups(
                        data_split.training_set, aug_dict, feature_set
                    )
                    train_x = np.vstack([train_x, aug_x])
                    train_y = np.concatenate([train_y, aug_y])
                    train_groups = np.concatenate([train_groups, aug_groups])

                fitted = ClassifierService.train_classifier(
                    train_x, train_y, attributed_classifier, scoring='roc_auc', groups=train_groups
                )

                for sc in scenarios:
                    sc_dict = degraded_dicts[sc.name]
                    fold_true_parts = []
                    fold_prob_parts = []
                    for test_sid in data_split.testing_set:
                        test_x, test_y = ClassifierInputBuilder.get_sleep_wake_inputs([test_sid], sc_dict, feature_set)
                        probs = fitted.predict_proba(test_x)
                        per_scenario_subjects[sc.name].append(
                            RawPerformance(true_labels=test_y, class_probabilities=probs)
                        )
                        fold_true_parts.append(test_y)
                        fold_prob_parts.append(probs)

                    per_scenario_folds[sc.name].append(
                        RawPerformance(
                            true_labels=np.concatenate(fold_true_parts),
                            class_probabilities=np.vstack(fold_prob_parts),
                        )
                    )

            for sc in scenarios:
                fold_perfs_90 = [
                    PerformanceBuilder.build_with_true_positive_rate_threshold(rp, 0.90)
                    for rp in per_scenario_folds[sc.name]
                ]
                avg_90 = PerformanceSummarizer.average(fold_perfs_90)
                aasm = SleepMetricsSummarizer.summarize_for_fixed_threshold(
                    per_scenario_subjects[sc.name], sleep_threshold=0.5, strict_aasm=True
                )

                rows.append({
                    'classifier': attributed_classifier.name,
                    'train_augmented': train_with_augmentation,
                    'scenario': sc.name,
                    'dropout_rate': sc.dropout_rate,
                    'hr_noise_std_z': sc.hr_noise_std_z,
                    'auc': round(avg_90.auc, 3),
                    'accuracy_tpr90': round(avg_90.accuracy, 3),
                    'wake_spec_tpr90': round(avg_90.wake_correct, 3),
                    'kappa_tpr90': round(avg_90.kappa, 3),
                    'tst_mae_min': round(aasm.tst.mae, 2),
                    'waso_mae_min': round(aasm.waso.mae, 2),
                    'se_mae_pct': round(aasm.se.mae, 2),
                })

        csv_path, tex_path = DreamtPpgStressEvaluator._save_tables(rows, n_splits, description)
        fig_path = DreamtPpgStressEvaluator._save_plot(rows, scenarios, n_splits, description)
        return rows, csv_path, tex_path, fig_path

    @staticmethod
    def _save_tables(rows: list[dict], n_splits: int, description: str) -> tuple[Path, Path]:
        Constants.TABLE_FILE_PATH.mkdir(parents=True, exist_ok=True)
        base = f'ppg_stress_{n_splits}{description}_table'
        csv_path = Constants.TABLE_FILE_PATH.joinpath(base + '.csv')
        tex_path = Constants.TABLE_FILE_PATH.joinpath(base + '.tex')

        if rows:
            with open(csv_path, 'w', newline='', encoding='utf-8') as f:
                writer = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
                writer.writeheader()
                writer.writerows(rows)

        latex_lines = [
            '\\begin{table} \\caption{Robustness of KxWatch Tier 1 Sleep/Wake models under simulated '
            'wrist MAX30102 PPG degradation on DREAMT (' + f'{n_splits}-fold Group CV' + ')} '
            '\\begin{tabular}{llccccccc} '
            'Classifier & Scenario & AUC & Acc@0.90 & Spec@0.90 & $\\kappa$@0.90 & '
            'TST MAE & WASO MAE & SE MAE \\\\ \\hline'
        ]
        prev_clf = None
        for r in rows:
            prefix = '\\hline ' if (prev_clf is not None and prev_clf != r['classifier']) else ''
            clf_col = r['classifier'] if prev_clf != r['classifier'] else ''
            prev_clf = r['classifier']
            sc_esc = r['scenario'].replace('%', '\\%').replace('~', '$\\sim$')
            latex_lines.append(
                f"{prefix}{clf_col} & {sc_esc} & {r['auc']:.3f} & {r['accuracy_tpr90']:.3f} & "
                f"{r['wake_spec_tpr90']:.3f} & {r['kappa_tpr90']:.3f} & "
                f"{r['tst_mae_min']:.2f} & {r['waso_mae_min']:.2f} & {r['se_mae_pct']:.2f} \\\\"
            )
        latex_lines.append(
            '\\hline \\end{tabular} \\label{tab:ppg_stress} \\small \\vspace{.2cm} '
            '\\caption*{Simulated wrist MAX30102 degradation with motion-weighted PPG dropout and HR noise. '
            'TST and WASO MAE in minutes; SE MAE in percentage points (strict AASM).} \\end{table}'
        )
        tex_path.write_text('\n'.join(latex_lines) + '\n', encoding='utf-8')
        return csv_path, tex_path

    @staticmethod
    def _save_plot(
        rows: list[dict],
        scenarios: list[PpgDegradationScenario],
        n_splits: int,
        description: str,
    ) -> Path:
        Constants.FIGURE_FILE_PATH.mkdir(parents=True, exist_ok=True)
        fig_path = Constants.FIGURE_FILE_PATH.joinpath(f'figure_ppg_stress_{n_splits}{description}.png')

        x_labels = [f"{int(round(sc.dropout_rate * 100))}%" for sc in scenarios]
        x_pos = np.arange(len(scenarios))
        classifiers = list(dict.fromkeys(r['classifier'] for r in rows))

        fig, axes = plt.subplots(1, 2, figsize=(12, 4.8))
        for clf_name in classifiers:
            clf_rows = [r for r in rows if r['classifier'] == clf_name]
            aucs = [r['auc'] for r in clf_rows]
            kappas = [r['kappa_tpr90'] for r in clf_rows]
            axes[0].plot(x_pos, aucs, marker='o', linewidth=2.0, label=clf_name)
            axes[1].plot(x_pos, kappas, marker='s', linewidth=2.0, label=clf_name)

        axes[0].set_title('AUROC vs. PPG Dropout / Noise')
        axes[0].set_xlabel('Simulated PPG Dropout Rate (Motion-Weighted)')
        axes[0].set_ylabel('AUROC')
        axes[0].set_xticks(x_pos)
        axes[0].set_xticklabels(x_labels)
        axes[0].grid(True, alpha=0.3)
        axes[0].legend(fontsize=8)

        axes[1].set_title("Cohen's Kappa (@ TPR=0.90) vs. PPG Degradation")
        axes[1].set_xlabel('Simulated PPG Dropout Rate (Motion-Weighted)')
        axes[1].set_ylabel("Cohen's Kappa")
        axes[1].set_xticks(x_pos)
        axes[1].set_xticklabels(x_labels)
        axes[1].grid(True, alpha=0.3)
        axes[1].legend(fontsize=8)

        fig.suptitle('KxWatch Tier 1 Robustness under Simulated Wrist MAX30102 PPG Degradation', fontsize=12)
        fig.tight_layout()
        fig.savefig(str(fig_path), dpi=200)
        plt.close(fig)
        return fig_path
