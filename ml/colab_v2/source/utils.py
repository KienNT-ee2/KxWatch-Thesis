from io import StringIO
from pathlib import Path
from typing import Optional

import numpy as np
import sklearn
from sklearn.ensemble import HistGradientBoostingClassifier, RandomForestClassifier
from sklearn.impute import SimpleImputer
from sklearn.linear_model import LogisticRegression
from sklearn.neighbors import KNeighborsClassifier
from sklearn.neural_network import MLPClassifier
from sklearn.pipeline import Pipeline
from sklearn.preprocessing import RobustScaler, StandardScaler

from source.analysis.setup.attributed_classifier import AttributedClassifier
from source.analysis.setup.feature_type import FeatureType
from source.constants import Constants


def get_project_root() -> Path:
    return Path(__file__).parent.parent


def get_sklearn_version_tuple() -> tuple[int, int]:
    parts = sklearn.__version__.split('.')
    major = int(parts[0])
    minor_digits = ''.join(ch for ch in parts[1] if ch.isdigit()) if len(parts) > 1 else '0'
    minor = int(minor_digits or 0)
    return major, minor


def is_sklearn_1_8_or_newer() -> bool:
    return get_sklearn_version_tuple() >= (1, 8)


def _maybe_wrap_scaler(estimator, use_pipeline: bool, use_robust_scaler: bool = True):
    if use_pipeline:
        scaler = RobustScaler() if use_robust_scaler else StandardScaler()
        return Pipeline([
            ('imputer', SimpleImputer(strategy='median', keep_empty_features=True)),
            ('scaler', scaler),
            ('clf', estimator),
        ])
    return estimator


def _maybe_wrap_imputer(estimator, use_pipeline: bool):
    if use_pipeline:
        return Pipeline([
            ('imputer', SimpleImputer(strategy='median', keep_empty_features=True)),
            ('clf', estimator),
        ])
    return estimator


def _build_logistic_regression(random_state: int) -> LogisticRegression:
    """
    Khởi tạo LogisticRegression tương thích cả scikit-learn 1.5..1.7 và 1.8+.
    - Bỏ tham số `multi_class='auto'` (đã bị xóa từ sklearn 1.8).
    - Dùng `solver='saga'` để hỗ trợ đồng thời L1, L2 và bài toán 3 lớp multinomial.
    """
    if is_sklearn_1_8_or_newer():
        return LogisticRegression(
            l1_ratio=1.0,
            solver='saga',
            max_iter=2000,
            tol=1e-3,
            class_weight='balanced',
            random_state=random_state,
        )
    return LogisticRegression(
        penalty='l1',
        solver='saga',
        max_iter=2000,
        tol=1e-3,
        class_weight='balanced',
        random_state=random_state,
    )


def get_default_neural_net(
    use_pipeline: Optional[bool] = None,
    solver: str = 'lbfgs',
    max_iter: int = 1000,
    random_state: Optional[int] = None,
) -> AttributedClassifier:
    if use_pipeline is None:
        use_pipeline = Constants.USE_SCALER_PIPELINE
    rs = Constants.RANDOM_STATE if random_state is None else random_state

    mlp = MLPClassifier(
        activation='relu',
        hidden_layer_sizes=(15, 15, 15),
        max_iter=max_iter,
        alpha=0.01,
        solver=solver,
        random_state=rs,
    )
    return AttributedClassifier(name='Neural Net', classifier=_maybe_wrap_scaler(mlp, use_pipeline))


def get_classifiers(
    include_hgb: bool = True,
    use_pipeline: Optional[bool] = None,
    random_state: Optional[int] = None,
) -> list[AttributedClassifier]:
    if use_pipeline is None:
        use_pipeline = Constants.USE_SCALER_PIPELINE
    rs = Constants.RANDOM_STATE if random_state is None else random_state

    classifiers = [
        AttributedClassifier(
            name='Random Forest',
            classifier=_maybe_wrap_imputer(
                RandomForestClassifier(
                    n_estimators=100,
                    max_features=1.0,
                    max_depth=10,
                    min_samples_split=10,
                    min_samples_leaf=32,
                    bootstrap=True,
                    class_weight='balanced',
                    random_state=rs,
                ),
                use_pipeline,
            ),
        ),
        AttributedClassifier(
            name='Logistic Regression',
            classifier=_maybe_wrap_scaler(_build_logistic_regression(rs), use_pipeline),
        ),
        AttributedClassifier(
            name='k-Nearest Neighbors',
            classifier=_maybe_wrap_scaler(KNeighborsClassifier(weights='distance'), use_pipeline),
        ),
        AttributedClassifier(
            name='Neural Net',
            classifier=_maybe_wrap_scaler(
                MLPClassifier(
                    activation='relu',
                    hidden_layer_sizes=(15, 15, 15),
                    max_iter=500,
                    alpha=0.01,
                    solver='adam',
                    tol=1e-3,
                    verbose=False,
                    n_iter_no_change=15,
                    random_state=rs,
                ),
                use_pipeline,
            ),
        ),
    ]

    if include_hgb:
        classifiers.append(
            AttributedClassifier(
                name='HistGradientBoosting',
                classifier=HistGradientBoostingClassifier(
                    max_iter=200,
                    max_depth=6,
                    learning_rate=0.05,
                    min_samples_leaf=32,
                    l2_regularization=0.1,
                    class_weight='balanced',
                    random_state=rs,
                ),
            )
        )

    return classifiers


def get_base_feature_sets() -> list[list[FeatureType]]:
    return [
        [FeatureType.count],
        [FeatureType.heart_rate],
        [FeatureType.count, FeatureType.heart_rate],
        [FeatureType.count, FeatureType.heart_rate, FeatureType.cosine],
    ]


