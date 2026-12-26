**ĐẠI HỌC QUỐC GIA TP. HỒ CHÍ MINH**  
**TRƯỜNG ĐẠI HỌC CÔNG NGHỆ THÔNG TIN**

---

# **XÂY DỰNG RESTFUL WEB API THEO MÔ HÌNH MVC VÀ HƯỚNG ĐỐI TƯỢNG PYTHON CHO HỆ THỐNG GIÁM SÁT, ĐIỀU KHIỂN TƯỚI CÂY THÔNG MINH**

| Nhóm [XX] | | | |
| :--- | :---: | :---: | :---: |
| **Sinh viên thực hiện:** | | | |
| **STT** | **Họ tên** | **MSSV** | **Ngành** |
| 1 | [Nguyễn Văn A] | [2252XXXX] | [Kỹ thuật Máy tính] |
| 2 | [Trần Thị B] | [2252XXXX] | [Kỹ thuật Máy tính] |
| 3 | [Lê Văn C] | [2252XXXX] | [Kỹ thuật Máy tính] |

**TP. HỒ CHÍ MINH – [MM/YYYY]**

---

# 1. GIỚI THIỆU

Đề tài xây dựng máy chủ **RESTful Web API (Backend API Server, không cần giao diện frontend)** phục vụ giám sát dữ liệu môi trường (nhiệt độ, độ ẩm không khí, độ ẩm đất), điều khiển máy bơm tưới cây từ xa, tương tác màn hình LCD vật lý và quản lý tài khoản phân quyền cho hệ thống Tưới Cây Thông Minh chạy trên bo mạch Orange Pi Zero 3W. Giải pháp được phát triển bằng ngôn ngữ **Python 3** kết hợp **Flask**, máy chủ WSGI đa luồng **Waitress**, cơ sở dữ liệu **SQLite ở chế độ WAL chỉ đọc**, giao tiếp liên tiến trình **Unix Domain Socket (IPC)** và tuân thủ nghiêm ngặt **Lập trình hướng đối tượng (OOP)** cùng mô hình **Web API MVC** (tầng View xuất chuỗi JSON qua `jsonify(...)`, luồng CSV và ảnh biểu đồ vector SVG). Kết quả đạt được là gói mã nguồn độc lập `webflask_mvc` cung cấp đầy đủ **28 tuyến RESTful API** (bao phủ bốn phương thức `GET`, `POST`, `PUT`, `DELETE`) với ba đối tượng người dùng (`ADMIN`, `USER`, `GUEST`), xác thực mật khẩu băm PBKDF2-SHA256 kèm Bearer Token HMAC-SHA256, hỗ trợ tự động chuyển đổi giữa phần cứng thật trên Orange Pi và chế độ mô phỏng trên Windows, đạt tỷ lệ kiểm thử tự động 100% và kiểm chứng hoàn chỉnh trên Postman.

Trong đề tài này, chúng tôi **tự phân tích, thiết kế và tái cấu trúc toàn bộ kiến trúc OOP + MVC** không sao chép đề tài mẫu bên ngoài, đồng thời kế thừa trực tiếp tệp dữ liệu thực nghiệm SQLite (`sensor_data.db` gồm hai bảng `sensor_readings` và `watering_log`) cùng giao thức IPC nhị phân/JSON của hệ thống tưới cây nhúng CE224 do chính nhóm phát triển trước đó. Nhóm tạo thư mục mới `Orangepizero3w/webflask_mvc` tách biệt hoàn toàn với phiên bản cũ `web_flask` (vốn gắn liền giao diện HTML/JS), nhằm bảo toàn nguyên vẹn toàn bộ nghiệp vụ cốt lõi đã kiểm nghiệm trên phần cứng thật đồng thời mở rộng đầy đủ hệ thống đăng ký, đăng nhập, quản lý tài khoản CRUD, phân quyền RBAC, kết xuất biểu đồ dạng ảnh SVG từ dữ liệu SQLite/tệp `chart.bin` và tầng Adapter mô phỏng phục vụ kiểm thử trực tiếp trên Postman.

---

# 2. MÔ TẢ CƠ SỞ DỮ LIỆU VÀ NGUỒN DỮ LIỆU HỆ THỐNG

Để tận dụng trực tiếp toàn bộ lịch sử đo cảm biến đã thu thập từ các đợt chạy thử nghiệm thực tế trên Orange Pi Zero 3W mà không gây xung đột với tiến trình ghi dữ liệu `Database_manager.py`, hệ thống tái sử dụng tệp cơ sở dữ liệu SQLite WAL có sẵn (`sensor_data.db`) ở chế độ chỉ đọc (`?mode=ro` kết hợp `PRAGMA query_only = ON`). Riêng dữ liệu tài khoản người dùng phục vụ xác thực và phân quyền được quản lý bởi lớp OOP `UserRepository` tách rời khỏi `sensor_data.db` (khởi tạo sẵn các tài khoản mặc định và hỗ trợ lưu tùy chọn sang tệp JSON cục bộ bằng ghi nguyên tử `.tmp -> replace`).

Cấu trúc lược đồ hai bảng SQLite kế thừa từ bo mạch nhúng cùng mối liên kết logic với tầng quản trị người dùng và tệp trạng thái thời gian thực được minh họa trong **Hình 1** dưới đây.

```mermaid
erDiagram
    SENSOR_READINGS {
        INTEGER id PK "Khóa chính tự tăng"
        TEXT timestamp "Mốc thời gian ISO-8601 (Index)"
        REAL temperature "Nhiệt độ môi trường (°C)"
        REAL air_humidity "Độ ẩm không khí (%)"
        REAL soil_humidity "Độ ẩm đất (%)"
        INTEGER face_state "Mã biểu cảm 0..4 (SAD/NORMAL/HAPPY/HOT/FAULT)"
        DATETIME created_at "Thời điểm ghi vào SQLite"
    }

    WATERING_LOG {
        INTEGER id PK "Khóa chính tự tăng"
        TEXT start_time "Thời điểm bắt đầu bật bơm (Index)"
        TEXT end_time "Thời điểm tắt bơm (NULL nếu đang chạy)"
        TEXT mode "Chế độ tưới: AUTO hoặc MANUAL"
        TEXT source "Nguồn phát lệnh: TCP / HMI / WEB / WEB_ESTOP"
        REAL trigger_humidity "Độ ẩm đất tại thời điểm kích hoạt (%)"
    }

    USER_ACCOUNT_STORE {
        TEXT username PK "Tên đăng nhập duy nhất (chữ thường 3..32 ký tự)"
        TEXT full_name "Họ tên tiếng Việt có dấu"
        TEXT role "Vai trò phân quyền: ADMIN hoặc USER"
        TEXT password_hash "Chuỗi băm PBKDF2-HMAC-SHA256 kèm salt"
        TEXT email "Địa chỉ email liên hệ"
        BOOLEAN is_active "Trạng thái kích hoạt tài khoản"
        TEXT created_at "Thời điểm tạo tài khoản"
        TEXT updated_at "Thời điểm cập nhật gần nhất"
    }

    USER_ACCOUNT_STORE ||--o{ WATERING_LOG : "phát lệnh qua /api/control/*"
    SENSOR_READINGS ||--o{ WATERING_LOG : "kích hoạt tưới theo độ ẩm đất"
```

