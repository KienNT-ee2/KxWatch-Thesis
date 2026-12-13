from source.analysis.setup.feature_type import FeatureType


class FeatureSetService:

    _LABELS = {
        frozenset({FeatureType.count}): 'Motion only',
        frozenset({FeatureType.heart_rate}): 'HR only',
        frozenset({FeatureType.count, FeatureType.heart_rate}): 'Motion, HR',
        frozenset({FeatureType.count, FeatureType.heart_rate, FeatureType.circadian_model}): 'Motion, HR, and Clock',
        frozenset({FeatureType.count, FeatureType.heart_rate, FeatureType.cosine}): 'Motion, HR, and Cosine',
        frozenset({FeatureType.count, FeatureType.heart_rate, FeatureType.time}): 'Motion, HR, and Time',
        frozenset({FeatureType.count, FeatureType.heart_rate, FeatureType.cosine, FeatureType.hrv}): 'Motion, HR, Cosine, HRV',
        frozenset({
            FeatureType.count,
            FeatureType.heart_rate,
            FeatureType.cosine,
            FeatureType.hrv,
            FeatureType.temperature,
        }): 'KxWatch (Motion, HR, Cos, HRV, Temp)',
        frozenset({
            FeatureType.count,
            FeatureType.heart_rate,
            FeatureType.cosine,
            FeatureType.hrv,
            FeatureType.eda,
            FeatureType.temperature,
        }): 'Multimodal (All DREAMT + EDA)',
        # Tầng 1 KxWatch (ACC-First, PPG-Optional, Missing-Aware)
        frozenset({FeatureType.acc_3axis}): 'KxWatch ACC-3axis only',
        frozenset({
            FeatureType.acc_3axis,
            FeatureType.cosine,
            FeatureType.time,
        }): 'KxWatch ACC-3axis + Time (No PPG)',
        frozenset({
            FeatureType.acc_3axis,
            FeatureType.temperature,
            FeatureType.cosine,
            FeatureType.time,
        }): 'KxWatch ACC-3axis + Temp + Time',
        frozenset({
            FeatureType.acc_3axis,
            FeatureType.hr_robust,
            FeatureType.temperature,
            FeatureType.cosine,
            FeatureType.time,
        }): 'KxWatch Tier1 Full (ACC3 + HR + Temp)',
        frozenset({
            FeatureType.acc_3axis,
            FeatureType.hr_robust,
            FeatureType.hrv,
            FeatureType.temperature,
            FeatureType.cosine,
            FeatureType.time,
        }): 'KxWatch Tier1 + HRV',
    }

    _COLORS = {
        frozenset({FeatureType.count}): '#3b5b92',  # denim blue
        frozenset({FeatureType.heart_rate}): '#fcb001',  # yellow orange
        frozenset({FeatureType.count, FeatureType.heart_rate}): '#39ad48',  # medium green
        frozenset({FeatureType.count, FeatureType.heart_rate, FeatureType.circadian_model}): '#f36196',  # medium pink
        frozenset({FeatureType.count, FeatureType.heart_rate, FeatureType.cosine}): '#580f41',  # plum
        frozenset({FeatureType.count, FeatureType.heart_rate, FeatureType.time}): '#a8a495',  # greyish
        frozenset({FeatureType.count, FeatureType.heart_rate, FeatureType.cosine, FeatureType.hrv}): '#029386',  # teal
        frozenset({
            FeatureType.count,
            FeatureType.heart_rate,
            FeatureType.cosine,
            FeatureType.hrv,
            FeatureType.temperature,
        }): '#ff6f00',  # vibrant orange (KxWatch 3-sensor suite, no EDA)
        frozenset({
            FeatureType.count,
            FeatureType.heart_rate,
            FeatureType.cosine,
            FeatureType.hrv,
            FeatureType.eda,
            FeatureType.temperature,
        }): '#e50000',  # crimson/red
        # Tầng 1 KxWatch
        frozenset({FeatureType.acc_3axis}): '#1f77b4',  # royal blue
        frozenset({
            FeatureType.acc_3axis,
            FeatureType.cosine,
            FeatureType.time,
        }): '#2ca02c',  # forest green
        frozenset({
            FeatureType.acc_3axis,
            FeatureType.temperature,
            FeatureType.cosine,
            FeatureType.time,
        }): '#9467bd',  # purple
        frozenset({
            FeatureType.acc_3axis,
            FeatureType.hr_robust,
            FeatureType.temperature,
            FeatureType.cosine,
            FeatureType.time,
        }): '#ff6f00',  # vibrant orange (KxWatch Tier 1 target)
        frozenset({
            FeatureType.acc_3axis,
            FeatureType.hr_robust,
            FeatureType.hrv,
            FeatureType.temperature,
            FeatureType.cosine,
            FeatureType.time,
        }): '#d62728',  # crimson
    }

    @staticmethod
    def get_label(feature_set: list[FeatureType]) -> str:
        key = frozenset(feature_set)
        if key in FeatureSetService._LABELS:
            return FeatureSetService._LABELS[key]
        return ', '.join(f.value for f in feature_set)

    @staticmethod
    def get_color(feature_set: list[FeatureType]) -> str:
        key = frozenset(feature_set)
        if key in FeatureSetService._COLORS:
            return FeatureSetService._COLORS[key]
        return '#333333'
