# Flow-Work Thư Mục `web_flask/` — CE224 v2 Flask Web HMI (Offline-First, Direct `ctrl.sock`, SQLite RO)

Thư mục `C:\Users\Quan\Documents\Do_An_CE224\Orangepizero3w\web_flask\` là **ứng dụng Web HMI bằng Python Flask + Waitress** chạy trực tiếp trên Orange Pi Zero 3W (`ce224-web.service`, cổng `5000`, tự khởi động cùng hệ điều hành).

---

## 1. Những Gì Đã Code & Thiết Kế

- **Đồng bộ 2 chiều với màn hình LCD 2.4" (`ce224_hmi`) & ESP32 (`ce224_tcp_server`)**:
  - Đọc telemetry 2 giây trực tiếp từ RAM tmpfs `/run/ce224/live_state.json` (0 lượt ghi Flash, phát hiện `ESP32 OFFLINE > 15s` và lỗi cảm biến `sensor_flags` / `fault_code`).
  - Điều khiển `SET_MODE` (`AUTO`/`MANUAL`), `SET_MOTOR` (`ON`/`OFF`) và **Dừng Khẩn Cấp (`EMERGENCY_STOP`)** gửi thẳng tới `ce224_tcp_server` qua Unix `SOCK_STREAM` `/run/ce224/ctrl.sock` (ACK `~1 ms`, không phụ thuộc `Database_manager.py`).
  - Tích hợp **Bàn phím ảo 4 nút LCD (`UP`, `DOWN`, `OK`, `ESC`)** bơm datagram trực tiếp vào `/run/ce224/hmi.sock` và đồng bộ biểu đồ lên LCD qua `/run/ce224/db.sock` (`CHART_REQ`).
- **Truy cập cơ sở dữ liệu SQLite WAL chỉ đọc an toàn (`db_repo.py`)**:
  - Mở DB bằng URI `?mode=ro` + `PRAGMA query_only = ON` + `PRAGMA busy_timeout = 5000` (dùng `@contextlib.contextmanager` đóng kết nối ngay sau mỗi truy vấn, 0 rò rỉ file descriptor).
  - Cung cấp biểu đồ lịch sử (`TIME` / `DAYS` / 3 đường đồng thời), bảng phân trang `sensor_readings` và `watering_log`, xuất CSV có chặn CSV Formula Injection (`=`, `+`, `-`, `@`), và **SQL Explorer chỉ đọc** bảo vệ 5 lớp (`_strip_single_statement`, allowlist lệnh đầu, `?mode=ro`, `sqlite3.set_authorizer`, `set_progress_handler`).
- **Giao diện Frontend Offline-First (`design` / `ui-ux-pro-max` / `ui-styling` / `frontend-ui-engineering`)**:
  - Sinh hệ thống Design Tokens tại `../design-system/ce224-smart-irrigation/` (đồng bộ 1:1 bảng màu cảm biến với `hmi_lvgl/ui/ui_theme.h`), hỗ trợ chế độ Tối/Sáng chuẩn WCAG 2.1 AA, 100% SVG nội bộ (không dùng emoji, không phụ thuộc CDN ngoài khi chạy hotspot offline).
  - Biểu đồ SVG tương tác độ phân giải cao (hover + phím mũi tên `←`/`→` + zoom `+`/`-`/`Reset` + đường ngưỡng khô 30% / nóng 35°C).
  - Tuân thủ CSP chặt (`default-src 'self'; script-src 'self'; style-src 'self'`, không dùng `unsafe-inline` hay `innerHTML`), chống CSRF theo `Origin`/`Referer`, rate limit trên nhóm lệnh điều khiển & SQL.
- **Vận hành Production trên Orange Pi (`run_server.py` + `../systemd/ce224-web.service`)**:
  - Dùng `waitress.create_server` (4 luồng) tích hợp `sd_notify("READY=1")` + watchdog `WATCHDOG=1` (10s), chạy dưới user không đặc quyền `User=ce224`, giới hạn RAM `MemoryMax=128M`.

---

## 2. Vấn Đề Thực Tế Đã Gặp & Cách Xử Lý Trong Quá Trình Test

1. **`ResourceWarning: unclosed database` với `with sqlite3.connect(...)`**: Context manager mặc định của `sqlite3.Connection` chỉ commit/rollback chứ không gọi `conn.close()`. Đã chuyển `_open_readonly()` sang `@contextlib.contextmanager` gọi `conn.close()` trong `finally:` và khóa cứng bằng `python3 -W error::ResourceWarning`.
2. **SQLite WAL `-shm` dưới `ProtectSystem=strict`**: Khi đọc WAL ở chế độ `?mode=ro`, SQLite vẫn cần quyền mmap tệp `-shm` trong `/var/lib/ce224`. Đã cấp `ReadWritePaths=/run/ce224 /var/lib/ce224` ở tầng systemd và khóa quyền ghi ở tầng ứng dụng bằng `?mode=ro` + `PRAGMA query_only=ON` + `set_authorizer`.
3. **3 lỗi giao diện phát hiện khi test trình duyệt thật (`http://10.79.56.1:5000`)**:
   - `.field-row { display: flex; }` ghi đè `[hidden]` → đã thêm `[hidden] { display: none !important; }`.
   - Nhãn trục X ngoài cùng bên phải trên SVG chart bị xén nhẹ → đã tăng `PAD.right = 44`, `VIEW_H = 330`, canh `text-anchor="start/end"` ở 2 biên.
   - Thông báo toast xếp chồng khi bấm liên tục → giới hạn tối đa 2 toast + `pointer-events: none` trên khung chứa.

