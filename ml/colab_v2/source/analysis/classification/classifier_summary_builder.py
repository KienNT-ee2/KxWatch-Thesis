from typing import Optional

import numpy as np

from source.analysis.classification.classifier_input_builder import ClassifierInputBuilder
from source.analysis.classification.classifier_service import ClassifierService
from source.analysis.classification.classifier_summary import ClassifierSummary
from source.analysis.performance.raw_performance import RawPerformance
from source.analysis.setup.attributed_classifier import AttributedClassifier
from source.analysis.setup.data_split import DataSplit
from source.analysis.setup.feature_type import FeatureType
from source.analysis.setup.subject_builder import SubjectBuilder
from source.analysis.setup.train_test_splitter import TrainTestSplitter
from source.constants import Constants
from source.mesa.mesa_data_service import MesaDataService


class SleepWakeClassifierSummaryBuilder:

    @staticmethod
    def build_monte_carlo(
        attributed_classifier: AttributedClassifier,
        feature_sets: list[list[FeatureType]],
        number_of_splits: int,
        subject_dictionary: Optional[dict] = None,
        random_state: Optional[int] = Constants.RANDOM_STATE,
    ) -> ClassifierSummary:
        if subject_dictionary is None:
            subject_ids = SubjectBuilder.get_all_subject_ids()
            subject_dictionary = SubjectBuilder.get_subject_dictionary()
        else:
            subject_ids = list(subject_dictionary.keys())

        data_splits = TrainTestSplitter.by_fraction(
            subject_ids, test_fraction=0.3, number_of_splits=number_of_splits, random_state=random_state
        )
        return SleepWakeClassifierSummaryBuilder.run_feature_sets(
            data_splits, subject_dictionary, attributed_classifier, feature_sets
        )

    @staticmethod
    def build_leave_one_out(
        attributed_classifier: AttributedClassifier,
        feature_sets: list[list[FeatureType]],
        subject_dictionary: Optional[dict] = None,
    ) -> ClassifierSummary:
        if subject_dictionary is None:
            subject_ids = SubjectBuilder.get_all_subject_ids()
            subject_dictionary = SubjectBuilder.get_subject_dictionary()
        else:
            subject_ids = list(subject_dictionary.keys())

        data_splits = TrainTestSplitter.leave_one_out(subject_ids)
        return SleepWakeClassifierSummaryBuilder.run_feature_sets(
            data_splits, subject_dictionary, attributed_classifier, feature_sets
        )

    @staticmethod
    def build_k_fold(
        attributed_classifier: AttributedClassifier,
        feature_sets: list[list[FeatureType]],
        subject_dictionary: dict,
        n_splits: int = 5,
        random_state: Optional[int] = Constants.RANDOM_STATE,
    ) -> ClassifierSummary:
        subject_ids = list(subject_dictionary.keys())
        data_splits = TrainTestSplitter.k_fold(subject_ids, n_splits=n_splits, random_state=random_state)
        return SleepWakeClassifierSummaryBuilder.run_feature_sets(
            data_splits, subject_dictionary, attributed_classifier, feature_sets
        )

    @staticmethod
    def build_k_fold_with_per_subject(
        attributed_classifier: AttributedClassifier,
        feature_sets: list[list[FeatureType]],
        subject_dictionary: dict,
        n_splits: int = 5,
        random_state: Optional[int] = Constants.RANDOM_STATE,
    ) -> tuple[ClassifierSummary, ClassifierSummary]:
        """
        Chạy K-Fold theo nhóm đối tượng (chỉ fit 1 lần mỗi fold) và trả về đồng thời:
        1) `fold_summary`: kết quả gộp theo từng fold (để vẽ ROC/PR & bảng Sleep/Wake).
        2) `subject_summary`: kết quả tách riêng từng đêm/bệnh nhân (để tính bảng AASM TIB/TST/WASO/SE).
        """
        subject_ids = list(subject_dictionary.keys())
        data_splits = TrainTestSplitter.k_fold(subject_ids, n_splits=n_splits, random_state=random_state)

        fold_perf_dict = {}
        subject_perf_dict = {}

        for feature_set in feature_sets:
            fold_raws = []
            subject_raws = []

            for data_split in data_splits:
                train_x, train_y, train_groups = ClassifierInputBuilder.get_sleep_wake_inputs_with_groups(
                    data_split.training_set, subject_dictionary, feature_set
                )
                fitted = ClassifierService.train_classifier(
                    train_x, train_y, attributed_classifier, scoring='roc_auc', groups=train_groups
                )

                fold_true_parts = []
                fold_prob_parts = []
                for test_sid in data_split.testing_set:
                    test_x, test_y = ClassifierInputBuilder.get_sleep_wake_inputs(
                        [test_sid], subject_dictionary, feature_set
                    )
                    probs = fitted.predict_proba(test_x)
                    subject_raws.append(RawPerformance(true_labels=test_y, class_probabilities=probs))
                    fold_true_parts.append(test_y)
                    fold_prob_parts.append(probs)

                fold_raws.append(
                    RawPerformance(
                        true_labels=np.concatenate(fold_true_parts),
                        class_probabilities=np.vstack(fold_prob_parts),
                    )
                )

            fold_perf_dict[tuple(feature_set)] = fold_raws
            subject_perf_dict[tuple(feature_set)] = subject_raws

        return (
            ClassifierSummary(attributed_classifier, fold_perf_dict),
            ClassifierSummary(attributed_classifier, subject_perf_dict),
        )

    @staticmethod
    def build_cross_dataset(
        attributed_classifier: AttributedClassifier,
        feature_sets: list[list[FeatureType]],
        train_subjects: dict,
        test_subjects: dict,
        per_subject_test: bool = True,
    ) -> ClassifierSummary:
        """
        Huấn luyện trên 1 bộ dữ liệu (ví dụ Apple Watch) và đánh giá trên bộ dữ liệu khác (ví dụ DREAMT).
        - per_subject_test=True: giữ kết quả theo từng đêm test để tính sleep metrics (TIB/TST/WASO/SE).
        - per_subject_test=False: gộp toàn bộ tập test vào 1 split duy nhất.
        """
        combined = {}
        training_set = []
        for sid, subj in train_subjects.items():
            key = f'train_{sid}'
            combined[key] = subj
            training_set.append(key)

        test_keys = []
        for sid, subj in test_subjects.items():
            key = f'test_{sid}'
            combined[key] = subj
            test_keys.append(key)

        if per_subject_test:
            # Huấn luyện 1 lần rồi dự đoán từng đối tượng để tránh lặp lại fit N lần
            performance_dictionary = {}
            for feature_set in feature_sets:
                train_x, train_y, train_groups = ClassifierInputBuilder.get_sleep_wake_inputs_with_groups(
                    training_set, combined, feature_set
                )
                fitted = ClassifierService.train_classifier(
                    train_x, train_y, attributed_classifier, scoring='roc_auc', groups=train_groups
                )

                raw_results = []
                for tk in test_keys:
                    test_x, test_y = ClassifierInputBuilder.get_sleep_wake_inputs([tk], combined, feature_set)
                    probs = fitted.predict_proba(test_x)
                    raw_results.append(RawPerformance(true_labels=test_y, class_probabilities=probs))
                performance_dictionary[tuple(feature_set)] = raw_results
            return ClassifierSummary(attributed_classifier, performance_dictionary)

        data_split = DataSplit(training_set=training_set, testing_set=test_keys)
        return SleepWakeClassifierSummaryBuilder.run_feature_sets(
            [data_split], combined, attributed_classifier, feature_sets
        )

    @staticmethod
    def run_feature_sets(
        data_splits: list[DataSplit],
        subject_dictionary: dict,
        attributed_classifier: AttributedClassifier,
        feature_sets: list[list[FeatureType]],
    ) -> ClassifierSummary:
        performance_dictionary = {}
        for feature_set in feature_sets:
            raw_performance_results = ClassifierService.run_sw(
                data_splits, attributed_classifier, subject_dictionary, feature_set
            )
            performance_dictionary[tuple(feature_set)] = raw_performance_results

        return ClassifierSummary(attributed_classifier, performance_dictionary)

    @staticmethod
    def build_mesa(attributed_classifier: AttributedClassifier, feature_sets: list[list[FeatureType]]):
        apple_watch_subjects = SubjectBuilder.get_subject_dictionary()
        mesa_subjects = MesaDataService.get_all_subjects()
        mesa_dict = {subj.subject_id: subj for subj in mesa_subjects}
        return SleepWakeClassifierSummaryBuilder.build_cross_dataset(
            attributed_classifier,
            feature_sets,
            train_subjects=apple_watch_subjects,
            test_subjects=mesa_dict,
            per_subject_test=False,
        )