*Hình 1. Lược đồ cơ sở dữ liệu SQLite WAL (2 bảng kế thừa từ Orange Pi) và kho thực thể tài khoản người dùng.*

Như thể hiện ở **Hình 1**, dữ liệu hệ thống được phân tách thành ba khối có chu kỳ ghi và yêu cầu bảo vệ khác nhau nhằm bảo đảm tuổi thọ thẻ nhớ Flash trên bo mạch nhúng (nguyên tắc *Zero Flash Wear*):

- **Bảng `sensor_readings` (trong `sensor_data.db`):** Lưu trữ lịch sử chuỗi thời gian các thông số môi trường thực tế gồm nhiệt độ (`temperature`, °C), độ ẩm không khí (`air_humidity`, %), độ ẩm đất (`soil_humidity`, %) và trạng thái biểu cảm (`face_state` nhận giá trị từ `0` đến `4` khớp 1:1 với màn hình LCD LVGL). Bảng được đánh chỉ mục `idx_sensor_ts` trên cột `timestamp` giúp các truy vấn lọc khoảng thời gian `TIME`/`DAYS` và phân trang phản hồi nhanh ngay cả trên CPU ARM nhúng.
- **Bảng `watering_log` (trong `sensor_data.db`):** Ghi nhận từng phiên đóng/ngắt máy bơm với thời điểm bắt đầu (`start_time`), thời điểm kết thúc (`end_time`), chế độ vận hành (`AUTO` hoặc `MANUAL`), nguồn phát lệnh (`TCP`, `HMI`, `WEB`, `WEB_ESTOP`) và độ ẩm đất kích hoạt (`trigger_humidity`). Khi truy xuất qua tầng Model (`WateringEvent`), hệ thống tự động tính thêm thuộc tính suy diễn `duration_sec` (thời lượng tưới tính bằng giây, kẹp không âm) mà không cần lưu dư thừa cột trong CSDL.
- **Kho tài khoản `UserAccount` (lưu tách rời khỏi `sensor_data.db`):** Do ràng buộc không chỉnh sửa cấu trúc hai bảng gốc đang chạy trên Orange Pi, nhóm thiết kế thực thể `UserAccount` quản lý qua `UserRepository` (lưu bộ nhớ an toàn đa luồng kèm tùy chọn đồng bộ tệp JSON cục bộ). Cách tiếp cận này giữ toàn vẹn dữ liệu thực nghiệm có sẵn, đồng thời đáp ứng trọn vẹn nghiệp vụ đăng ký, đăng nhập, đổi mật khẩu và CRUD tài khoản của Chủ đề 2.
- **Tệp dữ liệu thời gian thực trên RAM tmpfs (`/run/ce224/live_state.json` và `/run/ce224/chart.bin`):** Chứa số liệu đo mỗi 2 giây và khối biểu đồ nhị phân đúng 600 byte kèm mã kiểm tra toàn vẹn IEEE 802.3 CRC32 do `Database_manager.py` kết xuất, cho phép API vừa trả số liệu tức thời vừa giải mã vẽ trực tiếp ảnh biểu đồ SVG giống màn hình LCD.

---

# 3. PHÂN TÍCH CHỨC NĂNG VÀ DANH SÁCH RESTFUL API

## 3.1. Phân quyền đối tượng người dùng và sơ đồ chức năng

Hệ thống triển khai cơ chế kiểm soát truy cập theo vai trò (RBAC) cho **ba nhóm đối tượng người dùng** nhằm bảo vệ đường điều khiển máy bơm vật lý và truy vấn CSDL:

1. **Khách (`GUEST` — không cần đăng nhập):** Được phép gọi các API công khai dạng chỉ đọc để kiểm tra tình trạng máy chủ (`GET /`, `GET /api/health`), theo dõi thông số cảm biến thời gian thực (`GET /api/live`), xem biểu đồ số liệu JSON (`GET /api/charts`), xem biểu đồ dạng ảnh SVG (`GET /api/charts/image`), tra cứu lịch sử bản ghi cảm biến (`GET /api/db/readings`), đăng ký tài khoản (`POST /api/auth/register`) và đăng nhập (`POST /api/auth/login`).
2. **Người dùng đã đăng ký (`USER` — tài khoản mẫu `operator`):** Sau khi đăng nhập nhận Bearer Token, người dùng thừa hưởng mọi quyền của `GUEST` và được mở khóa các chức năng vận hành gồm xem hồ sơ và đổi mật khẩu cá nhân, điều khiển chế độ `AUTO`/`MANUAL`, bật/tắt bơm thủ công, dừng khẩn cấp (`E-STOP`), hủy ghi đè thủ công, bơm phím ảo LCD, đồng bộ và đọc tệp `chart.bin`, xem tổng quan CSDL, nhật ký tưới và tải tệp CSV an toàn.
3. **Quản trị viên (`ADMIN` — tài khoản mẫu `admin`):** Có toàn bộ quyền hạn của `USER`, bổ sung độc quyền quản trị vòng đời tài khoản CRUD (`GET`, `POST`, `PUT`, `DELETE` trên `/api/users`) và thực thi truy vấn tùy ý trên **Read-Only SQL Explorer 5 lớp bảo vệ** (`POST /api/db/query`).

Phân cấp chức năng gắn với ba đối tượng người dùng của hệ thống được tổng hợp trong **Hình 2**.

```mermaid
flowchart LR
    GUEST["Khách (GUEST)<br/>Không cần Token"]
    USER["Người dùng đã đăng ký (USER)<br/>Bearer Token (operator)"]
    ADMIN["Quản trị viên (ADMIN)<br/>Bearer Token (admin)"]

    subgraph G1["Nhóm 1: Giám sát & Biểu đồ công khai"]
        F1["Xem danh mục API & Health check"]
        F2["Đọc Telemetry 2s (Nhiệt độ, Ẩm KK, Ẩm đất)"]
        F3["Xem biểu đồ số JSON & Ảnh SVG (DB / chart.bin)"]
        F4["Phân trang lịch sử sensor_readings"]
    end

    subgraph G2["Nhóm 2: Xác thực & Hồ sơ cá nhân"]
        F5["Đăng ký tài khoản (ép role USER)"]
        F6["Đăng nhập (PBKDF2 -> Bearer Token)"]
        F7["Xem hồ sơ, Đổi mật khẩu, Đăng xuất thu hồi Token"]
    end

    subgraph G3["Nhóm 3: Điều khiển Bơm & LCD HMI"]
        F8["Xem trạng thái & Đổi chế độ AUTO/MANUAL"]
        F9["Bật/Tắt bơm thủ công (luôn ép MANUAL)"]
        F10["Dừng khẩn cấp E-STOP (không rate-limit) & Hủy override"]
        F11["Bơm phím ảo LCD & Đồng bộ / Giải mã chart.bin CRC32"]
    end

    subgraph G4["Nhóm 4: Báo cáo Lịch sử & Xuất CSV"]
        F12["Xem tổng quan SQLite WAL & Nhật ký watering_log"]
        F13["Xuất tệp CSV chống Formula Injection"]
    end

    subgraph G5["Nhóm 5: Quản trị cấp cao (Chỉ ADMIN)"]
        F14["CRUD Tài khoản & Phân quyền (GET/POST/PUT/DELETE)"]
        F15["Read-Only SQL Explorer (5 lớp bảo vệ độc lập)"]
    end

    GUEST --> F1 & F2 & F3 & F4 & F5 & F6
    USER --> F1 & F2 & F3 & F4 & F7 & F8 & F9 & F10 & F11 & F12 & F13
    ADMIN --> G1 & G2 & G3 & G4 & F14 & F15
```

