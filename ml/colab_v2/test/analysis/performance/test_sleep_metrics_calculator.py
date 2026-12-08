from unittest import TestCase
import numpy as np

from source.analysis.performance.sleep_metrics_calculator import SleepMetricsCalculator


class TestSleepMetricsCalculator(TestCase):

    def test_get_tib(self):
        labeled_night = np.array([0, 0, 1, 1, 1, 0])
        self.assertEqual(3.0, SleepMetricsCalculator.get_tib(labeled_night))
        self.assertEqual(0.0, SleepMetricsCalculator.get_tib(np.array([])))

    def test_get_tst(self):
        labeled_night = np.array([0, 0, 1, 1, 1])
        tst = SleepMetricsCalculator.get_tst(labeled_night)

        self.assertEqual(1.5, tst)

    def test_get_waso_strict_aasm(self):
        # Trailing wake after final sleep epoch is Final Wake, not WASO under strict AASM
        no_mid_wake = np.array([0, 0, 0, 0, 1, 2, 1, 0, 0, 0])
        self.assertEqual(0.0, SleepMetricsCalculator.get_wake_after_sleep_onset(no_mid_wake))
        self.assertEqual(1.5, SleepMetricsCalculator.get_final_wake_time(no_mid_wake))

        # 3 wake epochs strictly between first sleep (idx 3) and last sleep (idx 8)
        with_mid_wake = np.array([0, 0, 0, 1, 0, 2, 0, 0, 1, 0, 0])
        self.assertEqual(1.5, SleepMetricsCalculator.get_wake_after_sleep_onset(with_mid_wake))
        self.assertEqual(1.0, SleepMetricsCalculator.get_final_wake_time(with_mid_wake))

        # Verify exact AASM time conservation: TIB = SOL + TST + WASO + Final Wake
        metrics = SleepMetricsCalculator.calculate_all(with_mid_wake, strict_aasm=True)
        self.assertAlmostEqual(metrics.tib, metrics.sol + metrics.tst + metrics.waso + metrics.final_wake_time)

        # Edge cases: all wake & single sleep epoch
        self.assertEqual(0.0, SleepMetricsCalculator.get_wake_after_sleep_onset(np.array([0, 0, 0, 0])))
        self.assertEqual(0.0, SleepMetricsCalculator.get_wake_after_sleep_onset(np.array([0, 0, 1, 0, 0])))

    def test_get_waso_legacy_mode(self):
        labeled_night = np.array([0, 0, 0, 0, 1, 2, 1, 0, 0, 0])
        waso = SleepMetricsCalculator.get_wake_after_sleep_onset(labeled_night, strict_aasm=False)

        self.assertEqual(1.5, waso)

    def test_get_sleep_efficiency(self):
        labeled_night = np.array([0, 0, 1, 1, 2, 1, 2, 0, 1, 1])
        sleep_efficiency = SleepMetricsCalculator.get_sleep_efficiency(labeled_night)
        self.assertAlmostEqual(0.7, sleep_efficiency)
        self.assertAlmostEqual(70.0, SleepMetricsCalculator.get_sleep_efficiency(labeled_night, as_percent=True))
        self.assertEqual(0.0, SleepMetricsCalculator.get_sleep_efficiency(np.array([])))

    def test_get_sleep_onset_latency(self):
        labeled_night = np.array([0, 0, 0, 1, 2, 2, 1, 0, 1, 1])
        sleep_onset_latency = SleepMetricsCalculator.get_sleep_onset_latency(labeled_night)
        self.assertEqual(1.5, sleep_onset_latency)

    def test_2d_column_vector_input(self):
        labeled_night_2d = np.array([[0], [0], [1], [0], [1], [0]])
        metrics = SleepMetricsCalculator.calculate_all(labeled_night_2d, strict_aasm=True)
        self.assertEqual(3.0, metrics.tib)
        self.assertEqual(1.0, metrics.tst)
        self.assertEqual(1.0, metrics.sol)
        self.assertEqual(0.5, metrics.waso)
        self.assertEqual(0.5, metrics.final_wake_time)
        self.assertAlmostEqual(100.0 / 3.0, metrics.sleep_efficiency_percent)

    def test_time_in_rem(self):
        labeled_night = np.array([0, 0, 0, 1, 2, 2, 1, 0, 1, 1])
        time_in_rem = SleepMetricsCalculator.get_time_in_rem(labeled_night)
        self.assertEqual(1, time_in_rem)

    def test_time_in_nrem(self):
        labeled_night = np.array([0, 0, 0, 1, 2, 2, 1, 0, 0, 1])
        time_in_nrem = SleepMetricsCalculator.get_time_in_nrem(labeled_night)
        self.assertEqual(1.5, time_in_nrem)
