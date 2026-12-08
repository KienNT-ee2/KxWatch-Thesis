from pathlib import Path
from typing import Optional

import pandas as pd

from source.constants import Constants
from source.dreamt.dreamt_config import DreamtConfig


class DreamtLoader:
    """Tìm và nạp file CSV của từng đối tượng DREAMT cùng file metadata `participant_info.csv`."""

    @staticmethod
    def resolve_data_dir(data_dir: Optional[Path] = None, prefer_rate: str = '64Hz') -> Path:
        base_dir = Path(data_dir) if data_dir is not None else Constants.DREAMT_DATA_PATH
        candidates = (
            [base_dir / 'data_64Hz', base_dir / 'data_100Hz', base_dir]
            if prefer_rate == '64Hz'
            else [base_dir / 'data_100Hz', base_dir / 'data_64Hz', base_dir]
        )
        for candidate in candidates:
            if candidate.is_dir() and any(candidate.glob('S*.csv')):
                return candidate
        return base_dir

    @staticmethod
    def list_subject_files(data_dir: Optional[Path] = None, prefer_rate: str = '64Hz') -> list[Path]:
        resolved = DreamtLoader.resolve_data_dir(data_dir, prefer_rate=prefer_rate)
        if not resolved.is_dir():
            return []
        files = sorted(
            p for p in resolved.glob('*.csv')
            if p.name.lower() != 'participant_info.csv'
        )
        return files

    @staticmethod
    def extract_subject_id(csv_path: Path) -> str:
        stem = csv_path.stem
        # Ví dụ: S002_whole_df -> S002 ; S002_PSG_df -> S002
        return stem.split('_')[0]

    @staticmethod
    def load_subject_dataframe(csv_path: Path, usecols: Optional[list[str]] = None) -> pd.DataFrame:
        """
        Đọc file CSV DREAMT và chuẩn hóa tên cột (linh hoạt với khác biệt chữ hoa/thường
        giữa các phiên bản DREAMT 2.0 / 2.1).
        """
        header_df = pd.read_csv(csv_path, nrows=0)
        available_cols = list(header_df.columns)
        col_lookup = {c.strip().lower(): c for c in available_cols}

        desired_logical = [
            DreamtConfig.TIMESTAMP_COL,
            DreamtConfig.ACC_X_COL,
            DreamtConfig.ACC_Y_COL,
            DreamtConfig.ACC_Z_COL,
            DreamtConfig.BVP_COL,
            DreamtConfig.EDA_COL,
            DreamtConfig.TEMP_COL,
            DreamtConfig.HR_COL,
            DreamtConfig.IBI_COL,
            DreamtConfig.STAGE_COL,
        ]
        if usecols is not None:
            desired_logical = usecols

        actual_cols = []
        rename_map = {}
        for logical in desired_logical:
            matched = col_lookup.get(logical.lower())
            if matched is not None:
                actual_cols.append(matched)
                rename_map[matched] = logical

        df = pd.read_csv(csv_path, usecols=actual_cols, low_memory=False)
        df = df.rename(columns=rename_map)
        return df

    @staticmethod
    def load_participant_info(data_dir: Optional[Path] = None) -> dict[str, dict]:
        """Đọc metadata lâm sàng (`participant_info.csv`) nếu có trong thư mục DREAMT."""
        base_dir = Path(data_dir) if data_dir is not None else Constants.DREAMT_DATA_PATH
        candidates = [
            base_dir / 'participant_info.csv',
            base_dir.parent / 'participant_info.csv',
        ]
        info_path = next((p for p in candidates if p.is_file()), None)
        if info_path is None:
            return {}

        df = pd.read_csv(info_path)
        sid_col = next((c for c in df.columns if c.strip().lower() in ('sid', 'subject_id', 'id')), df.columns[0])
        metadata = {}
        for _, row in df.iterrows():
            sid = str(row[sid_col]).strip()
            metadata[sid] = row.to_dict()
        return metadata
