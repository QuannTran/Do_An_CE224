# HƯỚNG DẪN CHẠY & KIỂM THỬ REST API BẰNG POSTMAN (KHÔNG CẦN FRONTEND)

Tài liệu này hướng dẫn từng bước khởi chạy máy chủ **`webflask_mvc`** (kiến trúc **OOP Python + Web API MVC**, tầng View trả JSON / CSV / Ảnh biểu đồ SVG) và kiểm thử toàn bộ 28 kịch bản trên **Postman** mà không cần bất kỳ giao diện HTML nào.

---

## 1. Cài đặt và Khởi chạy máy chủ

Thư mục `webflask_mvc/` hoàn toàn tách biệt với `web_flask/` cũ và mặc định chạy trên cổng **`5001`** (không xung đột cổng `5000` của giao diện web cũ).

### Cách A — Chạy trực tiếp trên Windows để test/demo Postman (không cần cắm Orange Pi)
Mở PowerShell tại `C:\Users\Quan\Documents\Do_An_CE224\Orangepizero3w\webflask_mvc`:

```powershell
# 1. Tạo môi trường ảo (chỉ làm 1 lần đầu)
python -m venv .venv
.\.venv\Scripts\Activate.ps1
pip install -r requirements.txt

# 2. Chạy máy chủ ở chế độ mô phỏng phần cứng (tự tạo DB mẫu 2 bảng cục bộ nếu chưa có)
python run_server.py --port 5001 --mock-ipc
```

> **Lưu ý:** Nếu bạn đã chép file `sensor_data.db` thật từ Orange Pi về Windows (ví dụ đặt tại `C:\temp\sensor_data.db`), chỉ cần truyền thêm `--db C:\temp\sensor_data.db` — server sẽ mở ở chế độ **CHỈ ĐỌC (`?mode=ro`)**, tuyệt đối không sửa một byte nào của file dữ liệu thật!

### Cách B — Chạy trực tiếp trên Orange Pi Zero 3W với dữ liệu & phần cứng thật
```bash
cd /path/to/Orangepizero3w/webflask_mvc
pip3 install -r requirements.txt
python3 run_server.py --port 5001 --unix-ipc --db /var/lib/ce224/sensor_data.db
```
Sau đó mở Postman trên máy tính cùng mạng LAN và đổi biến `base_url` từ `http://127.0.0.1:5001` thành `http://<IP_ORANGE_PI>:5001`.

---

## 2. Import Collection vào Postman (1 click)

1. Mở ứng dụng **Postman** -> bấm nút **Import** (góc trên bên trái).
2. Chọn tệp: `webflask_mvc/postman/CE224_WebFlask_MVC.postman_collection.json`.
3. Kiểm tra biến Collection (`Variables`):
   - `base_url` = `http://127.0.0.1:5001` (hoặc IP Orange Pi).
   - `admin_token` và `user_token` sẽ **TỰ ĐỘNG điền** nhờ script trong request `2.2` và `2.3`.

---

## 3. Tài khoản cấu hình sẵn & Ma trận Phân quyền (3 nhóm User)

| Vai trò | Tên đăng nhập | Mật khẩu | Phạm vi quyền hạn |
| :--- | :--- | :--- | :--- |
| **GUEST** (Khách) | *(Không cần đăng nhập)* | — | `GET /`, `/api/health`, `/api/live`, `/api/charts`, `/api/charts/image`, `/api/db/readings` |
| **USER** (Đã đăng ký) | `operator` | `User@123` | Quyền GUEST + Điều khiển bơm/chế độ (`/api/control/*`), Phím ảo LCD & `chart.bin` (`/api/hmi/*`), Tổng quan/Lịch sử tưới/Xuất CSV, Hồ sơ & Đổi mật khẩu cá nhân |
| **ADMIN** (Quản trị viên) | `admin` | `Admin@123` | Toàn quyền USER + CRUD Tài khoản (`GET/POST/PUT/DELETE /api/users*`) + Read-Only SQL Explorer 5 lớp (`POST /api/db/query`) |

---

## 4. Kịch bản Demo chuẩn 6 bước trên Postman (Chụp hình đưa vào Phụ lục Hình báo cáo)

### Bước 1 — Kiểm thử nhóm Công khai (`GUEST`, không cần Token)
1. Gọi **`1.2 GET /api/health`** -> Kiểm tra `"ok": true`, `"db_ok": true`, `"tcp_ctrl_ok": true`.
2. Gọi **`1.3 GET /api/live`** -> Xem trực tiếp các số liệu: `temperature` (°C), `air_humidity` (%), `soil_humidity` (%), `face_label`, `motor_state`, `auto_mode`.
3. Gọi **`1.4 GET /api/charts?metric=soil_humidity&rangeMode=DAYS&days=1`** -> Xem chuỗi số liệu JSON & bộ thống kê `min/max/avg/last`.
4. Gọi **`1.6 GET /api/charts/image?source=db&metric=soil_humidity&rangeMode=DAYS&days=1`**:
   - Chuyển khung Response trong Postman sang tab **`Preview`** -> **Xem trực tiếp biểu đồ ảnh SVG vẽ từ bảng `sensor_readings`!**
   - Thử đổi `metric=all` để xem biểu đồ 3 đường (Nhiệt độ + Độ ẩm không khí + Độ ẩm đất) cùng lúc.
   - Gọi **`1.7 GET /api/charts/image?source=chart_bin`** để xem biểu đồ ảnh được giải mã trực tiếp từ tệp nhị phân 600 byte `/run/ce224/chart.bin` (có kiểm tra CRC32)!