*Hình 2. Sơ đồ phân rã chức năng và ma trận phân quyền cho ba đối tượng người dùng.*

Từ **Hình 2**, toàn bộ ứng dụng được tổ chức thành **15 chức năng nghiệp vụ chính** gom trong 5 cụm chức năng rõ ràng. Nhờ phân tách giữa nhóm chỉ đọc công khai và nhóm tác động phần cứng/quản trị yêu cầu Bearer Token, hệ thống ngăn chặn hoàn toàn rủi ro người lạ trong mạng LAN tự ý bật máy bơm hoặc truy vấn trực tiếp vào SQLite.

## 3.2. Danh sách đầy đủ các API URL theo Chủ đề 2

Bảng 1 liệt kê toàn bộ **28 tuyến RESTful API** (trên 26 đường dẫn, trong đó `/api/control/mode` và `/api/control/motor` hỗ trợ đồng thời cả `POST` giữ tương thích ngược với `web_flask` cũ và `PUT` theo chuẩn RESTful cập nhật trạng thái).

| STT | Phương thức | Đường dẫn API URL | Vai trò | Mô tả chức năng chính |
| :---: | :---: | :--- | :---: | :--- |
| 1 | `GET` | `/` | GUEST | Trả danh mục toàn bộ REST API và thông số cấu hình dạng JSON |
| 2 | `GET` | `/api/health` | GUEST | Kiểm tra sống IPC `ctrl.sock` (đo độ trễ ms), SQLite RO, Auth, ESP32 |
| 3 | `GET` | `/api/live` | GUEST | Đọc telemetry tức thời (nhiệt độ, ẩm KK, ẩm đất, cờ `stale > 15s`) |
| 4 | `POST` | `/api/auth/register` | GUEST | Tự đăng ký tài khoản mới (băm PBKDF2, luôn ép vai trò `USER`) |
| 5 | `POST` | `/api/auth/login` | GUEST | Xác thực mật khẩu và cấp phát Bearer Token HMAC-SHA256 |
| 6 | `POST` | `/api/auth/logout` | USER/ADMIN | Đăng xuất và đưa mã `jti` vào danh sách thu hồi tức thì |
| 7 | `GET` | `/api/auth/me` | USER/ADMIN | Xem thông tin tài khoản hiện tại và danh sách quyền `permissions` |
| 8 | `PUT` | `/api/auth/me/password` | USER/ADMIN | Người dùng tự đổi mật khẩu sau khi xác minh mật khẩu cũ |
| 9 | `GET` | `/api/users` | ADMIN | Liệt kê danh sách tài khoản (hỗ trợ lọc `?role=` và `?is_active=`) |
| 10 | `GET` | `/api/users/<username>` | ADMIN | Xem chi tiết thông tin một tài khoản (ẩn hoàn toàn chuỗi hash) |
| 11 | `POST` | `/api/users` | ADMIN | Quản trị viên tạo tài khoản mới (`ADMIN` hoặc `USER`) -> HTTP `201` |
| 12 | `PUT` | `/api/users/<username>` | ADMIN | Cập nhật họ tên, email, vai trò, kích hoạt hoặc đặt lại mật khẩu |
| 13 | `DELETE` | `/api/users/<username>` | ADMIN | Xóa tài khoản (chống tự xóa chính mình và xóa Admin cuối cùng) |
| 14 | `GET` | `/api/control/state` | USER/ADMIN | Xem trạng thái tức thời của máy bơm và chế độ `AUTO`/`MANUAL` |
| 15–16 | `POST`, `PUT` | `/api/control/mode` | USER/ADMIN | Chuyển đổi chế độ tưới `AUTO` (`1`) / `MANUAL` (`0`) |
| 17–18 | `POST`, `PUT` | `/api/control/motor` | USER/ADMIN | Bật/Tắt bơm thủ công (bất biến an toàn luôn ép `auto_mode=0`) |
| 19 | `POST` | `/api/control/emergency-stop` | USER/ADMIN | Dừng khẩn cấp máy bơm tức thì (`WEB_ESTOP`, không rate-limit) |
| 20 | `DELETE` | `/api/control/override` | USER/ADMIN | Hủy ghi đè thủ công: ngắt bơm an toàn và khôi phục chế độ `AUTO` |
| 21 | `POST` | `/api/hmi/button` | USER/ADMIN | Bơm sự kiện 4 phím ảo `UP`/`DOWN`/`OK`/`ESC` vào màn hình LCD |
| 22 | `POST` | `/api/hmi/chart-sync` | USER/ADMIN | Gửi `CHART_REQ` qua `db.sock` đồng bộ biểu đồ lên LCD (`chart.bin`) |
| 23 | `GET` | `/api/hmi/chart-bin` | USER/ADMIN | Đọc, kiểm chứng CRC32 và giải mã khối nhị phân 600B `chart.bin` |
| 24 | `GET` | `/api/charts` | GUEST | Chuỗi số liệu thời gian (`TIME`/`DAYS`, `all`, xuống mẫu + thống kê) |
| 25 | `GET` | `/api/charts/image` | GUEST | Kết xuất trực tiếp biểu đồ ảnh SVG từ `sensor_readings` hoặc `chart.bin` |
| 26 | `GET` | `/api/db/overview` | USER/ADMIN | Thống kê dung lượng DB/WAL, tổng bản ghi và DDL 2 bảng gốc |
| 27 | `GET` | `/api/db/readings` | GUEST | Phân trang `sensor_readings` kèm lọc ngày `from`/`to`, `faceState` |
| 28 | `GET` | `/api/db/watering-log` | USER/ADMIN | Phân trang `watering_log` kèm lọc `mode`, `source`, tính `duration_sec` |
| 29 | `GET` | `/api/db/export` | USER/ADMIN | Xuất tệp CSV UTF-8 an toàn (vô hiệu hóa CSV Formula Injection) |
| 30 | `POST` | `/api/db/query` | ADMIN | Read-Only SQL Explorer được bảo vệ bởi 5 lớp phòng thủ độc lập |