def get_dreamt_feature_sets(include_multimodal: bool = True, include_eda: bool = True) -> list[list[FeatureType]]:
    """
    Các bộ đặc trưng cho bộ dữ liệu DREAMT:
    - 4 bộ tương thích trực tiếp với Apple Watch (dùng cho đối chiếu / cross-dataset).
    - Bộ mở rộng HRV (`Motion, HR, Cosine, HRV`).
    - Bộ tương đương phần cứng KxWatch (`LIS2DW12` + `MAX30102` + `TMP117`, không có `EDA`):
      `Motion, HR, Cosine, HRV, Temp`.
    - Bộ đầy đủ Empatica E4 (`+ EDA`) nếu `include_eda=True` để đối chiếu trực tiếp có/không EDA.
    """
    sets = get_base_feature_sets()
    if include_multimodal:
        sets.extend([
            [FeatureType.count, FeatureType.heart_rate, FeatureType.cosine, FeatureType.hrv],
            [
                FeatureType.count,
                FeatureType.heart_rate,
                FeatureType.cosine,
                FeatureType.hrv,
                FeatureType.temperature,
            ],
        ])
        if include_eda:
            sets.append([
                FeatureType.count,
                FeatureType.heart_rate,
                FeatureType.cosine,
                FeatureType.hrv,
                FeatureType.eda,
                FeatureType.temperature,
            ])
    return sets


def get_kxwatch_tier1_feature_sets(include_hrv: bool = True) -> list[list[FeatureType]]:
    """
    Các bộ đặc trưng đối chứng Tầng 1 (ACC-First, PPG-Optional, Missing-Aware) cho phần cứng KxWatch:
    1. Baseline Walch (`Motion, HR, Cosine`) để so sánh trực tiếp với Mốc 0.
    2. `ACC-3axis only` (chỉ gia tốc 3 trục LIS2DW12 đa cửa sổ).
    3. `ACC-3axis + Cos + Time` (kịch bản mất 100% PPG).
    4. `ACC-3axis + Temp + Cos + Time` (đánh giá đóng góp thật của TMP117 sau khi sửa chuẩn hóa).
    5. `KxWatch Tier1 Full` (`ACC-3axis + Robust HR + Temp + Cos + Time` — cấu hình mục tiêu KxWatch).
    6. `KxWatch Tier1 + HRV` (tùy chọn đối chiếu nếu PPG đo được IBI sạch).
    """
    sets = [
        [FeatureType.count, FeatureType.heart_rate, FeatureType.cosine],
        [FeatureType.acc_3axis],
        [FeatureType.acc_3axis, FeatureType.cosine, FeatureType.time],
        [FeatureType.acc_3axis, FeatureType.temperature, FeatureType.cosine, FeatureType.time],
        [
            FeatureType.acc_3axis,
            FeatureType.hr_robust,
            FeatureType.temperature,
            FeatureType.cosine,
            FeatureType.time,
        ],
    ]
    if include_hrv:
        sets.append([
            FeatureType.acc_3axis,
            FeatureType.hr_robust,
            FeatureType.hrv,
            FeatureType.temperature,
            FeatureType.cosine,
            FeatureType.time,
        ])
    return sets


def convert_pdf_to_txt(pdf_path_string, all_texts):
    from pdfminer.converter import TextConverter
    from pdfminer.layout import LAParams
    from pdfminer.pdfinterp import PDFPageInterpreter, PDFResourceManager
    from pdfminer.pdfpage import PDFPage

    resource_manager = PDFResourceManager()
    returned_string = StringIO()
    codec = 'utf-8'
    layout_parameters = LAParams(all_texts=all_texts)
    device = TextConverter(resource_manager, returned_string, codec=codec, laparams=layout_parameters)
    with open(pdf_path_string, 'rb') as fp:
        interpreter = PDFPageInterpreter(resource_manager, device)
        for page in PDFPage.get_pages(
            fp,
            set(),
            maxpages=0,
            password="",
            caching=True,
            check_extractable=True,
        ):
            interpreter.process_page(page)

    text = returned_string.getvalue()
    device.close()
    returned_string.close()
    return text


def smooth_gauss(y, box_pts):
    if box_pts <= 0:
        return 0.0
    mu = int(box_pts / 2.0)
    sigma = 50.0  # seconds
    indices = np.arange(box_pts, dtype=float)
    box = np.exp(-0.5 * (((indices - mu) / sigma) ** 2))
    box = box / np.sum(box)
    return float(np.dot(box, y[:box_pts]))


def convolve_with_dog(y, box_pts):
    y = np.asarray(y, dtype=float)
    y = y - np.mean(y)
    mu1 = int(box_pts / 2.0)
    sigma1 = 120.0
    mu2 = int(box_pts / 2.0)
    sigma2 = 600.0
    scalar = 0.75

    indices = np.arange(box_pts, dtype=float)
    box = np.exp(-0.5 * (((indices - mu1) / sigma1) ** 2)) - scalar * np.exp(
        -0.5 * (((indices - mu2) / sigma2) ** 2)
    )

    half = int(box_pts / 2)
    y = np.insert(y, 0, np.flip(y[0:half]))
    y = np.insert(y, len(y) - 1, np.flip(y[-half:]))
    y_smooth = np.convolve(y, box, mode='valid')
    return y_smooth


def remove_repeats(array):
    array_no_repeats = np.unique(array, axis=0)
    array_no_repeats = array_no_repeats[np.argsort(array_no_repeats[:, 0])]
    return array_no_repeats


def remove_nans(array):
    array = array[~np.isnan(array).any(axis=1)]
    array = array[~np.isinf(array).any(axis=1)]
    return array
