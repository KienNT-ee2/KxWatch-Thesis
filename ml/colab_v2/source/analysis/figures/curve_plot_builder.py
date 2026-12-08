import math

import matplotlib.pyplot as plt
from matplotlib import font_manager
from PIL import Image

from source.analysis.classification.classifier_summary import ClassifierSummary
from source.analysis.performance.curve_performance_builder import CurvePerformanceBuilder
from source.analysis.performance.performance_summarizer import PerformanceSummarizer
from source.analysis.setup.feature_set_service import FeatureSetService
from source.constants import Constants


class CurvePlotBuilder:

    @staticmethod
    def tidy_plot():
        ax = plt.gca()
        ax.spines['top'].set_visible(False)
        ax.spines['right'].set_visible(False)
        ax.spines['bottom'].set_visible(True)
        ax.spines['left'].set_visible(True)
        ax.yaxis.set_ticks_position('left')
        ax.xaxis.set_ticks_position('bottom')

    @staticmethod
    def build_roc_plot(classifier_summary: ClassifierSummary, positive_class: int = 1):
        for feature_set in classifier_summary.performance_dictionary:
            raw_performances = classifier_summary.performance_dictionary[feature_set]
            roc_performance = CurvePerformanceBuilder.build_roc_from_raw(raw_performances, positive_class)

            legend_text = FeatureSetService.get_label(list(feature_set))
            plot_color = FeatureSetService.get_color(list(feature_set))

            plt.plot(
                roc_performance.false_positive_rates,
                roc_performance.true_positive_rates,
                label=legend_text,
                color=plot_color,
                linewidth=1.8,
            )

    @staticmethod
    def make_roc_sw(classifier_summary: ClassifierSummary, description: str = ''):
        Constants.ensure_output_dirs()
        plt.figure(figsize=(6.4, 4.8))
        CurvePlotBuilder.build_roc_plot(classifier_summary)
        CurvePlotBuilder.tidy_plot()
        CurvePlotBuilder.set_labels(
            classifier_summary.attributed_classifier,
            'Fraction of wake scored as sleep',
            'Fraction of sleep scored as sleep',
            legend_loc='lower right',
        )

        number_of_trials = len(next(iter(classifier_summary.performance_dictionary.values())))
        out_path = Constants.FIGURE_FILE_PATH.joinpath(
            f'{classifier_summary.attributed_classifier.name}_{number_of_trials}_{description}_sw_roc.png'
        )
        plt.tight_layout()
        plt.savefig(str(out_path), dpi=150)
        plt.close()

    @staticmethod
    def make_roc_one_vs_rest(classifier_summary: ClassifierSummary, description: str = ''):
        Constants.ensure_output_dirs()
        number_of_trials = len(next(iter(classifier_summary.performance_dictionary.values())))

        configs = [
            (0, 'Fraction of REM or NREM scored as wake', 'Fraction of wake scored as wake', 'ovr_wake_roc'),
            (1, 'Fraction of wake or REM scored as NREM', 'Fraction of NREM scored as NREM', 'ovr_nrem_roc'),
            (2, 'Fraction of wake or NREM scored as REM', 'Fraction of REM scored as REM', 'ovr_rem_roc'),
        ]
        for positive_class, xlabel, ylabel, suffix in configs:
            plt.figure(figsize=(6.4, 4.8))
            CurvePlotBuilder.build_roc_plot(classifier_summary, positive_class)
            CurvePlotBuilder.tidy_plot()
            CurvePlotBuilder.set_labels(
                classifier_summary.attributed_classifier, xlabel, ylabel, legend_loc='lower right'
            )
            out_path = Constants.FIGURE_FILE_PATH.joinpath(
                f'{classifier_summary.attributed_classifier.name}_{number_of_trials}_{description}_{suffix}.png'
            )
            plt.tight_layout()
            plt.savefig(str(out_path), dpi=150)
            plt.close()

    @staticmethod
    def build_pr_plot(classifier_summary: ClassifierSummary):
        for feature_set in classifier_summary.performance_dictionary:
            raw_performances = classifier_summary.performance_dictionary[feature_set]
            pr_performance = CurvePerformanceBuilder.build_precision_recall_from_raw(raw_performances)

            legend_text = FeatureSetService.get_label(list(feature_set))
            plot_color = FeatureSetService.get_color(list(feature_set))

            plt.plot(
                pr_performance.recalls,
                pr_performance.precisions,
                label=legend_text,
                color=plot_color,
                linewidth=1.8,
            )

    @staticmethod
    def make_pr_sw(classifier_summary: ClassifierSummary, description: str = ''):
        Constants.ensure_output_dirs()
        plt.figure(figsize=(6.4, 4.8))
        CurvePlotBuilder.build_pr_plot(classifier_summary)
        CurvePlotBuilder.tidy_plot()
        CurvePlotBuilder.set_labels(
            classifier_summary.attributed_classifier,
            'Fraction of wake scored as wake',
            'Fraction of predicted wake correct',
            legend_loc='upper right',
        )

        number_of_trials = len(next(iter(classifier_summary.performance_dictionary.values())))
        out_path = Constants.FIGURE_FILE_PATH.joinpath(
            f'{classifier_summary.attributed_classifier.name}_{number_of_trials}_{description}_sw_pr.png'
        )
        plt.tight_layout()
        plt.savefig(str(out_path), dpi=150)
        plt.close()

    @staticmethod
    def make_three_class_roc(classifier_summary: ClassifierSummary, description: str = ''):
        Constants.ensure_output_dirs()
        performance_dictionary = {}
        plt.figure(figsize=(6.4, 4.8))

        for feature_set in classifier_summary.performance_dictionary:
            raw_performances = classifier_summary.performance_dictionary[feature_set]
            sleep_wake_roc_performance, rem_roc_performance, nrem_roc_performance, three_class_performances = (
                CurvePerformanceBuilder.build_three_class_roc_with_binary_search(raw_performances)
            )

            performance_dictionary[feature_set] = PerformanceSummarizer.average_three_class(three_class_performances)

            legend_text = FeatureSetService.get_label(list(feature_set))
            plot_color = FeatureSetService.get_color(list(feature_set))

            plt.plot(
                sleep_wake_roc_performance.false_positive_rates,
                sleep_wake_roc_performance.true_positive_rates,
                label=legend_text,
                color=plot_color,
                linewidth=1.8,
            )
            plt.plot(
                nrem_roc_performance.false_positive_rates,
                nrem_roc_performance.true_positive_rates,
                color=plot_color,
                linestyle='--',
                linewidth=1.4,
            )
            plt.plot(
                rem_roc_performance.false_positive_rates,
                rem_roc_performance.true_positive_rates,
                color=plot_color,
                linestyle=':',
                linewidth=1.4,
            )

        CurvePlotBuilder.tidy_plot()
        CurvePlotBuilder.set_labels(
            classifier_summary.attributed_classifier,
            'Fraction of wake scored as REM or NREM',
            'Fraction of REM, NREM scored correctly',
            legend_loc='lower right',
        )

        number_of_trials = len(next(iter(classifier_summary.performance_dictionary.values())))
        out_path = Constants.FIGURE_FILE_PATH.joinpath(
            f'{classifier_summary.attributed_classifier.name}_{number_of_trials}_{description}_three_class_roc.png'
        )
        plt.tight_layout()
        plt.savefig(str(out_path), dpi=150)
        plt.close()

        return performance_dictionary

    @staticmethod
    def set_labels(attributed_classifier, x_label_text, y_label_text, legend_loc='lower right'):
        font_name = Constants.FONT_NAME
        font_size = 12
        legend_font = font_manager.FontProperties(family=font_name, style='normal', size=9)

        plt.legend(loc=legend_loc, frameon=True, framealpha=0.85, prop=legend_font)
        plt.xlabel(x_label_text, fontsize=font_size, fontname=font_name)
        plt.ylabel(y_label_text, fontsize=font_size, fontname=font_name)
        plt.title(attributed_classifier.name, fontsize=15, fontname=font_name, fontweight='bold')

    @staticmethod
    def combine_plots_as_grid(classifiers, number_of_trials: int, plot_extension: str):
        """
        Ghép biểu đồ của nhiều mô hình thành lưới linh hoạt:
        - 1 mô hình: 1x1
        - 2..4 mô hình: 2 cột (2x1 hoặc 2x2)
        - 5..6 mô hình (ví dụ khi có thêm HistGradientBoosting): 3 cột x 2 hàng
        """
        Constants.ensure_output_dirs()
        combined_filenames = [
            Constants.FIGURE_FILE_PATH.joinpath(
                f'{attributed_classifier.name}_{number_of_trials}_{plot_extension}.png'
            )
            for attributed_classifier in classifiers
        ]

        images = []
        try:
            for path in combined_filenames:
                with Image.open(path) as im:
                    images.append(im.convert('RGB'))

            if not images:
                return None

            n_images = len(images)
            ncols = 1 if n_images == 1 else (2 if n_images <= 4 else 3)
            nrows = math.ceil(n_images / ncols)

            max_width = max(im.size[0] for im in images)
            max_height = max(im.size[1] for im in images)

            new_image = Image.new('RGB', (ncols * max_width, nrows * max_height), 'white')
            for idx, im in enumerate(images):
                x_offset = (idx % ncols) * max_width
                y_offset = (idx // ncols) * max_height
                new_image.paste(im, (x_offset, y_offset))

            out_path = Constants.FIGURE_FILE_PATH.joinpath(f'figure_{number_of_trials}{plot_extension}.png')
            new_image.save(str(out_path))
            return out_path
        finally:
            for im in images:
                im.close()

    @staticmethod
    def combine_sw_and_three_class_plots(attributed_classifier, number_of_trials: int, plot_extension: str):
        Constants.ensure_output_dirs()
        combined_filenames = [
            Constants.FIGURE_FILE_PATH.joinpath(
                f'{attributed_classifier.name}_{number_of_trials}__{plot_extension}_sw_roc.png'
            ),
            Constants.FIGURE_FILE_PATH.joinpath(
                f'{attributed_classifier.name}_{number_of_trials}__{plot_extension}_three_class_roc.png'
            ),
        ]

        images = []
        try:
            for path in combined_filenames:
                with Image.open(path) as im:
                    images.append(im.convert('RGB'))

            max_width = max(im.size[0] for im in images)
            max_height = max(im.size[1] for im in images)

            new_image = Image.new('RGB', (2 * max_width, max_height), 'white')
            for idx, im in enumerate(images):
                new_image.paste(im, (idx * max_width, 0))

            out_path = Constants.FIGURE_FILE_PATH.joinpath(
                f'figure_{attributed_classifier.name}{number_of_trials}{plot_extension}_combined.png'
            )
            new_image.save(str(out_path))
            return out_path
        finally:
            for im in images:
                im.close()
