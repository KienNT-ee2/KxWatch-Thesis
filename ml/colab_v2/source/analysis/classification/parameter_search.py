from typing import Optional

import numpy as np
from sklearn.model_selection import GridSearchCV, StratifiedGroupKFold, StratifiedKFold
from sklearn.pipeline import Pipeline

from source import utils
from source.constants import Constants


class ParameterSearch:

    @staticmethod
    def get_parameter_grid(classifier_name: str, estimator, n_samples: int, n_cv: int) -> dict:
        is_pipeline = isinstance(estimator, Pipeline) and 'clf' in estimator.named_steps
        prefix = 'clf__' if is_pipeline else ''

        if classifier_name == 'Logistic Regression':
            if utils.is_sklearn_1_8_or_newer():
                raw_grid = {'C': [0.001, 0.01, 0.1, 1.0, 10.0, 100.0], 'l1_ratio': [0.0, 1.0]}
            else:
                raw_grid = {'C': [0.001, 0.01, 0.1, 1.0, 10.0, 100.0], 'penalty': ['l1', 'l2']}
        elif classifier_name == 'Random Forest':
            raw_grid = {'max_depth': [10, 50, 100]}
        elif classifier_name == 'k-Nearest Neighbors':
            # Đảm bảo n_neighbors không vượt quá số mẫu trong mỗi fold huấn luyện
            min_fold_train = max(1, int(n_samples * (n_cv - 1) / n_cv) - 1)
            valid_ks = [k for k in (500, 1000) if k <= min_fold_train]
            if not valid_ks:
                valid_ks = [max(1, min(5, min_fold_train))]
            raw_grid = {'n_neighbors': valid_ks}
        elif classifier_name == 'Neural Net':
            raw_grid = {'alpha': [10.0, 1.0, 0.1, 0.01, 0.001]}
        elif classifier_name == 'HistGradientBoosting':
            raw_grid = {
                'max_depth': [4, 6, 8],
                'learning_rate': [0.05, 0.1],
            }
        else:
            raw_grid = {}

        return {f'{prefix}{key}': value for key, value in raw_grid.items()}

    @staticmethod
    def _build_cv(training_y: np.ndarray, groups: Optional[np.ndarray], requested_splits: int = 3):
        _, class_counts = np.unique(training_y, return_counts=True)
        max_possible_by_class = int(np.min(class_counts)) if len(class_counts) > 0 else 2

        if Constants.USE_GROUP_CV and groups is not None:
            unique_groups = np.unique(groups)
            if len(unique_groups) >= 2:
                n_splits = min(requested_splits, len(unique_groups), max_possible_by_class)
                if n_splits >= 2:
                    return StratifiedGroupKFold(n_splits=n_splits), True, n_splits

        n_splits = max(2, min(requested_splits, max_possible_by_class))
        return StratifiedKFold(n_splits=n_splits, shuffle=True, random_state=Constants.RANDOM_STATE), False, n_splits

    @staticmethod
    def run_search(attributed_classifier, training_x, training_y, scoring, groups: Optional[np.ndarray] = None,
                   estimator=None):
        target_estimator = attributed_classifier.classifier if estimator is None else estimator
        cv_splitter, use_groups, n_cv = ParameterSearch._build_cv(training_y, groups, requested_splits=3)
        parameter_range = ParameterSearch.get_parameter_grid(
            attributed_classifier.name, target_estimator, len(training_y), n_cv
        )

        if not parameter_range:
            return {}

        grid_search = GridSearchCV(
            target_estimator,
            parameter_range,
            scoring=scoring,
            cv=cv_splitter,
            n_jobs=1,
            error_score='raise',
        )
        if use_groups:
            grid_search.fit(training_x, training_y, groups=groups)
        else:
            grid_search.fit(training_x, training_y)

        return grid_search.best_params_