*(Ghi chú: Tổng cộng gồm 28 đường dẫn duy nhất tương ứng 30 cặp phương thức-đường dẫn nếu tính tách riêng `POST` và `PUT` cho hai endpoint điều khiển).*

## 3.3. Nhận xét và đánh giá chức năng hài lòng nhất

Trong toàn bộ 15 chức năng đã xây dựng, chức năng nhóm hài lòng nhất là **cụm truy vấn an toàn Read-Only SQL Explorer 5 lớp (`POST /api/db/query`) kết hợp kết xuất biểu đồ đa dạng thức (số liệu JSON tại `GET /api/charts` và ảnh vector SVG tại `GET /api/charts/image` đọc trực tiếp cả SQLite lẫn khối nhị phân 600 byte `chart.bin`)**. Lý do đánh giá cao chức năng này nằm ở ba khía cạnh kỹ thuật rõ rệt:

- **Phòng thủ chiều sâu (Defense-in-Depth) chặt chẽ:** Không chỉ dừng ở phân quyền `@require_admin()` và giới hạn tần suất riêng (`25 req/10s`), câu lệnh SQL người dùng gửi còn đi qua đủ 5 hàng rào độc lập (bộ quét ký tự chặn stacked queries `;`, regex allowlist từ khóa đầu, mở URI `?mode=ro` kèm `PRAGMA query_only=ON`, bộ cấp quyền mức nhân C `sqlite3.set_authorizer` theo chính sách mặc định từ chối, và bộ ngắt `set_progress_handler` giới hạn 50.000 bước máy ảo SQLite VM chống truy vấn đệ quy vô tận).
- **Khai thác trọn vẹn hợp đồng nhị phân hệ nhúng:** API `GET /api/charts/image?source=chart_bin` giải mã chính xác cấu trúc C 600 byte Little-Endian, kiểm chứng toàn vẹn IEEE 802.3 CRC32 rồi kết xuất ảnh SVG thuần Python không cần thư viện đồ họa nặng (`matplotlib`), giúp xem ngay biểu đồ sắc nét trên tab *Preview* của Postman trong khi vẫn giữ mức RAM gọn nhẹ phù hợp bo mạch Orange Pi Zero 3W.
- **Bảo toàn độ chính xác thống kê:** Thuật toán *Bucket Averaging* luôn giữ nguyên điểm đầu/cuối chuỗi thời gian và tính các chỉ số `min`, `max`, `avg`, `last` trên tập dữ liệu thô trước khi xuống mẫu.

---

# 4. THIẾT KẾ HỆ THỐNG THEO HƯỚNG ĐỐI TƯỢNG VÀ MÔ HÌNH MVC

## 4.1. Sơ đồ lớp hướng đối tượng (Class Diagram)

Toàn bộ mã nguồn trong `webflask_mvc` được xây dựng xoay quanh bốn tính chất cốt lõi của Lập trình hướng đối tượng (OOP): **Trừu tượng hóa** (các lớp cơ sở `ABC` như `BaseEntity`, `BaseRepository`, `BaseIpcGateway`, `BaseApiView`, `BaseController`), **Đóng gói** (che giấu `_password_hash` trong `UserAccount`, khóa đồng bộ `_lock` và cấu hình bất biến `frozen=True`), **Kế thừa** (các lớp cụ thể thừa kế hành vi chung như kiểm tra JSON đầu vào, xử lý IP client) và **Đa hình** (tầng Controller tương tác đồng nhất qua giao diện `BaseIpcGateway` hoặc `BaseApiView` mà không phụ thuộc lớp cài đặt cụ thể).

Mối quan hệ kế thừa, hợp thành và phụ thuộc giữa các lớp chính được trình bày trong **Hình 3**.

```mermaid
classDiagram
    class BaseEntity {
        <<abstract>>
        +to_dict() dict
    }
    class UserAccount {
        +username: str
        +full_name: str
        +role: UserRole
        -_password_hash: str
        +is_active: bool
        +verify_password(plaintext) bool
        +set_password(new_plaintext) void
        +to_dict() dict
    }
    class SensorReading {
        +id: int
        +timestamp: str
        +temperature: float
        +air_humidity: float
        +soil_humidity: float
        +face_state: int
        +from_row(row) SensorReading
        +to_dict() dict
    }
    class WateringEvent {
        +id: int
        +start_time: str
        +end_time: str
        +mode: str
        +source: str
        +duration_sec() int
        +to_dict() dict
    }
    class ChartBlobData {
        +chart_seq: int
        +chart_type: int
        +values: list
        +x_ticks: list
        +crc32: int
        +crc_valid: bool
        +to_dict() dict
    }

    BaseEntity <|-- UserAccount
    BaseEntity <|-- SensorReading
    BaseEntity <|-- WateringEvent
    BaseEntity <|-- ChartBlobData

    class BaseRepository {
        <<abstract>>
        +health_check() bool
    }
    class UserRepository {
        -_users: dict
        -_lock: RLock
        +authenticate(u, p) UserAccount
        +create_user(...) UserAccount
        +update_user(...) UserAccount
        +delete_user(...) dict
    }
    class SensorDatabaseRepository {
        +db_path: str
        +get_overview() dict
        +get_charts(...) dict
        +list_readings(...) dict
        +list_watering_log(...) dict
        +export_csv(table) tuple
        +execute_readonly_sql(sql) dict
    }

    BaseRepository <|-- UserRepository
    BaseRepository <|-- SensorDatabaseRepository
    UserRepository "1" o-- "*" UserAccount : quản lý
    SensorDatabaseRepository ..> SensorReading : tạo
    SensorDatabaseRepository ..> WateringEvent : tạo

    class BaseIpcGateway {
        <<abstract>>
        +mode_name() str
        +read_live_state() dict
        +ping_ctrl() tuple
        +send_ctrl_cmd(cmd) tuple
        +send_hmi_button(btn) tuple
        +read_chart_blob() ChartBlobData
    }
    class LinuxUnixIpcGateway {
        -_cfg: MvcConfig
        +read_live_state() dict
        +send_ctrl_cmd(cmd) tuple
    }
    class SimulatedIpcGateway {
        -_auto_mode: int
        -_motor_state: int
        -_lock: Lock
        +read_live_state() dict
        +send_ctrl_cmd(cmd) tuple
    }

    BaseIpcGateway <|-- LinuxUnixIpcGateway
    BaseIpcGateway <|-- SimulatedIpcGateway

    class BaseApiView {
        <<abstract>>
        +render(payload, status) Response
    }
    class JsonApiView {
        +ok(data) Response
        +created(data) Response
        +paginated(items, pg) Response
        +error(code, msg, status) Response
    }
    class CsvApiView {
        +render(payload) Response
    }
    class ChartSvgView {
        +build_svg(data) str
        +render(payload) Response
    }

    BaseApiView <|-- JsonApiView
    BaseApiView <|-- CsvApiView
    BaseApiView <|-- ChartSvgView

    class BaseController {
        <<abstract>>
        #_view: JsonApiView
        #_parse_json_body() tuple
        +build_blueprint() Blueprint
    }
    class AuthController
    class UserController
    class ControlController
    class DatabaseController
    class HmiController
    class SystemController

    BaseController <|-- AuthController
    BaseController <|-- UserController
    BaseController <|-- ControlController
    BaseController <|-- DatabaseController
    BaseController <|-- HmiController
    BaseController <|-- SystemController
```

