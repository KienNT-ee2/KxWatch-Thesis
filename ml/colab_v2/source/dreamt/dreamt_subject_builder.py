from pathlib import Path
from typing import Optional

import numpy as np

from source.analysis.setup.feature_type import FeatureType
from source.analysis.setup.subject import Subject
from source.constants import Constants
from source.dreamt.dreamt_feature_extractor import DreamtFeatureExtractor
from source.dreamt.dreamt_loader import DreamtLoader


class DreamtSubjectBuilder:
    """
    Xây dựng đối tượng `Subject` từ 1 file CSV DREAMT và hỗ trợ lưu cache `.npz`
    tại `outputs/features_dreamt/` để nạp lại siêu nhanh trên Google Colab.
    """

    # Phiên bản schema cache: v2 bổ sung `acc_3axis`, `hr_robust` và sửa chuẩn hóa/clip `temperature`
    CACHE_SCHEMA_VERSION = 2

    @staticmethod
    def get_cache_path(subject_id: str, cache_dir: Optional[Path] = None) -> Path:
        base_dir = Path(cache_dir) if cache_dir is not None else Constants.DREAMT_FEATURE_PATH
        return base_dir.joinpath(f'{subject_id}_dreamt_features.npz')

    @staticmethod
    def save_cache(subject: Subject, cache_dir: Optional[Path] = None) -> Path:
        out_path = DreamtSubjectBuilder.get_cache_path(subject.subject_id, cache_dir)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        payload = {
            'labeled_sleep': subject.labeled_sleep,
            'schema_version': np.array([DreamtSubjectBuilder.CACHE_SCHEMA_VERSION], dtype=int),
        }
        for feature_type, array in subject.feature_dictionary.items():
            if array is not None:
                payload[f'feat__{feature_type.name}'] = np.asarray(array, dtype=float)
        np.savez_compressed(str(out_path), **payload)
        return out_path

    @staticmethod
    def get_cache_schema_version(subject_id: str, cache_dir: Optional[Path] = None) -> int:
        cache_path = DreamtSubjectBuilder.get_cache_path(subject_id, cache_dir)
        if not cache_path.is_file():
            return 0
        with np.load(str(cache_path), allow_pickle=False) as data:
            if 'schema_version' in data.files:
                return int(np.asarray(data['schema_version']).ravel()[0])
            return 1

    @staticmethod
    def has_valid_cache(
        subject_id: str,
        cache_dir: Optional[Path] = None,
        min_schema_version: int = CACHE_SCHEMA_VERSION,
    ) -> bool:
        return DreamtSubjectBuilder.get_cache_schema_version(subject_id, cache_dir=cache_dir) >= min_schema_version

    @staticmethod
    def load_cache(
        subject_id: str,
        cache_dir: Optional[Path] = None,
        min_schema_version: Optional[int] = None,
    ) -> Optional[Subject]:
        cache_path = DreamtSubjectBuilder.get_cache_path(subject_id, cache_dir)
        if not cache_path.is_file():
            return None
        with np.load(str(cache_path), allow_pickle=False) as data:
            version = int(np.asarray(data['schema_version']).ravel()[0]) if 'schema_version' in data.files else 1
            if min_schema_version is not None and version < min_schema_version:
                return None
            labeled_sleep = data['labeled_sleep']
            feature_dictionary = {}
            for key in data.files:
                if key.startswith('feat__'):
                    feat_name = key[len('feat__'):]
                    feature_dictionary[FeatureType[feat_name]] = data[key]
        return Subject(
            subject_id=subject_id,
            labeled_sleep=labeled_sleep,
            feature_dictionary=feature_dictionary,
        )

    @staticmethod
    def build_from_csv(
        csv_path: Path,
        use_cache: bool = True,
        save_to_cache: bool = True,
        cache_dir: Optional[Path] = None,
        min_schema_version: int = CACHE_SCHEMA_VERSION,
    ) -> Optional[Subject]:
        csv_path = Path(csv_path)
        subject_id = DreamtLoader.extract_subject_id(csv_path)

        if use_cache:
            cached = DreamtSubjectBuilder.load_cache(
                subject_id, cache_dir=cache_dir, min_schema_version=min_schema_version
            )
            if cached is not None:
                return cached

        if Constants.VERBOSE:
            print(f'Extracting DREAMT features for subject {subject_id} ({csv_path.name})...')

        df = DreamtLoader.load_subject_dataframe(csv_path)
        labels, feature_dictionary = DreamtFeatureExtractor.extract_all_features(subject_id, df)
        if labels.shape[0] == 0 or not feature_dictionary:
            if Constants.VERBOSE:
                print(f'Skipping DREAMT subject {subject_id}: no valid epochs found.')
            return None

        subject = Subject(
            subject_id=subject_id,
            labeled_sleep=labels,
            feature_dictionary=feature_dictionary,
        )
        if save_to_cache:
            DreamtSubjectBuilder.save_cache(subject, cache_dir=cache_dir)
        return subject
