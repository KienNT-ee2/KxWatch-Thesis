import csv

from source.analysis.performance.performance_summarizer import PerformanceSummarizer
from source.analysis.performance.raw_performance import RawPerformance
from source.analysis.performance.sleep_metrics_summarizer import SleepMetricsSummarizer
from source.analysis.setup.feature_set_service import FeatureSetService
from source.analysis.setup.feature_type import FeatureType
from source.constants import Constants


class TableBuilder(object):

    @staticmethod
    def _ensure_table_dir():
        Constants.TABLE_FILE_PATH.mkdir(parents=True, exist_ok=True)
        return Constants.TABLE_FILE_PATH

    @staticmethod
    def _resolve_dataset_caption(description: str) -> str:
        desc_low = (description or '').lower()
        if 'aw_to_dreamt' in desc_low:
            return 'Apple Watch to DREAMT cross-dataset evaluation'
        if 'dreamt_tier1' in desc_low:
            return 'DREAMT dataset (KxWatch Tier 1 ACC-first multimodal features)'
        if 'dreamt' in desc_low:
            return 'DREAMT dataset (Empatica E4, clinical PSG)'
        if 'mesa' in desc_low:
            return 'MESA dataset'
        return 'Apple Watch (PPG, MEMS) dataset'

    @staticmethod
    def print_table_sw(classifier_summary, description=''):
        performance_dictionary = classifier_summary.performance_dictionary
        attributed_classifier = classifier_summary.attributed_classifier
        dataset_label = TableBuilder._resolve_dataset_caption(description)

        latex_lines = []
        csv_rows = []

        frontmatter = '\\begin{table}  \\caption{Sleep/wake differentiation performance by ' \
                      + attributed_classifier.name \
                      + f' across different feature inputs in the {dataset_label}' + '} ' \
                        '\\begin{tabular}{l*{5}{c}} & Accuracy & Wake correct (specificity) ' \
                        '& Sleep correct (sensitivity) & $\\kappa$ & AUC \\\\ '

        latex_lines.append(frontmatter)

        for feature_set in performance_dictionary:
            raw_performances: [RawPerformance] = performance_dictionary[feature_set]
            feature_label = FeatureSetService.get_label(list(feature_set))

            latex_lines.append('\\hline ' + feature_label + ' &')

            true_positive_thresholds, performance_summaries = PerformanceSummarizer.summarize_thresholds(
                raw_performances)

            for true_positive_threshold, performance in zip(true_positive_thresholds, performance_summaries):
                acc = round(performance.accuracy, 3)
                wake_corr = round(performance.wake_correct, 3)
                sleep_corr = round(performance.sleep_correct, 3)
                kappa = round(performance.kappa, 3)
                auc_val = round(performance.auc, 3)

                csv_rows.append({
                    'classifier': attributed_classifier.name,
                    'feature_set': feature_label,
                    'target_tpr': true_positive_threshold,
                    'accuracy': acc,
                    'wake_correct_specificity': wake_corr,
                    'sleep_correct_sensitivity': sleep_corr,
                    'kappa': kappa,
                    'auc': auc_val,
                })

                if true_positive_threshold == 0.8:
                    latex_lines.append(
                        f'{acc} & {wake_corr} & {sleep_corr} & {kappa} & {auc_val}  \\\\'
                    )
                else:
                    latex_lines.append(
                        f'& {acc} & {wake_corr} & {sleep_corr} & {kappa} &   \\\\'
                    )

        backmatter = '\\hline \\end{tabular}  \\label{tab:' + \
                     attributed_classifier.name[0:4] + \
                     'params} \\small \\vspace{.2cm} ' \
                     '\\caption*{Fraction of wake correct, fraction of sleep correct, accuracy, ' \
                     '$\\kappa$, and AUC for sleep-wake predictions of ' + attributed_classifier.name + \
                     ' with use of motion, HR, clock proxy, or combination of features. PPG, ' \
                     'photoplethysmography; MEMS, microelectromechanical systems; HR, heart rate; ' \
                     'AUC, area under the curve.} \\end{table}'

        latex_lines.append(backmatter)

        # 1. In ra màn hình như cũ
        table_text = '\n'.join(latex_lines)
        print(table_text)

        # 2. Tự động lưu ra file .tex và .csv trong outputs/tables/
        table_dir = TableBuilder._ensure_table_dir()
        number_of_trials = len(next(iter(performance_dictionary.values()))) if performance_dictionary else 0
        safe_name = attributed_classifier.name.replace(' ', '_')
        base_filename = f'{safe_name}_{number_of_trials}{description}_sw_table'

        tex_path = table_dir.joinpath(base_filename + '.tex')
        tex_path.write_text(table_text + '\n', encoding='utf-8')

        csv_path = table_dir.joinpath(base_filename + '.csv')
        if csv_rows:
            with open(csv_path, 'w', newline='', encoding='utf-8') as f:
                writer = csv.DictWriter(f, fieldnames=list(csv_rows[0].keys()))
                writer.writeheader()
                writer.writerows(csv_rows)

        if Constants.VERBOSE:
            print(f'Saved table to: {csv_path} and {tex_path}')

    @staticmethod
    def print_table_three_class(classifier_summaries, description=''):
        latex_lines = []
        csv_rows = []

        frontmatter = '\\begin{tabular}{l | l | c | c | c | c | c } & & Wake Correct & NREM' \
                      ' Correct & REM Correct & Best accuracy & $\\kappa$ \\'

        latex_lines.append(frontmatter)

        for classifier_summary in classifier_summaries:
            performance_dictionary = classifier_summary.performance_dictionary
            attributed_classifier = classifier_summary.attributed_classifier

            for feat_idx, feature_set in enumerate(performance_dictionary):
                feature_label = FeatureSetService.get_label(list(feature_set))

                if feat_idx == 0:
                    latex_lines.append('\\hline ' + attributed_classifier.name + ' & ' + feature_label + ' & ')
                else:
                    latex_lines.append(' & ' + feature_label + ' & ')

                summary = performance_dictionary[feature_set]
                wake_corr = round(summary.wake_correct, 3)
                nrem_corr = round(summary.nrem_correct, 3)
                rem_corr = round(summary.rem_correct, 3)
                acc = round(summary.accuracy, 3)
                kappa = round(summary.kappa, 3)

                csv_rows.append({
                    'classifier': attributed_classifier.name,
                    'feature_set': feature_label,
                    'wake_correct': wake_corr,
                    'nrem_correct': nrem_corr,
                    'rem_correct': rem_corr,
                    'best_accuracy': acc,
                    'kappa': kappa,
                })

                latex_lines.append(f'{wake_corr} & {nrem_corr} & {rem_corr} & {acc} & {kappa}\\\\')

        backmatter = '\\end{tabular}  \\label{tab:REM_params} \\small \\vspace{.2cm}'
        latex_lines.append(backmatter)

        # 1. In ra màn hình như cũ
        table_text = '\n'.join(latex_lines)
        print(table_text)

        # 2. Tự động lưu ra file .tex và .csv trong outputs/tables/
        table_dir = TableBuilder._ensure_table_dir()
        base_filename = f'three_class{description}_table'

        tex_path = table_dir.joinpath(base_filename + '.tex')
        tex_path.write_text(table_text + '\n', encoding='utf-8')

        csv_path = table_dir.joinpath(base_filename + '.csv')
        if csv_rows:
            with open(csv_path, 'w', newline='', encoding='utf-8') as f:
                writer = csv.DictWriter(f, fieldnames=list(csv_rows[0].keys()))
                writer.writeheader()
                writer.writerows(csv_rows)

        if Constants.VERBOSE:
            print(f'Saved table to: {csv_path} and {tex_path}')

    @staticmethod
    def _format_signed(value):
        rounded = round(value, 2)
        if rounded == 0:
            return '0.00'
        return f'{rounded:+.2f}'

    @staticmethod
    def _build_sleep_metrics_rows(classifier_summary, include_classifier_col=False,
                                  include_fixed=True, include_target_tprs=True,
                                  fixed_sleep_threshold=None, target_tprs=None,
                                  strict_aasm=True):
        performance_dictionary = classifier_summary.performance_dictionary
        attributed_classifier = classifier_summary.attributed_classifier

        csv_rows = []
        latex_lines = []

        for feature_idx, feature_set in enumerate(performance_dictionary):
            raw_performances: [RawPerformance] = performance_dictionary[feature_set]
            feature_label = FeatureSetService.get_label(list(feature_set))

            threshold_summaries = SleepMetricsSummarizer.summarize_all_thresholds(
                raw_performances,
                fixed_sleep_threshold=fixed_sleep_threshold,
                target_tprs=target_tprs,
                include_fixed=include_fixed,
                include_target_tprs=include_target_tprs,
                strict_aasm=strict_aasm,
            )

            for th_idx, threshold_summary in enumerate(threshold_summaries):
                for metric_idx, stat in enumerate(threshold_summary.as_list()):
                    actual_mean = round(stat.actual_mean, 2)
                    actual_sd = round(stat.actual_sd, 2)
                    pred_mean = round(stat.predicted_mean, 2)
                    pred_sd = round(stat.predicted_sd, 2)
                    bias = round(stat.bias, 2)
                    bias_sd = round(stat.bias_sd, 2)
                    mae = round(stat.mae, 2)
                    rmse = round(stat.rmse, 2)

                    csv_rows.append({
                        'classifier': attributed_classifier.name,
                        'feature_set': feature_label,
                        'threshold_mode': threshold_summary.threshold_mode,
                        'threshold_value': threshold_summary.threshold_value,
                        'threshold_label': threshold_summary.threshold_label,
                        'metric': stat.metric_name,
                        'unit': stat.unit,
                        'actual_mean': actual_mean,
                        'actual_sd': actual_sd,
                        'predicted_mean': pred_mean,
                        'predicted_sd': pred_sd,
                        'bias': bias,
                        'bias_sd': bias_sd,
                        'mae': mae,
                        'rmse': rmse,
                    })

                    latex_unit = '\\%' if stat.unit == '%' else stat.unit
                    metric_display = f'{stat.metric_name} ({latex_unit})'
                    actual_str = f'{actual_mean:.2f} $\\pm$ {actual_sd:.2f}'
                    pred_str = f'{pred_mean:.2f} $\\pm$ {pred_sd:.2f}'
                    bias_str = TableBuilder._format_signed(bias)

                    prefix_hline = '\\hline ' if (th_idx == 0 and metric_idx == 0) else ''
                    feat_col = feature_label if (th_idx == 0 and metric_idx == 0) else ''
                    th_col = threshold_summary.threshold_label if metric_idx == 0 else ''

                    if include_classifier_col:
                        clf_col = attributed_classifier.name if (
                            feature_idx == 0 and th_idx == 0 and metric_idx == 0
                        ) else ''
                        latex_lines.append(
                            f'{prefix_hline}{clf_col} & {feat_col} & {th_col} & {metric_display} & '
                            f'{actual_str} & {pred_str} & {bias_str} & {mae:.2f} & {rmse:.2f} \\\\'
                        )
                    else:
                        latex_lines.append(
                            f'{prefix_hline}{feat_col} & {th_col} & {metric_display} & '
                            f'{actual_str} & {pred_str} & {bias_str} & {mae:.2f} & {rmse:.2f} \\\\'
                        )

        return csv_rows, latex_lines

    @staticmethod
    def print_table_sleep_metrics(classifier_summary, description='',
                                  include_fixed=True, include_target_tprs=True,
                                  fixed_sleep_threshold=None, target_tprs=None,
                                  strict_aasm=True):
        """
        Xuất bảng tổng hợp TST, TIB, WASO (AASM) và SE (Mean, SD, Bias, MAE, RMSE)
        cho 1 mô hình (đánh giá theo từng đêm LOSO) ra màn hình, file .tex và .csv.
        """
        performance_dictionary = classifier_summary.performance_dictionary
        attributed_classifier = classifier_summary.attributed_classifier
        number_of_subjects = len(next(iter(performance_dictionary.values()))) if performance_dictionary else 0

        csv_rows, body_lines = TableBuilder._build_sleep_metrics_rows(
            classifier_summary,
            include_classifier_col=False,
            include_fixed=include_fixed,
            include_target_tprs=include_target_tprs,
            fixed_sleep_threshold=fixed_sleep_threshold,
            target_tprs=target_tprs,
            strict_aasm=strict_aasm,
        )

        waso_note = (
            'WASO follows strict AASM definition (wake strictly between first and last sleep epoch).'
            if strict_aasm
            else 'WASO includes all wake epochs after first sleep onset.'
        )

        dataset_label = TableBuilder._resolve_dataset_caption(description)
        frontmatter = (
            '\\begin{table} \\caption{Sleep macro-architecture metrics (TIB, TST, WASO, SE) for '
            + attributed_classifier.name
            + f' across feature sets and thresholds on {dataset_label} (per-night, n = {number_of_subjects})'
            + '} \\begin{tabular}{lllccccc} '
            'Feature Set & Threshold & Metric & Actual (Mean $\\pm$ SD) & Predicted (Mean $\\pm$ SD) '
            '& Bias & MAE & RMSE \\\\'
        )
        backmatter = (
            '\\hline \\end{tabular} \\label{tab:'
            + attributed_classifier.name[0:4]
            + 'sleepmetrics} \\small \\vspace{.2cm} '
            '\\caption*{TIB, time in bed (min); TST, total sleep time (min); WASO, wake after sleep onset (min); '
            'SE, sleep efficiency (\\%). Bias = Mean(Predicted - Actual). '
            + waso_note
            + '} \\end{table}'
        )

        latex_lines = [frontmatter] + body_lines + [backmatter]
        table_text = '\n'.join(latex_lines)
        print(table_text)

        table_dir = TableBuilder._ensure_table_dir()
        safe_name = attributed_classifier.name.replace(' ', '_')
        base_filename = f'{safe_name}_{number_of_subjects}{description}_sleep_metrics_table'

        tex_path = table_dir.joinpath(base_filename + '.tex')
        tex_path.write_text(table_text + '\n', encoding='utf-8')

        csv_path = table_dir.joinpath(base_filename + '.csv')
        if csv_rows:
            with open(csv_path, 'w', newline='', encoding='utf-8') as f:
                writer = csv.DictWriter(f, fieldnames=list(csv_rows[0].keys()))
                writer.writeheader()
                writer.writerows(csv_rows)

        if Constants.VERBOSE:
            print(f'Saved sleep metrics table to: {csv_path} and {tex_path}')

        return csv_path, tex_path

    @staticmethod
    def print_table_sleep_metrics_combined(classifier_summaries, description='',
                                           include_fixed=True, include_target_tprs=True,
                                           fixed_sleep_threshold=None, target_tprs=None,
                                           strict_aasm=True):
        """
        Xuất bảng tổng hợp chung TST, TIB, WASO (AASM) và SE cho tất cả các mô hình
        ra màn hình, file .tex và .csv.
        """
        all_csv_rows = []
        all_body_lines = []
        number_of_subjects = 0

        for classifier_summary in classifier_summaries:
            perf_dict = classifier_summary.performance_dictionary
            if perf_dict and number_of_subjects == 0:
                number_of_subjects = len(next(iter(perf_dict.values())))

            csv_rows, body_lines = TableBuilder._build_sleep_metrics_rows(
                classifier_summary,
                include_classifier_col=True,
                include_fixed=include_fixed,
                include_target_tprs=include_target_tprs,
                fixed_sleep_threshold=fixed_sleep_threshold,
                target_tprs=target_tprs,
                strict_aasm=strict_aasm,
            )
            all_csv_rows.extend(csv_rows)
            all_body_lines.extend(body_lines)

        waso_note = (
            'WASO follows strict AASM definition (wake strictly between first and last sleep epoch).'
            if strict_aasm
            else 'WASO includes all wake epochs after first sleep onset.'
        )

        dataset_label = TableBuilder._resolve_dataset_caption(description)
        frontmatter = (
            '\\begin{table} \\caption{Combined sleep macro-architecture metrics (TIB, TST, WASO, SE) '
            f'across classifiers, feature sets, and thresholds on {dataset_label} (per-night, n = {number_of_subjects})'
            + '} \\begin{tabular}{llllccccc} '
            'Classifier & Feature Set & Threshold & Metric & Actual (Mean $\\pm$ SD) & Predicted (Mean $\\pm$ SD) '
            '& Bias & MAE & RMSE \\\\'
        )
        backmatter = (
            '\\hline \\end{tabular} \\label{tab:all_sleepmetrics} \\small \\vspace{.2cm} '
            '\\caption*{TIB, time in bed (min); TST, total sleep time (min); WASO, wake after sleep onset (min); '
            'SE, sleep efficiency (\\%). Bias = Mean(Predicted - Actual). '
            + waso_note
            + '} \\end{table}'
        )

        latex_lines = [frontmatter] + all_body_lines + [backmatter]
        table_text = '\n'.join(latex_lines)
        print(table_text)

        table_dir = TableBuilder._ensure_table_dir()
        base_filename = f'all_classifiers_{number_of_subjects}{description}_sleep_metrics_table'

        tex_path = table_dir.joinpath(base_filename + '.tex')
        tex_path.write_text(table_text + '\n', encoding='utf-8')

        csv_path = table_dir.joinpath(base_filename + '.csv')
        if all_csv_rows:
            with open(csv_path, 'w', newline='', encoding='utf-8') as f:
                writer = csv.DictWriter(f, fieldnames=list(all_csv_rows[0].keys()))
                writer.writeheader()
                writer.writerows(all_csv_rows)

        if Constants.VERBOSE:
            print(f'Saved combined sleep metrics table to: {csv_path} and {tex_path}')

        return csv_path, tex_path
