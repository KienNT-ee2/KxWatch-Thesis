import csv
import tempfile
from pathlib import Path
from unittest import TestCase, mock

import numpy as np
from sklearn.linear_model import LogisticRegression

from source.analysis.classification.classifier_summary import ClassifierSummary
from source.analysis.performance.raw_performance import RawPerformance
from source.analysis.performance.sleep_metrics_summarizer import SleepMetricsSummarizer
from source.analysis.setup.attributed_classifier import AttributedClassifier
from source.analysis.setup.feature_type import FeatureType
from source.analysis.tables.table_builder import TableBuilder


class TestSleepMetricsSummarizer(TestCase):

    def _build_two_subject_performances(self):
        # Subject 1 (10 epochs = 5.0 min TIB):
        # Actual:    [0, 1, 1, 0, 1, 1, 1, 0, 1, 0] -> TST=3.0, WASO(AASM)=1.0 (idx 3,7), SE=60%
        # Predicted (@0.5): [0, 1, 1, 1, 1, 1, 1, 0, 1, 0] -> TST=3.5, WASO(AASM)=0.5 (idx 7), SE=70%
        # Diff (Pred - Actual): TST=+0.5, WASO=-0.5, SE=+10%
        s1_true = np.array([0, 1, 1, 0, 1, 1, 1, 0, 1, 0])
        s1_prob_sleep = np.array([0.1, 0.9, 0.85, 0.6, 0.95, 0.8, 0.75, 0.2, 0.7, 0.15])
        s1_probs = np.column_stack([1.0 - s1_prob_sleep, s1_prob_sleep])

        # Subject 2 (8 epochs = 4.0 min TIB):
        # Actual:    [0, 1, 0, 1, 1, 1, 0, 0] -> TST=2.0, WASO(AASM)=0.5 (idx 2), SE=50%
        # Predicted (@0.5): [0, 1, 0, 0, 1, 1, 0, 0] -> TST=1.5, WASO(AASM)=1.0 (idx 2,3), SE=37.5%
        # Diff (Pred - Actual): TST=-0.5, WASO=+0.5, SE=-12.5%
        s2_true = np.array([0, 1, 0, 1, 1, 1, 0, 0])
        s2_prob_sleep = np.array([0.2, 0.9, 0.3, 0.4, 0.85, 0.8, 0.1, 0.05])
        s2_probs = np.column_stack([1.0 - s2_prob_sleep, s2_prob_sleep])

        return [
            RawPerformance(true_labels=s1_true, class_probabilities=s1_probs),
            RawPerformance(true_labels=s2_true, class_probabilities=s2_probs),
        ]

    def test_summarize_for_fixed_threshold(self):
        raw_performances = self._build_two_subject_performances()
        summary = SleepMetricsSummarizer.summarize_for_fixed_threshold(
            raw_performances, sleep_threshold=0.5, strict_aasm=True
        )

        self.assertEqual('fixed', summary.threshold_mode)
        self.assertEqual(0.5, summary.threshold_value)
        self.assertEqual('Fixed (0.5)', summary.threshold_label)
        self.assertEqual(2, summary.subject_count)

        # TIB: [5.0, 4.0] -> mean=4.5, sd=sqrt(0.5), bias=0, mae=0, rmse=0
        self.assertAlmostEqual(4.5, summary.tib.actual_mean)
        self.assertAlmostEqual(np.std([5.0, 4.0], ddof=1), summary.tib.actual_sd)
        self.assertAlmostEqual(0.0, summary.tib.bias)
        self.assertAlmostEqual(0.0, summary.tib.mae)
        self.assertAlmostEqual(0.0, summary.tib.rmse)

        # TST: actual=[3.0, 2.0], pred=[3.5, 1.5], diff=[+0.5, -0.5]
        self.assertAlmostEqual(2.5, summary.tst.actual_mean)
        self.assertAlmostEqual(2.5, summary.tst.predicted_mean)
        self.assertAlmostEqual(0.0, summary.tst.bias)
        self.assertAlmostEqual(0.5, summary.tst.mae)
        self.assertAlmostEqual(0.5, summary.tst.rmse)

        # WASO (AASM): actual=[1.0, 0.5], pred=[0.5, 1.0], diff=[-0.5, +0.5]
        self.assertAlmostEqual(0.75, summary.waso.actual_mean)
        self.assertAlmostEqual(0.75, summary.waso.predicted_mean)
        self.assertAlmostEqual(0.0, summary.waso.bias)
        self.assertAlmostEqual(0.5, summary.waso.mae)
        self.assertAlmostEqual(0.5, summary.waso.rmse)

        # SE (%): actual=[60.0, 50.0], pred=[70.0, 37.5], diff=[+10.0, -12.5]
        self.assertAlmostEqual(55.0, summary.se.actual_mean)
        self.assertAlmostEqual(53.75, summary.se.predicted_mean)
        self.assertAlmostEqual(-1.25, summary.se.bias)
        self.assertAlmostEqual(11.25, summary.se.mae)
        self.assertAlmostEqual(np.sqrt((10.0 ** 2 + 12.5 ** 2) / 2.0), summary.se.rmse)

    def test_summarize_all_thresholds_returns_fixed_and_four_tprs(self):
        raw_performances = self._build_two_subject_performances()
        summaries = SleepMetricsSummarizer.summarize_all_thresholds(raw_performances)

        self.assertEqual(5, len(summaries))
        self.assertEqual(
            ['Fixed (0.5)', 'TPR = 0.8', 'TPR = 0.9', 'TPR = 0.93', 'TPR = 0.95'],
            [s.threshold_label for s in summaries],
        )

    def test_three_class_input_is_not_mutated(self):
        three_class_probs = np.array([
            [0.8, 0.1, 0.1],
            [0.1, 0.7, 0.2],
            [0.7, 0.2, 0.1],
            [0.1, 0.2, 0.7],
        ])
        three_class_true = np.array([0, 1, 0, 2])
        rp = RawPerformance(true_labels=three_class_true.copy(), class_probabilities=three_class_probs.copy())

        summary = SleepMetricsSummarizer.summarize_for_fixed_threshold([rp], sleep_threshold=0.5)
        self.assertEqual(3, rp.class_probabilities.shape[1])
        self.assertTrue(np.array_equal(three_class_true, rp.true_labels))
        self.assertAlmostEqual(1.0, summary.tst.actual_mean)
        self.assertAlmostEqual(0.5, summary.waso.actual_mean)

    @mock.patch('source.analysis.tables.table_builder.print')
    def test_table_builder_exports_sleep_metrics_csv_and_tex(self, _mock_print):
        raw_performances = self._build_two_subject_performances()
        perf_dict = {
            tuple([FeatureType.count]): raw_performances,
            tuple([FeatureType.count, FeatureType.heart_rate, FeatureType.cosine]): raw_performances,
        }
        attributed_clf = AttributedClassifier(name='Logistic Regression', classifier=LogisticRegression())
        summary = ClassifierSummary(attributed_classifier=attributed_clf, performance_dictionary=perf_dict)

        with tempfile.TemporaryDirectory() as tmp_dir:
            tmp_path = Path(tmp_dir)
            with mock.patch('source.analysis.tables.table_builder.Constants.TABLE_FILE_PATH', tmp_path):
                csv_path, tex_path = TableBuilder.print_table_sleep_metrics(summary)
                comb_csv, comb_tex = TableBuilder.print_table_sleep_metrics_combined([summary])

                self.assertTrue(csv_path.exists())
                self.assertTrue(tex_path.exists())
                self.assertTrue(comb_csv.exists())
                self.assertTrue(comb_tex.exists())

                with open(csv_path, 'r', encoding='utf-8') as f:
                    rows = list(csv.DictReader(f))

                # 2 feature sets x 5 thresholds (1 fixed + 4 target_tpr) x 4 metrics (TIB, TST, WASO, SE) = 40 rows
                self.assertEqual(40, len(rows))
                self.assertEqual({'TIB', 'TST', 'WASO', 'SE'}, {r['metric'] for r in rows})
                self.assertEqual({'fixed', 'target_tpr'}, {r['threshold_mode'] for r in rows})

                tex_content = tex_path.read_text(encoding='utf-8')
                self.assertIn('strict AASM', tex_content)
                self.assertIn('TIB (min)', tex_content)
                self.assertIn('SE (\\%)', tex_content)