*Hình 3. Sơ đồ lớp hướng đối tượng (OOP Class Diagram) của gói `webflask_mvc`.*

Qua **Hình 3**, thiết kế phân lớp thể hiện sự tách bạch trách nhiệm rõ ràng theo nguyên lý SOLID:

- **Nhóm Thực thể (`BaseEntity`):** Chuẩn hóa việc tuần tự hóa qua `to_dict()`, bảo đảm mọi thuộc tính mật như `_password_hash` trong `UserAccount` không thể rò rỉ ra tầng API.
- **Nhóm Kho dữ liệu (`BaseRepository`):** Che giấu chi tiết kết nối SQLite WAL chỉ đọc (`_open_readonly` tự đóng kết nối trong `finally` tránh rò rỉ file descriptor) và chi tiết lưu trữ khóa đồng bộ `RLock` của `UserRepository`.
- **Nhóm Cầu nối phần cứng (`BaseIpcGateway`):** Thực hiện đa hình giữa `LinuxUnixIpcGateway` (chạy trên Orange Pi Linux) và `SimulatedIpcGateway` (chạy kiểm thử Postman trên Windows), giúp toàn bộ tầng Controller không chứa bất kỳ lệnh phân nhánh hệ điều hành nào.
- **Nhóm Biểu diễn đầu ra (`BaseApiView`):** Gom toàn bộ định dạng phản hồi về ba lớp chuyên biệt (`JsonApiView`, `CsvApiView`, `ChartSvgView`), giúp thống nhất cấu trúc phong bì JSON `{"ok": true/false, ...}` trên toàn hệ thống.

## 4.2. Áp dụng mô hình Web API MVC và các mẫu thiết kế

Khác với ứng dụng Web MVC truyền thống dùng tệp HTML trong `templates/`, trong mô hình **Web API theo MVC** (Chủ đề 2), tầng **View** đảm nhiệm việc chuyển đổi dữ liệu nghiệp vụ từ tầng **Model** sang định dạng dữ liệu chuẩn hóa trả về cho client (`jsonify(...)` cho JSON, luồng `text/csv` cho CSV và XML `image/svg+xml` cho biểu đồ ảnh). Luồng xử lý một yêu cầu HTTP đi qua ba tầng MVC cùng các lớp bảo mật Middleware được mô tả trong **Hình 4**.

```mermaid
flowchart LR
    CLIENT["Postman / Mobile App / Client"] -->|"HTTP Request<br/>(JSON + Bearer Token)"| MW["Middlewares<br/>CSRF Guard + Rate Limiter<br/>+ AuthMiddleware (RBAC)"]
    MW -->|"Đã xác thực & hợp lệ"| CTRL["[C] Controllers<br/>6 Flask Blueprints<br/>(System, Auth, User,<br/>Control, HMI, Database)"]
    CTRL -->|"Gọi nghiệp vụ"| MODEL["[M] Models<br/>SensorDatabaseRepository<br/>UserRepository + TokenService<br/>BaseIpcGateway (Unix / Mock)"]
    MODEL -->|"Dữ liệu / Thực thể OOP"| CTRL
    CTRL -->|"Giao dữ liệu kết xuất"| VIEW["[V] Views<br/>JsonApiView (jsonify)<br/>CsvApiView / ChartSvgView"]
    VIEW -->|"HTTP Response + Security Headers"| CLIENT
```

*Hình 4. Kiến trúc Web API MVC và luồng điều phối Request–Response trong `webflask_mvc`.*

Bên cạnh MVC, năm **mẫu thiết kế phần mềm (Design Patterns)** được vận dụng nhất quán trong mã nguồn:

1. **Application Factory & Dependency Injection (`app.py`):** Hàm `create_app(cfg, ...)` khởi tạo và tiêm các thành phần Model, View, Middleware vào từng Controller thay vì dùng biến toàn cục, giúp cô lập tuyệt đối giữa môi trường chạy thật và kiểm thử đơn vị.
2. **Strategy / Adapter kết hợp Factory Method (`models/ipc_gateway.py`):** `IpcGatewayFactory.create()` tự động chọn `LinuxUnixIpcGateway` khi chạy trên Orange Pi Linux hoặc `SimulatedIpcGateway` khi chạy trên Windows / truyền cờ `--mock-ipc`.
3. **Repository Pattern (`models/sensor_model.py`, `models/user_model.py`):** Tách logic truy vấn SQLite WAL và thao tác tài khoản khỏi Controller, giữ tầng định tuyến mỏng và dễ bảo trì.
4. **Decorator Pattern (`middlewares/auth_middleware.py`):** Các decorator `@auth.require_auth()` và `@auth.require_admin()` bọc ngoài hàm xử lý route để tách rời hoàn toàn kiểm tra Token HMAC-SHA256 và phân quyền RBAC khỏi nghiệp vụ.
5. **Modular Blueprint Controller (`controllers/`):** Chia 28 tuyến API thành 6 lớp Controller độc lập thừa kế `BaseController`, giúp mỗi tệp gọn gàng dưới 230 dòng và dễ mở rộng.

---

# 5. KIẾN TRÚC TRIỂN KHAI VÀ KIỂM THỬ ỨNG DỤNG

## 5.1. Kiến trúc triển khai đa môi trường

Nhằm bảo đảm không xung đột với giao diện web cũ (`web_flask/` chạy trên cổng `5000`), toàn bộ dịch vụ mới được đóng gói trong thư mục `Orangepizero3w/webflask_mvc/` và lắng nghe mặc định trên cổng **`5001`** thông qua máy chủ WSGI đa luồng **Waitress** (4 luồng worker mặc định, tích hợp nhịp tim `sd_notify` của `systemd`). **Hình 5** mô tả hai kịch bản triển khai song song trên cùng một bộ mã nguồn.