### Bước 2 — Kiểm thử Đăng ký, Đăng nhập & Bảo mật tài khoản
1. Gọi **`2.1 POST /api/auth/register`** -> Nhận `201 Created`, vai trò tự gán `USER`, **không bao giờ trả về `password_hash`**.
2. Gọi **`2.2 POST /api/auth/login`** (tài khoản `admin` / `Admin@123`) -> Nhận `200 OK` + `access_token`; Postman tự lưu vào biến `{{admin_token}}`.
3. Gọi **`2.3 POST /api/auth/login`** (tài khoản `operator` / `User@123`) -> Tự lưu vào biến `{{user_token}}`.
4. Gọi **`2.4 GET /api/auth/me`** -> Xem hồ sơ và danh sách quyền `permissions`.
5. Thử gọi **`GET /api/users`** khi **không gắn header `Authorization`** -> Hệ thống chặn với **`401 UNAUTHORIZED`**.

### Bước 3 — Kiểm thử Phân quyền RBAC & CRUD Tài khoản (`GET / POST / PUT / DELETE`)
1. Gọi **`3.1 GET /api/users`** với `Bearer {{user_token}}` -> Hệ thống chặn với **`403 FORBIDDEN`** (chứng minh phân quyền hoạt động đúng).
2. Gọi **`3.2 GET /api/users`** với `Bearer {{admin_token}}` -> Trả về danh sách tài khoản hiện có.
3. Gọi **`3.3 POST /api/users`** -> Admin tạo tài khoản `kythuat02` (`201 Created`).
4. Gọi **`3.4 GET /api/users/kythuat02`** -> Tra cứu chi tiết tài khoản vừa tạo (`200 OK`).
5. Gọi **`3.5 PUT /api/users/kythuat02`** -> Cập nhật họ tên & nâng quyền sang `ADMIN` (`200 OK`).
6. Gọi **`3.6 DELETE /api/users/kythuat02`** -> Xóa tài khoản (`200 OK`).

### Bước 4 — Kiểm thử Điều khiển Bơm & Bất biến An toàn
1. Gọi **`4.2 PUT /api/control/mode`** với `{"mode": "AUTO"}` -> Trả `"auto_mode": 1`.
2. Gọi **`4.3 PUT /api/control/motor`** với `{"motor_state": 1}` -> Bật bơm thành công **VÀ tự động ép `"auto_mode": 0` (MANUAL)** đúng bất biến an toàn của hệ nhúng!
3. Gọi **`4.4 POST /api/control/emergency-stop`** -> Tắt bơm tức thì (`motor_state: 0`, `auto_mode: 0`, không bị rate limit).
4. Gọi **`4.5 DELETE /api/control/override`** -> Hủy chế độ thủ công, đưa hệ thống an toàn về `AUTO`.

### Bước 5 — Kiểm thử Màn hình LCD HMI & `chart.bin`
1. Gọi **`5.1 POST /api/hmi/button`** với `{"button": "OK"}` -> Nhận `"sent": "BTN OK"`.
2. Gọi **`5.2 POST /api/hmi/chart-sync`** (`metric: "temperature"`) -> Đồng bộ biểu đồ nhiệt độ vào `chart.bin`.
3. Gọi **`5.3 GET /api/hmi/chart-bin`** -> Xem chi tiết gói 600 byte đã giải mã (`abi_bytes: 600`, `crc_valid: true`, `values`, `x_ticks`).
4. Gọi lại **`1.7 GET /api/charts/image?source=chart_bin`** -> Biểu đồ ảnh chuyển sang màu đỏ hiển thị Nhiệt độ!

### Bước 6 — Kiểm thử SQLite WAL Chỉ đọc, CSV & SQL Explorer 5 lớp
1. Gọi **`6.1 GET /api/db/overview`** -> Xem thông tin dung lượng DB/WAL và DDL của đúng 2 bảng `sensor_readings`, `watering_log`.
2. Gọi **`6.2 GET /api/db/watering-log`** -> Xem nhật ký bật/tắt bơm kèm trường tính toán `duration_sec`.
3. Gọi **`6.3 GET /api/db/export?table=watering_log`** -> Tải xuống file CSV UTF-8 an toàn.
4. Gọi **`6.4 POST /api/db/query`** (SELECT thống kê) -> Trả về bảng kết quả + `elapsedMs`.
5. Gọi **`6.5 POST /api/db/query`** với `"sql": "DROP TABLE sensor_readings"` -> Hệ thống chặn cứng **`403 FORBIDDEN_SQL`** (chứng minh 5 lớp phòng vệ chỉ đọc hoạt động chính xác).