---

## 3. Tương Tác Với Các Thư Mục Con Khác

- **`tcp/` (`ce224-tcp.service`)**: Đọc `/run/ce224/live_state.json`, gửi `SET_MODE` / `SET_MOTOR` / `PING` trực tiếp qua `/run/ce224/ctrl.sock`.
- **`hmi_lvgl/` (`ce224-hmi.service`)**: Bơm phím ảo `BTN UP/DOWN/OK/ESC` qua `/run/ce224/hmi.sock`; đồng bộ trạng thái chế độ & bơm 2 chiều qua `ce224-tcp`.
- **`../Database_manager.py` & `SQLite/`**: Đọc `/var/lib/ce224/sensor_data.db` ở chế độ WAL RO; gửi `CHART_REQ` qua `/run/ce224/db.sock` khi nhấn "Đồng bộ lên LCD".
- **`systemd/` & `deploy/`**: Chạy tự động sau reboot bởi `systemd/ce224-web.service`, cài đặt qua `deploy/install_board.sh` và cập nhật qua `deploy/deploy_board.sh`.
- **`../design-system/ce224-smart-irrigation/`**: Nguồn Design System (`MASTER.md`, `tokens.json`, `tokens.css`).

---

## 4. Thứ Tự Đọc File Code Trong `web_flask/` (Đầy Đủ 100%)

1. **[`config.py`](./config.py)** — Cấu hình đường dẫn IPC/DB, cổng `5000` và biến môi trường.
2. **[`ipc_bridge.py`](./ipc_bridge.py)** — Đọc `live_state.json` (tmpfs), RPC Unix `ctrl.sock`, `hmi.sock`, `db.sock`.
3. **[`db_repo.py`](./db_repo.py)** — Kho đọc SQLite WAL chỉ đọc, biểu đồ, phân trang, xuất CSV an toàn, SQL Explorer 5 lớp bảo vệ.
4. **[`app.py`](./app.py)** — Flask App Factory, security headers (CSP/CSRF/RateLimit), toàn bộ REST API `/api/*`.
5. **[`run_server.py`](./run_server.py)** — WSGI Waitress production runner + `sd_notify` / systemd Watchdog.
6. **[`templates/index.html`](./templates/index.html)** — Bố cục 4 tab ngữ nghĩa WCAG 2.1 AA (Tổng quan, Điều khiển & LCD, Biểu đồ, SQLite).
7. **[`static/css/tokens.css`](./static/css/tokens.css)** → **[`static/css/app.css`](./static/css/app.css)** — Design tokens 3 lớp (Dark/Light) & CSS responsive mobile-first.
8. **[`static/js/api.js`](./static/js/api.js)** → **[`static/js/chart.js`](./static/js/chart.js)** → **[`static/js/app.js`](./static/js/app.js)** — Client API, biểu đồ SVG tương tác offline, controller giao diện.
9. **[`tests/test_web_flask.py`](./tests/test_web_flask.py)** — 15 unit/integration tests kiểm chứng toàn bộ API, IPC giả lập và bảo mật SQL.
10. **[`requirements.txt`](./requirements.txt)** — Khai báo phụ thuộc tối giản (`Flask`, `waitress`).