```mermaid
flowchart TB
    POSTMAN["Máy kiểm thử / Postman Client<br/>HTTP REST (GET/POST/PUT/DELETE)"]

    subgraph WIN["Chế độ 1: Kiểm thử & Demo trên Windows (--mock-ipc)"]
        W_SRV["webflask_mvc/run_server.py<br/>Waitress WSGI :5001"]
        W_SIM["SimulatedIpcGateway<br/>(Mô phỏng ESP32, Bơm, LCD, chart.bin)"]
        W_DB["demo_sensor_data.db<br/>(Tự sinh 2 bảng gốc, chỉ đọc ?mode=ro)"]
        W_SRV --> W_SIM
        W_SRV --> W_DB
    end

    subgraph OPI["Chế độ 2: Vận hành thực tế trên Orange Pi Zero 3W (--unix-ipc)"]
        O_SRV["webflask_mvc/run_server.py<br/>Waitress WSGI :5001 + systemd watchdog"]
        O_UNIX["LinuxUnixIpcGateway"]
        O_TCP["ce224_tcp_server (C11)<br/>/run/ce224/ctrl.sock + live_state.json"]
        O_HMI["ce224_hmi (LVGL)<br/>/run/ce224/hmi.sock"]
        O_DBM["Database_manager.py<br/>/run/ce224/db.sock + chart.bin"]
        O_DB["/var/lib/ce224/sensor_data.db<br/>(SQLite WAL 2 bảng có sẵn, ?mode=ro)"]
        O_SRV --> O_UNIX
        O_UNIX --> O_TCP & O_HMI & O_DBM
        O_SRV --> O_DB
        O_DBM --> O_DB
    end

    POSTMAN -.->|"http://127.0.0.1:5001"| W_SRV
    POSTMAN -->|"http://&lt;IP_OrangePi&gt;:5001"| O_SRV
```

*Hình 5. Kiến trúc triển khai hai chế độ (Orange Pi thực tế và Windows mô phỏng) của `webflask_mvc`.*

Qua **Hình 5**, việc tách riêng thư mục `webflask_mvc` cùng cổng `5001` cho phép chạy đồng thời cả giao diện web cũ lẫn REST API MVC mới trên cùng bo mạch Orange Pi Zero 3W mà không khóa lẫn nhau nhờ cơ chế đồng thời của SQLite WAL. Khi trình bày hoặc kiểm thử trên máy tính Windows không cắm bo mạch, máy chủ tự động khởi chạy `SimulatedIpcGateway` và sinh tệp cơ sở dữ liệu mẫu hai bảng cục bộ để mọi API đều trả về dữ liệu nhất quán.

## 5.2. Kiểm thử tự động và kiểm thử API bằng Postman

Công tác kiểm thử được thực hiện theo hai tầng bổ trợ: **(1) Kiểm thử tự động bằng `unittest`** (`tests/test_webflask_mvc.py`, chạy kèm cờ nghiêm ngặt `-W error::ResourceWarning` để bảo đảm 0 rò rỉ kết nối SQLite/socket) và **(2) Kiểm thử đầu cuối qua giao thức HTTP thật trên máy chủ Waitress cùng bộ Postman Collection v2.1** (`postman/CE224_WebFlask_MVC.postman_collection.json`, gồm 6 thư mục kịch bản có sẵn script tự động lưu biến `{{admin_token}}` và `{{user_token}}`). Kết quả tổng hợp các nhóm kiểm thử được trình bày tại **Bảng 2**.

| STT | Nhóm kiểm thử | Phạm vi kiểm chứng chính | Số ca / Assertions | Kết quả |
| :---: | :--- | :--- | :---: | :---: |
| 1 | Công khai & Security Headers | `GET /`, `/api/health`, `/api/live`, CSP, `X-Frame-Options: DENY`, `no-store`, logic phát hiện `stale > 15s` | 3 test case | Đạt 100% |
| 2 | Xác thực & Mật khẩu (Auth) | Đăng ký (chặn nâng quyền `ADMIN`), chống trùng `409`, PBKDF2, đổi mật khẩu, thu hồi Token khi đăng xuất (`401 TOKEN_REVOKED`) | 1 test case tích hợp | Đạt 100% |
| 3 | Phân quyền RBAC & CRUD User | Chặn `GUEST` (`401`), chặn `USER` (`403`), `ADMIN` thực thi đủ `GET/POST/PUT/DELETE`, bảo vệ chống tự xóa & Admin cuối | 1 test case tích hợp | Đạt 100% |
| 4 | Điều khiển bơm & Bất biến an toàn | `POST/PUT /api/control/mode`, `motor` luôn ép `auto_mode=0`, `emergency-stop`, `DELETE /api/control/override`, chặn CSRF (`403`) | 1 test case tích hợp | Đạt 100% |
| 5 | HMI LCD & `chart.bin` CRC32 | Bơm phím ảo `OK`/từ chối phím lạ (`422`), `chart-sync`, giải mã 600B và phát hiện sửa đổi 1 bit hỏng CRC32 | 1 test case tích hợp | Đạt 100% |
| 6 | Biểu đồ JSON/SVG, SQLite & SQL 5 lớp | Biểu đồ số & ảnh SVG (từ DB và `chart.bin`), phân trang, `duration_sec`, chống CSV Formula Injection, chặn 6 mẫu SQL tấn công | 2 test case tích hợp | Đạt 100% |
| 7 | Kiểm thử HTTP trực tiếp (Waitress) | Khởi chạy thực tế `run_server.py --port 5099 --mock-ipc`, gửi chuỗi 20 yêu cầu HTTP giống luồng Postman | 20 assertions HTTP | Đạt 100% |

Toàn bộ 27 tệp Python trong `webflask_mvc` vượt qua bước kiểm tra cú pháp `py_compile`, bộ `unittest` hoàn thành **9/9 ca kiểm thử (0 lỗi, 0 `ResourceWarning`) trong 1,05 giây** và bài kiểm thử HTTP trực tiếp trên Waitress đạt **20/20 khẳng định thành công**. Các ảnh chụp minh chứng kết quả chạy Postman và đoạn mã nguồn minh họa được trình bày đầy đủ tại phần Phụ lục.

---

# 6. KẾT LUẬN

Đề tài đã hoàn thành việc tái cấu trúc toàn bộ dịch vụ web của hệ thống Tưới Cây Thông Minh CE224 sang kiến trúc **RESTful Web API chuẩn Lập trình hướng đối tượng (OOP) và mô hình MVC** trong thư mục độc lập `webflask_mvc`, giữ nguyên toàn bộ nghiệp vụ cốt lõi và không gây xung đột với giao diện web cũ. Hệ thống cung cấp đầy đủ 28 tuyến API phủ trọn bốn phương thức `GET`, `POST`, `PUT`, `DELETE`, bổ sung cơ chế đăng ký, đăng nhập PBKDF2 kèm Bearer Token HMAC-SHA256, phân quyền rõ ràng cho ba nhóm người dùng (`ADMIN`, `USER`, `GUEST`), hỗ trợ chạy mượt mà trên cả Orange Pi thật lẫn môi trường mô phỏng Windows để kiểm thử trực tiếp trên Postman, đạt 100% ở cả kiểm thử tự động `unittest` lẫn kiểm thử HTTP thực tế. Chức năng nhóm hài lòng nhất là cụm **Read-Only SQL Explorer 5 lớp bảo vệ kết hợp kết xuất biểu đồ đa định dạng (JSON số liệu và ảnh vector SVG giải mã từ SQLite lẫn khối nhị phân 600 byte `chart.bin` có kiểm chứng CRC32)**. Hạn chế hiện tại của đồ án là cơ sở dữ liệu SQLite WAL kế thừa trực tiếp từ bo mạch nhúng chỉ bao gồm hai bảng cố định (`sensor_readings`, `watering_log`) để bảo toàn dữ liệu thực nghiệm nên kho tài khoản phải lưu tách rời; ngoài ra danh sách thu hồi Token và bộ giới hạn tần suất lưu trên bộ nhớ tiến trình đơn nhân nên chỉ phù hợp mô hình triển khai đơn tiến trình Waitress trên mạng nội bộ LAN chưa bật mã hóa HTTPS.

