# Backend Service (`backend/`)

Dịch vụ Backend Python (**FastAPI + SQLite/PostgreSQL + MQTT Worker**) phục vụ kiến trúc **Phương án A2**:

- `POST /api/v1/sessions/binary` — Tiếp nhận file `.kxb`, kiểm tra CRC-16, trả ACK JSON (`accepted_epochs`, `crc_errors`)
- Chạy pipeline suy luận **Sleep/Wake** (`ml/`) và **Sleep Health Engine** (`sleep_engine/`)
- MQTT Worker lắng nghe `kxwatch/<device_id>/alert` & `status`, đẩy cảnh báo mềm và cung cấp REST API cho `monitor_app/` (Flutter)

Xem đặc tả kiến trúc và giao thức tại [`../docs/01_architecture_and_power_budget.md`](../docs/01_architecture_and_power_budget.md) và [`../docs/02_binary_protocol.md`](../docs/02_binary_protocol.md).
