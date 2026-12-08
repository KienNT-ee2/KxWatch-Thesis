from pathlib import Path

import matplotlib.pyplot as plt
import numpy as np
from matplotlib import font_manager
from PIL import Image, ImageDraw, ImageFont

from source.analysis.classification.classifier_summary import ClassifierSummary
from source.analysis.performance.performance_builder import PerformanceBuilder
from source.analysis.performance.performance_summarizer import PerformanceSummarizer
from source.analysis.performance.sleep_metrics_calculator import SleepMetricsCalculator
from source.analysis.setup.feature_set_service import FeatureSetService
from source.constants import Constants


class PerformancePlotBuilder:

    @staticmethod
    def _load_pil_font(size: int = 75):
        """
        Tự động tìm font TrueType khả dụng trên Linux/Colab, Windows và macOS;
        nếu không có thì fallback an toàn về font mặc định của Pillow.
        """
        candidates = [
            '/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf',
            '/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf',
            'C:/Windows/Fonts/arial.ttf',
            'C:/Windows/Fonts/segoeui.ttf',
            '/Library/Fonts/Arial Unicode.ttf',
            '/System/Library/Fonts/Helvetica.ttc',
        ]
        for font_path in candidates:
            if Path(font_path).is_file():
                try:
                    return ImageFont.truetype(font_path, size)
                except OSError:
                    continue
        try:
            # Tìm qua matplotlib font_manager (luôn đi kèm DejaVuSans trong wheel matplotlib)
            dejavu_path = font_manager.findfont('DejaVu Sans', fallback_to_default=True)
            if dejavu_path and Path(dejavu_path).is_file():
                return ImageFont.truetype(dejavu_path, size)
        except Exception:
            pass
        return ImageFont.load_default()

    @staticmethod
    def make_histogram_with_thresholds(classifier_summary: ClassifierSummary):
        Constants.ensure_output_dirs()
        font_name = Constants.FONT_NAME

        for feature_set in classifier_summary.performance_dictionary:
            raw_performances = classifier_summary.performance_dictionary[feature_set]

            number_of_thresholds = 4
            number_of_subjects = len(raw_performances)
            fig, ax = plt.subplots(nrows=number_of_thresholds, ncols=2, figsize=(8, 8), sharex=True, sharey=True)

            all_accuracies = np.zeros((number_of_subjects, number_of_thresholds))
            all_wake_correct_fractions = np.zeros((number_of_subjects, number_of_thresholds))

            for subject_index in range(number_of_subjects):
                _, performance_summary = PerformanceSummarizer.summarize_thresholds([raw_performances[subject_index]])

                for threshold_index in range(number_of_thresholds):
                    all_accuracies[subject_index, threshold_index] = performance_summary[threshold_index].accuracy
                    all_wake_correct_fractions[subject_index, threshold_index] = (
                        performance_summary[threshold_index].wake_correct
                    )

            dt = 0.02
            font_size = 14
            bins = np.arange(0, 1 + dt, dt)

            for row_count, row in enumerate(ax):
                row[0].hist(all_accuracies[:, row_count].tolist(), bins=bins, color='skyblue', ec='skyblue')
                row[1].hist(
                    all_wake_correct_fractions[:, row_count].tolist(),
                    bins=bins,
                    color='lightsalmon',
                    ec='lightsalmon',
                )

                if row_count == number_of_thresholds - 1:
                    row[0].set_xlabel('Accuracy', fontsize=font_size, fontname=font_name)
                    row[1].set_xlabel('Wake correct', fontsize=font_size, fontname=font_name)
                    row[0].set_ylabel('Count', fontsize=font_size, fontname=font_name)
                row[0].set_xlim((0, 1))
                row[1].set_xlim((0, 1))

            file_save_path = Constants.FIGURE_FILE_PATH.joinpath(
                f'{FeatureSetService.get_label(list(feature_set))}_{classifier_summary.attributed_classifier.name}'
                '_histograms_with_thresholds.png'
            )

            plt.tight_layout()
            plt.savefig(str(file_save_path), dpi=300)
            plt.close(fig)

            with Image.open(file_save_path) as image:
                width, height = image.size
                scale_factor = 0.3
                new_image = Image.new('RGB', (int((1 + scale_factor) * width), height), 'white')
                new_image.paste(image, (int(scale_factor * width), 0))
                draw = ImageDraw.Draw(new_image)
                font = PerformancePlotBuilder._load_pil_font(75)

                draw.text((int(scale_factor * width / 3), int((height * 0.9) * 0.125)), 'TPR = 0.8', (0, 0, 0), font=font)
                draw.text((int(scale_factor * width / 3), int(height * 0.9 * 0.375)), 'TPR = 0.9', (0, 0, 0), font=font)
                draw.text((int(scale_factor * width / 3), int(height * 0.9 * 0.625)), 'TPR = 0.93', (0, 0, 0), font=font)
                draw.text((int(scale_factor * width / 3), int(height * 0.9 * 0.875)), 'TPR = 0.95', (0, 0, 0), font=font)

                out_path = Constants.FIGURE_FILE_PATH.joinpath('figure_threshold_histogram.png')
                new_image.save(str(out_path))

    @staticmethod
    def make_single_threshold_histograms(classifier_summary: ClassifierSummary, description: str = ''):
        Constants.ensure_output_dirs()
        font_name = Constants.FONT_NAME
        font_size = 13

        sleep_threshold = 1 - Constants.WAKE_THRESHOLD
        for feature_set in classifier_summary.performance_dictionary:
            raw_performances = classifier_summary.performance_dictionary[feature_set]
            performances = PerformanceSummarizer.apply_single_threshold(
                raw_performances, sleep_threshold=sleep_threshold
            )
            number_of_subjects = len(performances)

            fig, ax = plt.subplots(nrows=2, ncols=2, figsize=(8, 8))
            all_accuracies = np.array([p.accuracy for p in performances])
            all_fraction_wake_correct = np.array([p.wake_correct for p in performances])
            all_fraction_sleep_correct = np.array([p.sleep_correct for p in performances])
            all_kappas = np.array([p.kappa for p in performances])

            dt = 0.02
            bins = np.arange(0, 1 + dt, dt)

            ax[0, 0].hist(all_accuracies, bins=bins, color='skyblue', ec='skyblue')
            ax[0, 0].set_xlabel('Accuracy', fontsize=font_size, fontname=font_name)
            ax[0, 0].set_ylabel('Count', fontsize=font_size, fontname=font_name)
            ax[0, 0].set_xlim((0, 1))

            ax[0, 1].hist(all_kappas, bins=bins, color='skyblue', ec='skyblue')
            ax[0, 1].set_xlabel("Cohen's Kappa", fontsize=font_size, fontname=font_name)
            ax[0, 1].set_xlim((0, 1))

            ax[1, 0].hist(all_fraction_wake_correct, bins=bins, color='skyblue', ec='skyblue')
            ax[1, 0].set_xlabel('Fraction wake correct (specificity)', fontsize=font_size, fontname=font_name)
            ax[1, 0].set_ylabel('Count', fontsize=font_size, fontname=font_name)
            ax[1, 0].set_xlim((0, 1))

            ax[1, 1].hist(all_fraction_sleep_correct, bins=bins, color='skyblue', ec='skyblue')
            ax[1, 1].set_xlabel('Fraction sleep correct (sensitivity)', fontsize=font_size, fontname=font_name)
            ax[1, 1].set_xlim((0, 1))

            plt.tight_layout()
            out_path = Constants.FIGURE_FILE_PATH.joinpath(
                f'figure_{classifier_summary.attributed_classifier.name}_{description}_single_threshold_histograms.png'
            )
            plt.savefig(str(out_path), dpi=300)
            plt.close(fig)

    @staticmethod
    def make_bland_altman(classifier_summary: ClassifierSummary, description: str = ''):
        Constants.ensure_output_dirs()
        fig, ax = plt.subplots(nrows=3, ncols=2, figsize=(9, 8.5))

        wake_threshold = Constants.WAKE_THRESHOLD
        rem_threshold = Constants.REM_THRESHOLD
        legend_font = font_manager.FontProperties(family=Constants.FONT_NAME, style='normal', size=9)

        for feature_set in classifier_summary.performance_dictionary:
            raw_performances = classifier_summary.performance_dictionary[feature_set]
            plot_color = FeatureSetService.get_color(list(feature_set))
            feature_label = FeatureSetService.get_label(list(feature_set))

            for subject_index, raw_performance in enumerate(raw_performances):
                true_labels = raw_performance.true_labels
                predicted_labels = PerformanceBuilder.apply_threshold_three_class(
                    raw_performance, wake_threshold, rem_threshold
                )

                actual_sol = SleepMetricsCalculator.get_sleep_onset_latency(true_labels)
                predicted_sol = SleepMetricsCalculator.get_sleep_onset_latency(predicted_labels)
                ax[0, 0].scatter(actual_sol, actual_sol - predicted_sol, color=plot_color, alpha=0.8)
                ax[0, 0].set_xlabel('SOL (min)')
                ax[0, 0].set_ylabel('Difference in SOL')

                actual_waso = SleepMetricsCalculator.get_wake_after_sleep_onset(true_labels)
                predicted_waso = SleepMetricsCalculator.get_wake_after_sleep_onset(predicted_labels)
                ax[0, 1].scatter(actual_waso, actual_waso - predicted_waso, color=plot_color, alpha=0.8)
                ax[0, 1].set_xlabel('WASO (min)')
                ax[0, 1].set_ylabel('Difference in WASO')

                actual_tst = SleepMetricsCalculator.get_tst(true_labels)
                predicted_tst = SleepMetricsCalculator.get_tst(predicted_labels)
                ax[1, 0].scatter(actual_tst, actual_tst - predicted_tst, color=plot_color, alpha=0.8)
                ax[1, 0].set_xlabel('TST (min)')
                ax[1, 0].set_ylabel('Difference in TST')

                actual_se = SleepMetricsCalculator.get_sleep_efficiency(true_labels)
                predicted_se = SleepMetricsCalculator.get_sleep_efficiency(predicted_labels)
                ax[1, 1].scatter(actual_se, actual_se - predicted_se, color=plot_color, alpha=0.8)
                ax[1, 1].set_xlabel('Sleep efficiency')
                ax[1, 1].set_ylabel('Difference in sleep efficiency')

                actual_rem = SleepMetricsCalculator.get_time_in_rem(true_labels)
                predicted_rem = SleepMetricsCalculator.get_time_in_rem(predicted_labels)
                ax[2, 0].scatter(actual_rem, actual_rem - predicted_rem, color=plot_color, alpha=0.8)
                ax[2, 0].set_xlabel('Time in REM (min)')
                ax[2, 0].set_ylabel('Difference in time in REM')

                actual_nrem = SleepMetricsCalculator.get_time_in_nrem(true_labels)
                predicted_nrem = SleepMetricsCalculator.get_time_in_nrem(predicted_labels)
                ax[2, 1].set_xlabel('Time in NREM (min)')
                ax[2, 1].set_ylabel('Difference in time in NREM')
                if subject_index == 0:
                    ax[2, 1].scatter(
                        actual_nrem,
                        actual_nrem - predicted_nrem,
                        color=plot_color,
                        alpha=0.8,
                        label=feature_label,
                    )
                    ax[2, 1].legend(bbox_to_anchor=(1.04, 1), loc='upper left', borderaxespad=0, prop=legend_font)
                else:
                    ax[2, 1].scatter(actual_nrem, actual_nrem - predicted_nrem, color=plot_color, alpha=0.8)

        plt.tight_layout()
        out_path = Constants.FIGURE_FILE_PATH.joinpath(
            f'figure_{classifier_summary.attributed_classifier.name}_{description}_bland_altman.png'
        )
        plt.savefig(str(out_path), dpi=300)
        plt.close(fig)