---

# TÀI LIỆU THAM KHẢO

1. Erich Gamma, Richard Helm, Ralph Johnson, John Vlissides, Design Patterns: Elements of Reusable Object-Oriented Software, 1994.
2. Flask Official Documentation — Application Factories, Blueprints and JSON Responses. Link: https://flask.palletsprojects.com/en/stable/ (Ngày truy cập 24/12/2026)
3. Python 3.11 Standard Library Documentation — sqlite3, hashlib, hmac, struct and abc. Link: https://docs.python.org/3.11/library/index.html (Ngày truy cập 24/12/2026)
4. SQLite Official Documentation — Write-Ahead Logging (WAL) and Authorizer Callbacks. Link: https://www.sqlite.org/wal.html (Ngày truy cập 24/12/2026)
5. Waitress WSGI Server Official Documentation. Link: https://docs.pylonsproject.org/projects/waitress/en/stable/ (Ngày truy cập 24/12/2026)
6. IETF RFC 9110 — HTTP Semantics (GET, POST, PUT, DELETE and Status Codes). Link: https://datatracker.ietf.org/doc/html/rfc9110 (Ngày truy cập 24/12/2026)
7. OWASP Cheat Sheet Series — REST Security and CSV Injection Prevention. Link: https://cheatsheetseries.owasp.org/ (Ngày truy cập 24/12/2026)

---

# PHỤ LỤC PHÂN CÔNG NHIỆM VỤ

| STT | Thành viên | Nhiệm vụ |
| :---: | :--- | :--- |
| 1 | [Nguyễn Văn A] | Phân tích yêu cầu Chủ đề 2, thiết kế kiến trúc OOP + MVC, xây dựng `config.py`, `app.py`, tầng `models/` (`SensorDatabaseRepository`, `ChartBlobDecoder`, `BaseIpcGateway` và hai lớp Adapter Unix/Mock). |
| 2 | [Trần Thị B] | Thiết kế và cài đặt hệ thống Xác thực & Phân quyền (`UserAccount`, `PasswordHasher` PBKDF2, `TokenService` HMAC-SHA256, `AuthMiddleware`), xây dựng tầng `controllers/` và tầng `views/` (`JsonApiView`, `CsvApiView`, `ChartSvgView`). |
| 3 | [Lê Văn C] | Xây dựng bộ kiểm thử tự động `tests/test_webflask_mvc.py`, biên soạn `CE224_WebFlask_MVC.postman_collection.json`, viết hướng dẫn kiểm thử Postman, tổng hợp sơ đồ thiết kế và hoàn thiện báo cáo đồ án. |

---

# PHỤ LỤC TÓM TẮT KẾT QUẢ - Bắt buộc

| STT | Nội dung | Kết quả |
| :---: | :--- | :--- |
| 1 | Chủ đề | Chủ đề 2: Web Applications — Web API Application / Backend API Server / RESTful API Server (không cần giao diện frontend) |
| 2 | Giải pháp lập trình | Python 3 + Flask + Waitress WSGI, áp dụng Lập trình hướng đối tượng (OOP) và kiến trúc Web API MVC (`models/`, `views/`, `controllers/`, `middlewares/`) kèm các mẫu thiết kế Factory, Repository, Strategy/Adapter và Decorator |
| 3 | Các loại user | **3 đối tượng người dùng:**<br>• Quyền Quản trị viên (`ADMIN`) — User: `admin` / Pass: `Admin@123`<br>• Quyền Người dùng đã đăng ký (`USER`) — User: `operator` / Pass: `User@123` (và hỗ trợ tự đăng ký tài khoản mới qua `POST /api/auth/register`)<br>• Quyền Khách (`GUEST`) — Không cần đăng nhập, xem các API công khai |
| 4 | Số lượng chức năng | 15 chức năng nghiệp vụ chính (gom trong 5 nhóm chức năng) |
| 5 | Chức năng hài lòng nhất | Read-Only SQL Explorer 5 lớp bảo vệ kết hợp kết xuất biểu đồ đa định dạng (JSON số liệu và ảnh vector SVG từ SQLite & `chart.bin` CRC32) — trình bày tại **Mục 3.3 (Trang 6)**, sơ đồ lớp **Hình 3 tại Mục 4.1 (Trang 6)** và sơ đồ MVC **Hình 4 tại Mục 4.2 (Trang 7)** |
| 6 | Số lượng các API | 28 tuyến RESTful API (30 cặp phương thức–đường dẫn, phủ đủ `GET`, `POST`, `PUT`, `DELETE`) |
| 7 | API hài lòng nhất | `POST /api/db/query` (SQL Explorer 5 lớp bảo vệ chỉ đọc) và `GET /api/charts/image` (xuất ảnh biểu đồ SVG trực tiếp từ SQLite hoặc giải mã khối nhị phân 600 byte `chart.bin` kiểm chứng CRC32) |
| 8 | Cơ sở dữ liệu | Kế thừa trực tiếp SQLite WAL trên Orange Pi (`sensor_data.db`: 2 bảng `sensor_readings`, `watering_log`, mở chế độ `?mode=ro`) + kho tài khoản OOP `UserRepository` tách rời |
| 9 | Kiểm thử | Có — gồm: (1) Kiểm thử tự động `unittest` (9/9 ca đạt 100%, 0 `ResourceWarning`), (2) Kiểm thử HTTP trực tiếp trên Waitress (20/20 assertions đạt), (3) Kiểm thử thủ công/tự động bằng Postman Collection v2.1 (28 request chia 6 nhóm) |

---

# PHỤ LỤC HÌNH

Phụ lục này tổng hợp các minh chứng kết quả chạy thử nghiệm API và hướng dẫn chèn ảnh chụp màn hình Postman (không đưa vào nội dung chính theo đúng quy định mẫu báo cáo).

**Kết quả chạy kiểm thử tự động `unittest` và kiểm thử HTTP trực tiếp (ghi nhận thực tế trên môi trường Python 3.11 + Flask + Waitress):**

- Biên dịch kiểm tra cú pháp toàn bộ 27 tệp Python: `PY_COMPILE_OK (27 files)`.
- Kiểm thử tự động `python -W error::ResourceWarning -m unittest discover -s tests -v`: **9/9 test case OK trong 1.048s** (0 lỗi, 0 cảnh báo rò rỉ kết nối SQLite/socket).
- Kiểm thử HTTP thực tế trên máy chủ `run_server.py --port 5099 --mock-ipc`: **`LIVE_HTTP_E2E_ALL_PASSED (20 live HTTP assertions OK)`**.

