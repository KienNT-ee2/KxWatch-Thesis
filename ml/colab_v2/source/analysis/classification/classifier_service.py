import os
import time
from functools import partial
from multiprocessing import Pool
from typing import Optional

import numpy as np
from sklearn.base import clone
from sklearn.pipeline import Pipeline
from sklearn.utils import class_weight

from source.analysis.classification.classifier_input_builder import ClassifierInputBuilder
from source.analysis.classification.parameter_search import ParameterSearch
from source.analysis.performance.raw_performance import RawPerformance
from source.constants import Constants


class ClassifierService:

    @staticmethod
    def run_sw(data_splits, classifier, subject_dictionary, feature_set):
        return ClassifierService.run_in_parallel(
            ClassifierService.run_single_data_split_sw,
            data_splits,
            classifier,
            subject_dictionary,
            feature_set,
        )

    @staticmethod
    def run_three_class(data_splits, classifier, subject_dictionary, feature_set):
        return ClassifierService.run_in_parallel(
            ClassifierService.run_single_data_split_three_class,
            data_splits,
            classifier,
            subject_dictionary,
            feature_set,
        )

    @staticmethod
    def run_three_class_with_loaded_model(data_splits, classifier, subject_dictionary, feature_set):
        raw_performances = []
        fitted_classifier = None

        for ind, data_split in enumerate(data_splits):
            if ind == 0:
                training_x, training_y, training_groups = ClassifierInputBuilder.get_three_class_inputs_with_groups(
                    data_split.training_set,
                    subject_dictionary=subject_dictionary,
                    feature_set=feature_set,
                )
                fitted_classifier = ClassifierService.train_classifier(
                    training_x, training_y, classifier, 'neg_log_loss', groups=training_groups
                )

            testing_x, testing_y = ClassifierInputBuilder.get_three_class_inputs(
                data_split.testing_set,
                subject_dictionary=subject_dictionary,
                feature_set=feature_set,
            )
            class_probabilities = fitted_classifier.predict_proba(testing_x)
            raw_performances.append(RawPerformance(true_labels=testing_y, class_probabilities=class_probabilities))

        return raw_performances

    @staticmethod
    def run_in_parallel(function, data_splits, classifier, subject_dictionary, feature_set):
        # Khóa 1 luồng BLAS/OpenMP cho từng worker để tránh nghẽn CPU trên cả local lẫn Colab
        os.environ.setdefault('OMP_NUM_THREADS', '1')
        os.environ.setdefault('OPENBLAS_NUM_THREADS', '1')
        os.environ.setdefault('MKL_NUM_THREADS', '1')
        os.environ.setdefault('NUMEXPR_NUM_THREADS', '1')

        num_workers = Constants.get_num_workers()
        single_run_wrapper = partial(
            function,
            attributed_classifier=classifier,
            subject_dictionary=subject_dictionary,
            feature_set=feature_set,
        )

        # Tránh chi phí khởi tạo Pool khi chỉ có 1 split (ví dụ cross-dataset) hoặc 1 worker
        if len(data_splits) <= 1 or num_workers <= 1:
            return [single_run_wrapper(split) for split in data_splits]

        with Pool(min(num_workers, len(data_splits))) as pool:
            results = pool.map(single_run_wrapper, data_splits)

        return results

    @staticmethod
    def run_single_data_split_sw(data_split, attributed_classifier, subject_dictionary, feature_set):
        training_x, training_y, training_groups = ClassifierInputBuilder.get_sleep_wake_inputs_with_groups(
            data_split.training_set,
            subject_dictionary=subject_dictionary,
            feature_set=feature_set,
        )
        testing_x, testing_y = ClassifierInputBuilder.get_sleep_wake_inputs(
            data_split.testing_set,
            subject_dictionary=subject_dictionary,
            feature_set=feature_set,
        )

        return ClassifierService.run_single_data_split(
            training_x,
            training_y,
            testing_x,
            testing_y,
            attributed_classifier,
            scoring='roc_auc',
            training_groups=training_groups,
        )

    @staticmethod
    def run_single_data_split_three_class(data_split, attributed_classifier, subject_dictionary, feature_set):
        training_x, training_y, training_groups = ClassifierInputBuilder.get_three_class_inputs_with_groups(
            data_split.training_set,
            subject_dictionary=subject_dictionary,
            feature_set=feature_set,
        )
        testing_x, testing_y = ClassifierInputBuilder.get_three_class_inputs(
            data_split.testing_set,
            subject_dictionary=subject_dictionary,
            feature_set=feature_set,
        )

        return ClassifierService.run_single_data_split(
            training_x,
            training_y,
            testing_x,
            testing_y,
            attributed_classifier,
            scoring='neg_log_loss',
            training_groups=training_groups,
        )

    @staticmethod
    def run_single_data_split(
        training_x,
        training_y,
        testing_x,
        testing_y,
        attributed_classifier,
        scoring: str = 'roc_auc',
        training_groups: Optional[np.ndarray] = None,
    ):
        start_time = time.time()

        fitted_classifier = ClassifierService.train_classifier(
            training_x, training_y, attributed_classifier, scoring, groups=training_groups
        )
        class_probabilities = fitted_classifier.predict_proba(testing_x)

        raw_performance = RawPerformance(true_labels=testing_y, class_probabilities=class_probabilities)

        if Constants.VERBOSE:
            print(f'Completed data split ({attributed_classifier.name}) in {time.time() - start_time:.2f}s')

        return raw_performance

    @staticmethod
    def _apply_class_weight_if_supported(estimator, training_y):
        """Chỉ thiết lập `class_weight` nếu estimator (hoặc bước `clf` trong Pipeline) hỗ trợ."""
        computed_weights = ClassifierService.get_class_weights(training_y)
        if isinstance(estimator, Pipeline) and 'clf' in estimator.named_steps:
            if 'class_weight' in estimator.named_steps['clf'].get_params():
                estimator.set_params(clf__class_weight=computed_weights)
        elif 'class_weight' in estimator.get_params():
            estimator.set_params(class_weight=computed_weights)
        return estimator

    @staticmethod
    def train_classifier(
        training_x,
        training_y,
        attributed_classifier,
        scoring: str = 'roc_auc',
        groups: Optional[np.ndarray] = None,
    ):
        # Luôn clone() để không làm thay đổi trạng thái estimator gốc giữa các split
        estimator = clone(attributed_classifier.classifier)
        estimator = ClassifierService._apply_class_weight_if_supported(estimator, training_y)

        parameters = ParameterSearch.run_search(
            attributed_classifier,
            training_x,
            training_y,
            scoring=scoring,
            groups=groups,
            estimator=estimator,
        )
        if parameters:
            estimator.set_params(**parameters)
        estimator.fit(training_x, training_y)
        return estimator

    @staticmethod
    def get_class_weights(training_y) -> dict[int, float]:
        unique_classes = np.unique(training_y)
        weights = class_weight.compute_class_weight('balanced', classes=unique_classes, y=training_y)
        return {int(cls): float(w) for cls, w in zip(unique_classes, weights)}
