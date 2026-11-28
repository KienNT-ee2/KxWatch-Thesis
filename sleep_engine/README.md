# Sleep Health Engine & Binary Protocol Decoder (`sleep_engine/`)

Module Python trung tâm xử lý gói dữ liệu nhị phân `.kxb` từ KxWatch và đánh giá chất lượng giấc ngủ đa chiều theo chuẩn khoa học (phi chẩn đoán).

## Thành phần dự kiến (Giai đoạn 2)

- `binary_decoder.py` — Giải mã `kx_session_header_t` (32B), `kx_epoch_record_t` (32B), `kx_alert_packet_t` (24B), kiểm tra CRC-16/CCITT-FALSE và ánh xạ sentinel (`0xFFFF`/`0x7FFF` → `NaN`)
- `metrics.py` — Xác định biên TIB (chủ động + Auto-Fallback) và tính **TIB, SOL, TST, WASO, TASAFA, SE**
- `baseline.py` — Xử lý thời gian vòng tròn qua nửa đêm, chỉ số **Main Sleep Regularity (`RegDev_k`)**, **Rolling Baseline 14 ngày** (Median/IQR, Cold Start ngày 1–6, Personal Drift ≥ 3 đêm)
- `rusated.py` — Chấm điểm hồ sơ độc lập **6 trục RU-SATED** (0–2 điểm & 0–100%) theo nhóm tuổi NSF
- `subjective.py` — Tích hợp nhật ký **CSD** (đối chiếu `ΔTST`, `ΔSOL`) và bảng hỏi **PSQI** 7 thành phần (Buysse, 1989)

Xem đặc tả đầy đủ tại [`../docs/02_binary_protocol.md`](../docs/02_binary_protocol.md) và [`../docs/04_sleep_scoring_and_validation_spec.md`](../docs/04_sleep_scoring_and_validation_spec.md).