**Danh mục 6 ảnh chụp Postman cần đính kèm khi nộp bản PDF cuối cùng** *(chạy theo `webflask_mvc/postman/POSTMAN_TEST_GUIDE.md` và dán ảnh vào từng vị trí đánh dấu dưới đây)*:

- *[Chèn ảnh chụp màn hình Postman]* — *Hình P1. Kết quả `GET /api/live` trả số liệu nhiệt độ, độ ẩm không khí, độ ẩm đất dạng JSON UTF-8.*
- *[Chèn ảnh chụp màn hình Postman — tab Preview]* — *Hình P2. Kết quả `GET /api/charts/image?source=db&metric=all` và `?source=chart_bin` hiển thị biểu đồ dạng ảnh SVG trực tiếp trên Postman.*
- *[Chèn ảnh chụp màn hình Postman]* — *Hình P3. Luồng `POST /api/auth/register` (201) và `POST /api/auth/login` (200) cấp phát Bearer Token.*
- *[Chèn ảnh chụp màn hình Postman]* — *Hình P4. Kiểm thử phân quyền RBAC (`USER` gọi `GET /api/users` bị chặn `403 FORBIDDEN`) và CRUD tài khoản (`GET/POST/PUT/DELETE`) dưới quyền `ADMIN`.*
- *[Chèn ảnh chụp màn hình Postman]* — *Hình P5. Kiểm thử điều khiển bơm `PUT /api/control/motor` (tự động ép `auto_mode: 0`), `POST /api/control/emergency-stop` và `DELETE /api/control/override`.*
- *[Chèn ảnh chụp màn hình Postman]* — *Hình P6. Kiểm thử SQL Explorer 5 lớp (`POST /api/db/query`): truy vấn `SELECT` thành công (`200 OK`) và câu lệnh `DROP TABLE` bị chặn cứng (`403 FORBIDDEN_SQL`).*

---

# PHỤ LỤC CODE

Các đoạn mã nguồn tiêu biểu minh họa việc áp dụng OOP, kiến trúc Web API MVC và bảo mật nhiều lớp được trích dẫn từ thư mục `webflask_mvc/` (đặt tại Phụ lục theo đúng quy định không đưa code vào nội dung chính).

### A. Tầng Model — Đóng gói thực thể `UserAccount` và băm PBKDF2 (`models/user_model.py`)

```python
class UserAccount(BaseEntity):
    """Thực thể tài khoản người dùng minh họa tính Đóng gói (ẩn _password_hash)."""

    def __init__(self, username: str, full_name: str, role: UserRole, password_hash: str, ...):
        self.username = username.strip().lower()
        self.full_name = full_name.strip()
        self.role = role
        self._password_hash = password_hash  # Thuộc tính riêng tư, không bao giờ xuất ra JSON

    def verify_password(self, plaintext: str) -> bool:
        return PasswordHasher.verify_password(plaintext, self._password_hash)

    def to_dict(self) -> dict[str, Any]:
        return {
            "username": self.username,
            "full_name": self.full_name,
            "role": self.role.value,
            "email": self.email,
            "is_active": self.is_active,
        }
```

### B. Tầng Model — Strategy / Adapter Pattern cho phần cứng IPC (`models/ipc_gateway.py`)

```python
class BaseIpcGateway(ABC):
    """Giao diện đa hình thống nhất cho cả Orange Pi thật và chế độ mô phỏng Windows."""
    @abstractmethod
    def read_live_state(self) -> dict[str, Any]: ...
    @abstractmethod
    def send_ctrl_cmd(self, cmd_obj: dict[str, Any], timeout_sec: float | None = None): ...

class IpcGatewayFactory:
    @staticmethod
    def create(cfg: MvcConfig, sensor_repo: Any = None) -> BaseIpcGateway:
        if cfg.resolve_ipc_mode() == "unix":
            return LinuxUnixIpcGateway(cfg)
        return SimulatedIpcGateway(cfg, sensor_repo=sensor_repo)
```

### C. Tầng View — Biểu diễn dữ liệu JSON chuẩn hóa (`views/json_view.py`)

```python
class JsonApiView(BaseApiView):
    """Tầng View của Web API MVC: dùng flask.jsonify(...) thay thế HTML template."""
    def render(self, payload: Any, status: int = 200, *, extra=None, message=None):
        body: dict[str, Any] = {"ok": True, "data": self._serialize(payload)}
        if message:
            body["message"] = message
        if extra:
            body.update(extra)
        return jsonify(body), status

    def error(self, code: str, message: str, status: int = 400, *, details=None):
        err_obj = {"code": code, "message": message}
        if details is not None:
            err_obj["details"] = details
        return jsonify({"ok": False, "error": err_obj}), status
```

### D. Tầng Middleware — Decorator Phân quyền RBAC (`middlewares/auth_middleware.py`)

```python
def require_auth(self, roles: tuple[UserRole, ...] | None = None) -> Callable:
    allowed_roles = set(roles) if roles else None
    def decorator(func: Callable) -> Callable:
        @wraps(func)
        def wrapper(*args, **kwargs):
            token = self.extract_bearer_token()
            if not token:
                return self._view.error("UNAUTHORIZED", "Yêu cầu đăng nhập...", 401)
            payload = self._token_service.verify_token(token)
            user = self._user_repo.get_by_username(str(payload.get("sub", "")))
            if allowed_roles is not None and user.role not in allowed_roles:
                return self._view.error("FORBIDDEN", "Không đủ quyền truy cập.", 403)
            g.current_user = user
            g.token_payload = payload
            return func(*args, **kwargs)
        return wrapper
    return decorator
```

### E. Lắp ráp 3 tầng MVC theo Application Factory (`app.py`)

```python
def create_app(cfg: MvcConfig | None = None, ...) -> Flask:
    config = cfg or MvcConfig.from_env()
    s_repo = SensorDatabaseRepository(config.db_path, max_sql_rows=config.max_sql_rows)
    u_repo = UserRepository(store_path=config.users_store_path)
    token_service = TokenService(secret=config.auth_secret, ttl_sec=config.token_ttl_sec)
    gateway = IpcGatewayFactory.create(config, sensor_repo=s_repo)

    json_view, csv_view, chart_svg_view = JsonApiView(), CsvApiView(), ChartSvgView()
    auth_middleware = AuthMiddleware(u_repo, token_service, json_view)

    app = Flask(__name__)
    app.json.ensure_ascii = False
    for controller in [
        SystemController(gateway, s_repo, u_repo, json_view),
        AuthController(u_repo, token_service, auth_middleware, auth_limiter, json_view),
        UserController(u_repo, auth_middleware, json_view),
        ControlController(gateway, auth_middleware, ctrl_limiter, json_view),
        HmiController(gateway, auth_middleware, ctrl_limiter, json_view),
        DatabaseController(s_repo, gateway, auth_middleware, sql_limiter, json_view, csv_view, chart_svg_view),
    ]:
        app.register_blueprint(controller.build_blueprint())
    return app
```
