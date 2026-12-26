# Flow-Work Thư Mục `tcp/` — CE224 v2 Edge Gateway (Single-Writer C11 Atomic SHM, `jsmn`, `HMAC-SHA256`)

Thư mục `C:\Users\Quan\Documents\Do_An_CE224\Orangepizero3w\tcp\` là **nguồn sự thật duy nhất (SSOT)** của tiến trình **`ce224_tcp_server`** (`ce224-tcp.service`) — đóng vai trò **Single Writer duy nhất** của `/dev/shm/ce224_shm` (128 B) và là **đầu mối Control Plane trực tiếp** (`/run/ce224/ctrl.sock`) cho cả HMI lẫn Web Flask.

---

## 1. Những Gì Đã Code / Đã Làm (v2)

- **Single-Writer C11 `<stdatomic.h>` Seqlock (`/dev/shm/ce224_shm`, 128 B, mode `0640`)**: Duy nhất `server_tcp.c` tạo và ghi SHM bằng `memory_order_release` (`STLR` trên ARM64), chấm dứt hoàn toàn Multi-Writer race condition.
- **Direct Safety-Critical Control Plane (`/run/ce224/ctrl.sock`, `AF_UNIX SOCK_STREAM`, mode `0660`, xác thực `SO_PEERCRED`)**: Nhận `SET_MODE` / `SET_MOTOR` / `GET_STATE` trực tiếp từ `ce224_hmi` và Web Flask, push ngay xuống ESP32, cập nhật SHM + `/run/ce224/live_state.json`, trả ACK trong `< 10 ms`, sau đó mới đẩy bất đồng bộ sang `/run/ce224/db.sock` (KHÔNG phụ thuộc Python).
- **Ủy quyền logic tưới AUTO cho ESP32 + Kiểm định cảm biến (`sensor_diag.c`)**: Xóa toàn bộ code chết `logic_control.c`, `irrigation_control.*`, `cJSON.*`. Khi ở chế độ `AUTO`, Orange Pi đẩy `SET_MODE AUTO` xuống ESP32 và phản ánh ngược trạng thái `"pump"` ESP32 báo về; đồng thời luôn kiểm tra NaN/Inf, biên vật lý và tuột dây cảm biến đất (`<=0.1%`/`>=99.9%`) + phát hiện mất kết nối ESP32 quá `15s` theo `CLOCK_MONOTONIC`.
- **Zero-Alloc `jsmn` + FIPS 198-1 `HMAC-SHA256` (`ce224_hmac.c`) + Anti-Slowloris**: Parse JSON bằng `jsmn.h` (0 `malloc`), hỗ trợ `--auth-mode=compat|strict`, `MAX_ESP_CLIENTS = 8`, `SO_KEEPALIVE` + Idle Timeout `30s`.
- **Zero 2s Flash Wear**: Ghi trạng thái 2s ra RAM tmpfs `/run/ce224/live_state.json` bằng `atomic rename()` cho Web Flask đọc trực tiếp.

---

## 2. Tương Tác Với Các Thư Mục Con Khác

- **`hmi_lvgl/`**: Dùng chung `hmi_lvgl/inc/ce224_ipc.h` (ABI 128 B), ghi SHM cho HMI đọc `O_RDONLY`, nhận lệnh trực tiếp từ HMI qua `/run/ce224/ctrl.sock`, đánh thức HMI qua `/run/ce224/hmi.sock`.
- **`../Database_manager.py` (`SQLite/`)**: Gửi bất đồng bộ `sensor_live` / `pump_event` sang `/run/ce224/db.sock` (`25 ms` timeout) để lưu SQLite 5 phút/lần + `watering_log`.
- **`systemd/` & `deploy/`**: Chạy đầu tiên bởi `systemd/ce224-tcp.service` (`User=ce224`, đọc `/etc/ce224/psk.key` và `/etc/ce224/ce224.env`).

---

## 3. Thứ Tự Đọc File Code Trong `tcp/` (Đầy Đủ 100% — 8 File)

1. **[`Makefile`](./Makefile)**: Cờ hardening C11 (`-std=c11 -Wall -Wextra -Werror -Wconversion -Wshadow -fstack-protector-strong -D_FORTIFY_SOURCE=2`), target `all`, `test`, `asan`, `check`.
2. **[`jsmn.h`](./jsmn.h)**: Bộ tách token JSON zero-allocation.
3. **[`ce224_hmac.h`](./ce224_hmac.h)** → **[`ce224_hmac.c`](./ce224_hmac.c)**: SHA-256 + HMAC-SHA256 thuần C11 + constant-time compare.
4. **[`sensor_diag.h`](./sensor_diag.h)** → **[`sensor_diag.c`](./sensor_diag.c)**: Kiểm định tính hợp lệ cảm biến (NaN/Range/Open-probe) & phân loại `face_state`.
5. **[`server_tcp.c`](./server_tcp.c)**: Gateway chính (`init_shm_single_writer`, `shm_publish_state`, `publish_live_state_tmpfs`, `handle_esp_json_frame`, `handle_ctrl_json_frame`, `sweep_idle_and_stale`, vòng lặp `poll()`).
6. **[`test_tcp_unit.c`](./test_tcp_unit.c)**: Unit test C11 kiểm chứng ABI 128 B/600 B, `jsmn`, `sensor_diag` (7 ca) và RFC 4231 HMAC-SHA256 (chạy được cả ASan/UBSan).
