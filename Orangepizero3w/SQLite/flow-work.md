# Flow-Work Thư Mục `SQLite/` — Tầng Lưu Trữ Lịch Sử WAL (Zero 2s Flash Wear)

Thư mục `C:\Users\Quan\Documents\Do_An_CE224\Orangepizero3w\SQLite\` lưu trữ tài liệu thiết kế của tầng cơ sở dữ liệu SQLite WAL chạy thực tế tại `/var/lib/ce224/sensor_data.db` (được quản lý bởi [`../Database_manager.py`](../Database_manager.py)).

---

## 1. Kiến Trúc v2 — Giảm > 99.3% Lượt Ghi Flash Thực Sự

- **Đã loại bỏ hoàn toàn**:
  - Bảng `system_state` (trước đây `UPDATE` + `commit()` mỗi 2 giây gây **43,200 lượt ghi WAL/ngày**). Trạng thái sống 2 giây cho Web Flask giờ nằm trên **RAM tmpfs `/run/ce224/live_state.json`** (do `ce224_tcp_server` ghi `atomic rename`).
  - Bảng `command_queue` và cổng TCP `127.0.0.1:9001` (lệnh điều khiển đi trực tiếp `/run/ce224/ctrl.sock`).
  - Mọi thao tác ghi vào `/dev/shm/ce224_shm` từ Python (chấm dứt race condition Seqlock).
- **Chỉ còn đúng 2 bảng lịch sử bền vững trên Flash (`/var/lib/ce224/sensor_data.db`)**:
  1. **`sensor_readings`**: Ghi tối đa **1 lần / 5 phút** (`--db-interval 300`, ~288 lượt/ngày), có **Clock Sanity Guard** chặn ghi khi năm `< 2026` (phòng mất NTP lúc khởi động).
  2. **`watering_log`**: Chỉ ghi khi máy bơm thực sự chuyển trạng thái `ON <-> OFF` (lưu `start_time`, `end_time`, `mode`, `source`, `trigger_humidity`).
- **Tự động bảo trì vòng đời DB (chống tràn đĩa `ENOSPC`)**:
  - `PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL; PRAGMA busy_timeout=5000; PRAGMA auto_vacuum=INCREMENTAL;`
  - Dọn định kỳ mỗi 24h: xóa bản ghi quá **90 ngày** (`--retention-days 90`) + `PRAGMA incremental_vacuum(64)` + `PRAGMA wal_checkpoint(TRUNCATE)`.
- **Trả biểu đồ cho HMI bằng Atomic tmpfs Rename + IEEE CRC32**:
  - Nhận `CHART_REQ` qua Unix `SOCK_STREAM` `/run/ce224/db.sock` (có xác thực `SO_PEERCRED`), đóng gói `600 B` + CRC32 ghi vào `/run/ce224/chart.bin.tmp` → `os.replace("/run/ce224/chart.bin")` và gửi `"CHART_READY <seq>"` tới `/run/ce224/hmi.sock`.

---

## 2. Thứ Tự Đọc File Liên Quan Tầng SQLite (Đầy Đủ 100%)

1. **[`../hmi_lvgl/inc/ce224_ipc.h`](../hmi_lvgl/inc/ce224_ipc.h)**: Định nghĩa `ce224_chart_blob_t` (600 B + `crc32`).
2. **[`../Database_manager.py`](../Database_manager.py)**: Toàn bộ logic WAL, throttle 5p, clock guard, retention 90 ngày, `pack_chart_blob()`, `write_chart_blob_atomic()`, `SOCK_STREAM` + `SO_PEERCRED`.
3. **[`../systemd/ce224-db.service`](../systemd/ce224-db.service)**: Cấu hình `User=ce224`, `StateDirectory=ce224`.
4. **[`../test_ce224_hmi.py`](../test_ce224_hmi.py)** (`--unit-only`) & **[`../test_team_integration.py`](../test_team_integration.py)**: Kiểm chứng zero 2s Flash wear, clock guard, CRC32 và 200 truy vấn Web Flask đa luồng 0 lỗi lock.
