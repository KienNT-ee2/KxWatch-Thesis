import numpy as np

from source.analysis.setup.feature_type import FeatureType
from source.analysis.setup.sleep_labeler import SleepLabeler


class ClassifierInputBuilder:

    @staticmethod
    def get_array(subject_ids: list[str], subject_dictionary: dict, feature_set: list[FeatureType]):
        features, labels, _ = ClassifierInputBuilder.get_array_with_groups(
            subject_ids, subject_dictionary, feature_set
        )
        return features, labels

    @staticmethod
    def get_array_with_groups(subject_ids: list[str], subject_dictionary: dict, feature_set: list[FeatureType]):
        """
        Ghép ma trận đặc trưng X, nhãn y và vector `groups` (subject_id theo từng epoch)
        để hỗ trợ StratifiedGroupKFold chống rò rỉ đối tượng khi tìm siêu tham số.
        """
        feature_blocks = []
        label_blocks = []
        group_blocks = []

        for subject_id in subject_ids:
            subject = subject_dictionary[subject_id]
            feature_dictionary = subject.feature_dictionary

            subject_cols = []
            for feature in feature_set:
                feature_data = np.asarray(feature_dictionary[feature], dtype=float)
                if feature_data.ndim < 2:
                    feature_data = feature_data.reshape(-1, 1)
                subject_cols.append(feature_data)

            subject_features = np.hstack(subject_cols) if subject_cols else np.empty((len(subject.labeled_sleep), 0))
            subject_labels = np.asarray(subject.labeled_sleep)
            if subject_labels.ndim < 2:
                subject_labels = subject_labels.reshape(-1, 1)

            n_epochs = subject_labels.shape[0]
            feature_blocks.append(subject_features)
            label_blocks.append(subject_labels)
            group_blocks.append(np.full(n_epochs, str(subject_id), dtype=object))

        if not feature_blocks:
            return np.array([]), np.array([]), np.array([], dtype=object)

        all_subjects_features = np.vstack(feature_blocks)
        all_subjects_labels = np.vstack(label_blocks)
        all_subjects_groups = np.concatenate(group_blocks)
        return all_subjects_features, all_subjects_labels, all_subjects_groups

    @staticmethod
    def get_sleep_wake_inputs(subject_ids: list[str], subject_dictionary: dict, feature_set: list[FeatureType]):
        values, raw_labels = ClassifierInputBuilder.get_array(subject_ids, subject_dictionary, feature_set)
        processed_labels = SleepLabeler.label_sleep_wake(raw_labels)
        return values, processed_labels

    @staticmethod
    def get_sleep_wake_inputs_with_groups(
        subject_ids: list[str], subject_dictionary: dict, feature_set: list[FeatureType]
    ):
        values, raw_labels, groups = ClassifierInputBuilder.get_array_with_groups(
            subject_ids, subject_dictionary, feature_set
        )
        processed_labels = SleepLabeler.label_sleep_wake(raw_labels)
        return values, processed_labels, groups

    @staticmethod
    def get_three_class_inputs(subject_ids: list[str], subject_dictionary: dict, feature_set: list[FeatureType]):
        values, raw_labels = ClassifierInputBuilder.get_array(subject_ids, subject_dictionary, feature_set)
        processed_labels = SleepLabeler.label_three_class(raw_labels)
        return values, processed_labels

    @staticmethod
    def get_three_class_inputs_with_groups(
        subject_ids: list[str], subject_dictionary: dict, feature_set: list[FeatureType]
    ):
        values, raw_labels, groups = ClassifierInputBuilder.get_array_with_groups(
            subject_ids, subject_dictionary, feature_set
        )
        processed_labels = SleepLabeler.label_three_class(raw_labels)
        return values, processed_labels, groups