class ThreeClassClassifierSummaryBuilder:

    @staticmethod
    def build_monte_carlo(
        attributed_classifier: AttributedClassifier,
        feature_sets: list[list[FeatureType]],
        number_of_splits: int,
        subject_dictionary: Optional[dict] = None,
        random_state: Optional[int] = Constants.RANDOM_STATE,
    ) -> ClassifierSummary:
        if subject_dictionary is None:
            subject_ids = SubjectBuilder.get_all_subject_ids()
            subject_dictionary = SubjectBuilder.get_subject_dictionary()
        else:
            subject_ids = list(subject_dictionary.keys())

        data_splits = TrainTestSplitter.by_fraction(
            subject_ids, test_fraction=0.3, number_of_splits=number_of_splits, random_state=random_state
        )
        return ThreeClassClassifierSummaryBuilder.run_feature_sets(
            data_splits, subject_dictionary, attributed_classifier, feature_sets
        )

    @staticmethod
    def build_leave_one_out(
        attributed_classifier: AttributedClassifier,
        feature_sets: list[list[FeatureType]],
        subject_dictionary: Optional[dict] = None,
    ) -> ClassifierSummary:
        if subject_dictionary is None:
            subject_ids = SubjectBuilder.get_all_subject_ids()
            subject_dictionary = SubjectBuilder.get_subject_dictionary()
        else:
            subject_ids = list(subject_dictionary.keys())

        data_splits = TrainTestSplitter.leave_one_out(subject_ids)
        return ThreeClassClassifierSummaryBuilder.run_feature_sets(
            data_splits, subject_dictionary, attributed_classifier, feature_sets
        )

    @staticmethod
    def build_k_fold(
        attributed_classifier: AttributedClassifier,
        feature_sets: list[list[FeatureType]],
        subject_dictionary: dict,
        n_splits: int = 5,
        random_state: Optional[int] = Constants.RANDOM_STATE,
    ) -> ClassifierSummary:
        subject_ids = list(subject_dictionary.keys())
        data_splits = TrainTestSplitter.k_fold(subject_ids, n_splits=n_splits, random_state=random_state)
        return ThreeClassClassifierSummaryBuilder.run_feature_sets(
            data_splits, subject_dictionary, attributed_classifier, feature_sets
        )

    @staticmethod
    def build_cross_dataset(
        attributed_classifier: AttributedClassifier,
        feature_sets: list[list[FeatureType]],
        train_subjects: dict,
        test_subjects: dict,
        per_subject_test: bool = True,
    ) -> ClassifierSummary:
        combined = {}
        training_set = []
        for sid, subj in train_subjects.items():
            key = f'train_{sid}'
            combined[key] = subj
            training_set.append(key)

        test_keys = []
        for sid, subj in test_subjects.items():
            key = f'test_{sid}'
            combined[key] = subj
            test_keys.append(key)

        if per_subject_test:
            data_splits = [DataSplit(training_set=training_set, testing_set=[tk]) for tk in test_keys]
            return ThreeClassClassifierSummaryBuilder.run_feature_sets(
                data_splits, combined, attributed_classifier, feature_sets, use_preloaded=True
            )

        data_split = DataSplit(training_set=training_set, testing_set=test_keys)
        return ThreeClassClassifierSummaryBuilder.run_feature_sets(
            [data_split], combined, attributed_classifier, feature_sets, use_preloaded=False
        )

    @staticmethod
    def run_feature_sets(
        data_splits: list[DataSplit],
        subject_dictionary: dict,
        attributed_classifier: AttributedClassifier,
        feature_sets: list[list[FeatureType]],
        use_preloaded: bool = False,
    ) -> ClassifierSummary:
        performance_dictionary = {}
        for feature_set in feature_sets:
            if use_preloaded:
                raw_performance_results = ClassifierService.run_three_class_with_loaded_model(
                    data_splits, attributed_classifier, subject_dictionary, feature_set
                )
            else:
                raw_performance_results = ClassifierService.run_three_class(
                    data_splits, attributed_classifier, subject_dictionary, feature_set
                )
            performance_dictionary[tuple(feature_set)] = raw_performance_results

        return ClassifierSummary(attributed_classifier, performance_dictionary)

    @staticmethod
    def build_mesa_leave_one_out(attributed_classifier: AttributedClassifier, feature_sets: list[list[FeatureType]]):
        apple_watch_subjects = SubjectBuilder.get_subject_dictionary()
        mesa_subjects = MesaDataService.get_all_subjects()
        mesa_dict = {subj.subject_id: subj for subj in mesa_subjects}
        return ThreeClassClassifierSummaryBuilder.build_cross_dataset(
            attributed_classifier,
            feature_sets,
            train_subjects=apple_watch_subjects,
            test_subjects=mesa_dict,
            per_subject_test=True,
        )

    @staticmethod
    def build_mesa_all_combined(attributed_classifier: AttributedClassifier, feature_sets: list[list[FeatureType]]):
        apple_watch_subjects = SubjectBuilder.get_subject_dictionary()
        mesa_subjects = MesaDataService.get_all_subjects()
        mesa_dict = {subj.subject_id: subj for subj in mesa_subjects}
        return ThreeClassClassifierSummaryBuilder.build_cross_dataset(
            attributed_classifier,
            feature_sets,
            train_subjects=apple_watch_subjects,
            test_subjects=mesa_dict,
            per_subject_test=False,
        )
