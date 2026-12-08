import random
from typing import Optional

import numpy as np

from source.analysis.setup.data_split import DataSplit
from source.constants import Constants


class TrainTestSplitter:

    @staticmethod
    def leave_one_out(subject_ids: list[str]) -> list[DataSplit]:
        splits = []
        base_ids = list(subject_ids)

        for index in range(len(base_ids)):
            training_set = base_ids.copy()
            testing_set = [training_set.pop(index)]
            splits.append(DataSplit(training_set=training_set, testing_set=testing_set))

        return splits

    @staticmethod
    def by_fraction(
        subject_ids: list[str],
        test_fraction: float,
        number_of_splits: int,
        random_state: Optional[int] = Constants.RANDOM_STATE,
    ) -> list[DataSplit]:
        """
        Chia ngẫu nhiên theo tỉ lệ đối tượng (Monte Carlo CV), không mutate list gốc
        và hỗ trợ cố định `random_state` để tái lập kết quả.
        """
        rng = random.Random(random_state)
        base_ids = list(subject_ids)
        test_count = max(1, int(np.round(test_fraction * len(base_ids))))
        test_count = min(test_count, max(1, len(base_ids) - 1))

        splits = []
        for _ in range(number_of_splits):
            shuffled = base_ids.copy()
            rng.shuffle(shuffled)
            testing_set = shuffled[:test_count]
            training_set = shuffled[test_count:]
            splits.append(DataSplit(training_set=training_set, testing_set=testing_set))

        return splits

    @staticmethod
    def k_fold(
        subject_ids: list[str],
        n_splits: int = 5,
        random_state: Optional[int] = Constants.RANDOM_STATE,
    ) -> list[DataSplit]:
        """
        Chia K-Fold theo cấp đối tượng (phù hợp cho bộ dữ liệu lớn như DREAMT 100 người
        khi chạy trên Google Colab Free có số nhân CPU hạn chế).
        """
        rng = random.Random(random_state)
        shuffled = list(subject_ids)
        rng.shuffle(shuffled)

        n_splits = max(2, min(n_splits, len(shuffled)))
        folds = [list(chunk) for chunk in np.array_split(shuffled, n_splits)]

        splits = []
        for fold_idx in range(n_splits):
            testing_set = folds[fold_idx]
            training_set = [sid for idx, fold in enumerate(folds) if idx != fold_idx for sid in fold]
            splits.append(DataSplit(training_set=training_set, testing_set=testing_set))

        return splits
