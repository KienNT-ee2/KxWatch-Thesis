from pathlib import Path
from typing import Optional

from source.analysis.setup.subject import Subject
from source.constants import Constants
from source.dreamt.dreamt_loader import DreamtLoader
from source.dreamt.dreamt_subject_builder import DreamtSubjectBuilder


class DreamtDataService:
    """
    Dịch vụ nạp toàn bộ hoặc một tập con đối tượng từ bộ dữ liệu DREAMT.
    Hỗ trợ tự động dùng cache `.npz` ở `outputs/features_dreamt/` nếu đã trích xuất trước đó.
    """

    @staticmethod
    def get_subject_dictionary(
        data_dir: Optional[Path] = None,
        cache_dir: Optional[Path] = None,
        prefer_rate: str = '64Hz',
        max_subjects: Optional[int] = None,
        use_cache: bool = True,
        save_to_cache: bool = True,
        min_schema_version: Optional[int] = DreamtSubjectBuilder.CACHE_SCHEMA_VERSION,
    ) -> dict[str, Subject]:
        csv_files = DreamtLoader.list_subject_files(data_dir=data_dir, prefer_rate=prefer_rate)
        subject_dictionary: dict[str, Subject] = {}

        # Nếu chưa có CSV thô nhưng đã có sẵn file cache .npz (ví dụ chỉ upload cache lên Colab)
        if not csv_files:
            resolved_cache = Path(cache_dir) if cache_dir is not None else Constants.DREAMT_FEATURE_PATH
            cache_files = sorted(resolved_cache.glob('*_dreamt_features.npz')) if resolved_cache.is_dir() else []
            if max_subjects is not None:
                cache_files = cache_files[:max_subjects]
            for cache_file in cache_files:
                sid = cache_file.name.replace('_dreamt_features.npz', '')
                subject = DreamtSubjectBuilder.load_cache(
                    sid, cache_dir=resolved_cache, min_schema_version=min_schema_version
                )
                if subject is not None:
                    subject_dictionary[sid] = subject
            return subject_dictionary

        if max_subjects is not None:
            csv_files = csv_files[:max_subjects]

        for csv_path in csv_files:
            subject = DreamtSubjectBuilder.build_from_csv(
                csv_path,
                use_cache=use_cache,
                save_to_cache=save_to_cache,
                cache_dir=cache_dir,
                min_schema_version=min_schema_version if min_schema_version is not None else 1,
            )
            if subject is not None:
                subject_dictionary[subject.subject_id] = subject

        return subject_dictionary

    @staticmethod
    def get_all_subjects(
        data_dir: Optional[Path] = None,
        cache_dir: Optional[Path] = None,
        prefer_rate: str = '64Hz',
        max_subjects: Optional[int] = None,
    ) -> list[Subject]:
        return list(
            DreamtDataService.get_subject_dictionary(
                data_dir=data_dir,
                cache_dir=cache_dir,
                prefer_rate=prefer_rate,
                max_subjects=max_subjects,
            ).values()
        )
