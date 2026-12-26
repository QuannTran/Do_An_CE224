"""
================================================================================
FILE:        web_flask/app.py
MODULE:      Flask Application Factory & Tầng REST API Bảo mật (CE224 v2 Web HMI)
VAI TRÒ:     Khởi tạo ứng dụng Flask phục vụ giao diện Web HMI Offline-First và
             đầy đủ **14 route Flask** (1 trang HTML + 13 API JSON/CSV), tích hợp
             chặt chẽ các lớp phòng vệ an toàn cho thiết bị nhúng điều khiển bơm
             trong mạng LAN/AP Hotspot trên Orange Pi Zero 3W.

DANH SÁCH ĐẦY ĐỦ 14 ROUTE FLASK:
  [Giao diện HTML Offline-First]
   1. GET  /                           -> Trả trang chủ `templates/index.html` (4 tab WCAG 2.1 AA)

  [Giám sát sức khỏe & Telemetry thời gian thực - Zero Flash Wear]
   2. GET  /api/health                 -> Kiểm tra sống `ctrl.sock` (latency ms), SQLite RO & tmpfs live
   3. GET  /api/live                   -> Đọc telemetry ~2s từ `/run/ce224/live_state.json` (kèm stale >15s)

  [Đường điều khiển an toàn trực tiếp - Bypass Python DB tới /run/ce224/ctrl.sock]
   4. POST /api/control/mode           -> Đổi chế độ `AUTO`/`MANUAL` (`SET_MODE`, source=`WEB`)
   5. POST /api/control/motor          -> Bật/Tắt bơm thủ công (`SET_MOTOR`, luôn ép `auto_mode=0`)
   6. POST /api/control/emergency-stop -> Dừng khẩn cấp ngay lập tức (`motor_state=0`, `auto_mode=0`, không rate-limit!)

  [Điều khiển từ xa màn hình LCD vật lý - /run/ce224/hmi.sock & /run/ce224/db.sock]
   7. POST /api/hmi/button             -> Bơm phím ảo `UP`/`DOWN`/`OK`/`ESC` vào `ce224_hmi`
   8. POST /api/hmi/chart-sync         -> Gửi `CHART_REQ` qua `db.sock` đồng bộ biểu đồ lên LCD vật lý

  [Lịch sử SQLite WAL chỉ đọc, Xuất CSV & SQL Explorer 5 lớp bảo vệ]
   9. GET  /api/charts                 -> Dữ liệu chuỗi thời gian (`TIME`/`DAYS`/`all`) đã downsample
  10. GET  /api/db/overview            -> Thống kê dung lượng WAL, số bản ghi & lược đồ bảng SQLite
  11. GET  /api/db/readings            -> Phân trang `sensor_readings` kèm lọc ngày & `faceState`
  12. GET  /api/db/watering-log        -> Phân trang `watering_log` kèm lọc `mode`, `source` & `duration_sec`
  13. GET  /api/db/export              -> Tải CSV đã vô hiệu hóa CSV Formula Injection (`attachment`)
  14. POST /api/db/query               -> Read-Only SQL Explorer (5 lớp bảo vệ + rate limit riêng)

CƠ CHẾ BẢO MẬT ĐA TẦNG:
  - **CSP nghiêm ngặt (`CSP_POLICY`)**: 100% `'self'`, không `'unsafe-inline'`, không CDN ngoài,
    `frame-ancestors 'none'` chống Clickjacking.
  - **Chống LAN CSRF (`_check_same_origin`)**: Hook `@app.before_request` chặn mọi request thay đổi
    trạng thái (`POST`/`PUT`/`PATCH`/`DELETE`) sai `Origin` hoặc `Referer`.
  - **Sliding-Window Rate Limiter (`_RateLimiter`)**: Giới hạn tần suất theo IP (40 req/10s cho
    điều khiển & phím ảo; 25 req/10s cho SQL Explorer), có cơ chế dọn bucket chống rò RAM.
    Riêng `/api/control/emergency-stop` cố ý KHÔNG bị rate-limit để đảm bảo dừng bơm tức thì.
  - **Giới hạn thân request (`MAX_CONTENT_LENGTH = 64 KiB`)** và bộ Error Handler chuẩn hóa JSON
    envelope `{"ok": true/false, ...}` cho mọi mã 404/405/413/500.

INPUT / OUTPUT:
  - Input  : Đối tượng `WebConfig` (tùy chọn, mặc định nạp từ `WebConfig.from_env()`) và HTTP requests.
  - Output : Đối tượng `Flask` hoàn chỉnh cung cấp cho `run_server.py` (Waitress) hoặc `tests/test_web_flask.py`.

LIÊN KẾT VỚI CÁC MODULE KHÁC:
  - `web_flask/config.py`     : Cung cấp `WebConfig`.
  - `web_flask/ipc_bridge.py` : Giao tiếp tmpfs JSON và Unix sockets (`ctrl.sock`, `hmi.sock`, `db.sock`).
  - `web_flask/db_repo.py`    : Truy xuất SQLite WAL chỉ đọc (`Ce224DbRepo`, `SqlQueryError`).
  - `web_flask/run_server.py` : Khởi chạy `create_app()` trên Waitress WSGI + systemd watchdog.
================================================================================
"""

# ==============================================================================
# KHAI BÁO THƯ VIỆN CHUẨN, FLASK & CÁC MODULE NỘI BỘ
# ==============================================================================
from collections import deque            # Hàng đợi hai đầu O(1) lưu mốc thời gian trong Sliding-Window RateLimiter
import socket                            # Lấy hostname của bo mạch Orange Pi hiển thị trên UI & /api/health
import threading                         # Khóa đồng bộ threading.Lock bảo vệ _RateLimiter giữa nhiều luồng Waitress
import time                              # Đồng hồ đơn điệu time.monotonic() tính cửa sổ trượt không bị lệch bởi NTP
from typing import Any                   # Chú thích kiểu dữ liệu động cho JSON envelope
from urllib.parse import urlparse        # Tách phần host:port (netloc) từ header Origin/Referer để kiểm tra CSRF

from flask import Flask, Response, jsonify, render_template, request  # Lõi web framework Flask

from config import WebConfig             # Cấu hình bất biến đường dẫn IPC/DB & giới hạn tài nguyên
from db_repo import Ce224DbRepo, SqlQueryError  # Kho SQLite chỉ đọc và ngoại lệ bảo mật SQL Explorer
from ipc_bridge import (                 # Các hàm cầu nối IPC thời gian thực tới C daemons & DB daemon
    ping_ctrl,
    read_live_state,
    send_ctrl_cmd,
    send_db_chart_sync,
    send_hmi_button,
)

# ==============================================================================
# HẰNG SỐ PHIÊN BẢN & CHÍNH SÁCH BẢO MẬT NỘI DUNG (CONTENT SECURITY POLICY)
# ==============================================================================
# Phiên bản giao diện Web HMI gắn vào trang HTML và JSON `/api/health`
APP_VERSION = "2.1.0"

# Chính sách Content-Security-Policy (CSP) chặt cho ứng dụng Offline-First:
#   - default-src/script-src/style-src/font-src/connect-src 'self': chỉ tải tài nguyên từ chính Orange Pi,
#     cấm hoàn toàn inline script/style ('unsafe-inline') và chặn mọi script lạ (XSS).
#   - img-src 'self' data: cho phép ảnh nội bộ và SVG/data URI phục vụ icon offline.
#   - frame-ancestors 'none': cấm nhúng Web HMI vào iframe của trang khác (chống Clickjacking).
#   - base-uri 'self'; form-action 'self': chặn chiếm quyền điều hướng thẻ <base> và submit form ra ngoài.
CSP_POLICY = (
    "default-src 'self'; "
    "script-src 'self'; "
    "style-src 'self'; "
    "img-src 'self' data:; "
    "font-src 'self'; "
    "connect-src 'self'; "
    "frame-ancestors 'none'; "
    "base-uri 'self'; "
    "form-action 'self'"
)


# ==============================================================================
# BỘ GIỚI HẠN TẦN SUẤT CỬA SỔ TRƯỢT THEO IP (SLIDING-WINDOW RATE LIMITER)
# ==============================================================================
class _RateLimiter:
    """
    Bộ giới hạn tốc độ yêu cầu theo cửa sổ trượt (Sliding-Window Rate Limiter)
    an toàn đa luồng và có trần bộ nhớ dành cho môi trường mạng LAN nhúng.

    Cơ chế hoạt động:
      - Mỗi địa chỉ IP (`key`) giữ một `deque` chứa mốc thời gian `time.monotonic()`
        của các yêu cầu hợp lệ trong `window_sec` giây gần nhất.
      - Mỗi khi có yêu cầu mới, loại bỏ toàn bộ mốc cũ hơn `now - window_sec` ở đầu
        hàng đợi (O(1) amortized). Nếu số lượng còn lại >= `max_hits` thì từ chối (`429`).
      - Bảo vệ chống rò rỉ RAM: khi số IP đang theo dõi vượt quá `256`, tự động quét
        xóa các bucket đã hết hạn (không còn request nào trong cửa sổ).
      - Toàn bộ thao tác được bao bởi `threading.Lock()` để đảm bảo an toàn khi nhiều
        luồng Waitress xử lý song song.
    """
    # shortcut: in-memory per-process limiter; switch to shared store if running multiple WSGI workers

    def __init__(self, max_hits: int, window_sec: float):
        """
        Khởi tạo bộ giới hạn tần suất.

        Args:
            max_hits (int): Số lượt yêu cầu tối đa cho phép từ cùng 1 IP trong cửa sổ.
            window_sec (float): Độ rộng cửa sổ trượt tính bằng giây.
        """
        self.max_hits = max_hits
        self.window_sec = window_sec
        # Bảng băm ánh xạ client_ip -> hàng đợi mốc thời gian monotonic của các lượt truy cập gần nhất
        self._buckets: dict[str, deque[float]] = {}
        # Khóa độc quyền bảo vệ cấu trúc _buckets giữa các worker thread của Waitress
        self._lock = threading.Lock()

    def allow(self, key: str) -> bool:
        """
        Kiểm tra xem client `key` (địa chỉ IP) có được phép thực hiện yêu cầu tiếp theo không.

        Args:
            key (str): Định danh client (thường là `request.remote_addr`).

        Returns:
            bool: `True` nếu còn trong hạn mức (và ghi nhận lượt mới), `False` nếu vượt ngưỡng.
        """
        # Lấy thời gian đơn điệu (không bị nhảy khi NTP đồng bộ giờ) và tính mốc cắt cửa sổ
        now = time.monotonic()
        cutoff = now - self.window_sec
        with self._lock:
            # Cơ chế tự dọn rác RAM: nếu bảng vượt quá 256 IP thì xóa các IP đã nguội hoàn toàn
            if len(self._buckets) > 256:
                stale_keys = [k for k, q in self._buckets.items() if not q or q[-1] < cutoff]
                for k in stale_keys:
                    del self._buckets[k]
            # Lấy hoặc tạo hàng đợi mốc thời gian cho IP hiện tại
            q = self._buckets.setdefault(key, deque())
            # Đẩy bỏ các mốc thời gian đã trôi ra ngoài cửa sổ trượt [now - window_sec, now]
            while q and q[0] < cutoff:
                q.popleft()
            # Nếu mật độ lượt gọi trong cửa sổ đã chạm ngưỡng max_hits -> từ chối (HTTP 429)
            if len(q) >= self.max_hits:
                return False
            # Ghi nhận mốc thời gian của yêu cầu hợp lệ này và cho phép đi tiếp
            q.append(now)
            return True


# ==============================================================================
# CÁC HÀM TRỢ GIÚP PHONG BÌ JSON, CHỐNG CSRF SAME-ORIGIN & PHÂN TÍCH JSON BODY
# ==============================================================================
def _ok(data: Any, status: int = 200, extra: dict[str, Any] | None = None) -> tuple[Response, int]:
    """
    Đóng gói phản hồi API thành công theo phong bì JSON chuẩn `{"ok": true, "data": ...}`.

    Args:
        data (Any): Dữ liệu chính trả về cho frontend.
        status (int): Mã trạng thái HTTP (mặc định `200`).
        extra (dict[str, Any] | None): Trường bổ sung ở cấp gốc (ví dụ `{"pagination": ...}`).

    Returns:
        tuple[Response, int]: Phản hồi Flask JSON cùng mã HTTP tương ứng.
    """
    body: dict[str, Any] = {"ok": True, "data": data}
    if extra:
        # Gộp thêm các trường siêu dữ liệu (như pagination) vào cấp gốc của JSON
        body.update(extra)
    return jsonify(body), status


def _err(
    code: str, message: str, status: int = 400, details: Any = None
) -> tuple[Response, int]:
    """
    Đóng gói phản hồi API thất bại theo phong bì JSON chuẩn `{"ok": false, "error": {...}}`.

    Args:
        code (str): Mã lỗi chuẩn hóa cho client xử lý (ví dụ `VALIDATION_ERROR`, `IPC_UNAVAILABLE`).
        message (str): Thông điệp tiếng Việt thân thiện hiển thị trên thông báo toast/banner.
        status (int): Mã lỗi HTTP (ví dụ `400`, `403`, `415`, `422`, `429`, `503`).
        details (Any): Thông tin chẩn đoán bổ sung tùy chọn (ví dụ `{"latency_ms": ...}`).

    Returns:
        tuple[Response, int]: Phản hồi Flask JSON lỗi cùng mã HTTP tương ứng.
    """
    err_obj: dict[str, Any] = {"code": code, "message": message}
    if details is not None:
        err_obj["details"] = details
    return jsonify({"ok": False, "error": err_obj}), status


def _check_same_origin() -> tuple[bool, str]:
    """
    Kiểm tra chính sách cùng nguồn gốc (Same-Origin) để chống tấn công LAN CSRF
    nhắm vào các API điều khiển bơm nước và SQL Explorer.

    Cơ chế phòng vệ:
      - So sánh phần `netloc` (`host[:port]`, không phân biệt hoa thường) của header
        `Origin` do trình duyệt tự đính kèm với `request.host` của máy chủ Flask.
      - Nếu trình duyệt không gửi `Origin` nhưng có gửi `Referer`, kiểm tra fallback
        trên `Referer` để vẫn chặn được yêu cầu giả mạo từ trang web độc hại khác tab.
      - Các client không phải trình duyệt (curl/test nội bộ không gắn Origin/Referer)
        vẫn được phép hoạt động bình thường trong mạng cục bộ.

    Returns:
        tuple[bool, str]: `(True, "")` nếu hợp lệ, hoặc `(False, lý_do_chặn)` để trả `403 CSRF_REJECTED`.
    """
    # Chuẩn hóa host:port mà client đang gọi tới máy chủ Flask
    host = (request.host or "").lower()
    # Ưu tiên kiểm tra header Origin (luôn có trên fetch/XHR POST hiện đại từ trình duyệt)
    origin = request.headers.get("Origin")
    if origin:
        parsed = urlparse(origin)
        if parsed.netloc.lower() != host:
            return False, "Yêu cầu bị chặn do sai Origin (chống CSRF)."
    # Dự phòng kiểm tra header Referer nếu thiếu Origin
    referer = request.headers.get("Referer")
    if referer and not origin:
        parsed = urlparse(referer)
        if parsed.netloc and parsed.netloc.lower() != host:
            return False, "Yêu cầu bị chặn do sai Referer (chống CSRF)."
    return True, ""


def _parse_json_body() -> tuple[dict[str, Any] | None, tuple[Response, int] | None]:
    """
    Kiểm tra Content-Type và giải mã thân HTTP request thành đối tượng JSON (`dict`).

    Bắt buộc `Content-Type: application/json` (trả `415 UNSUPPORTED_MEDIA_TYPE` nếu sai)
    vừa để chuẩn hóa API vừa tăng thêm một lớp phòng vệ chống form-submit CSRF đơn giản.

    Returns:
        tuple[dict[str, Any] | None, tuple[Response, int] | None]:
            - Thành công: `(data_dict, None)`.
            - Thất bại: `(None, error_response_tuple)` để route trả về ngay lập tức.
    """
    # Từ chối request không khai báo Content-Type: application/json với mã 415
    if not request.is_json:
        return None, _err(
            "UNSUPPORTED_MEDIA_TYPE",
            "Yêu cầu phải gửi JSON với Content-Type: application/json.",
            415,
        )
    # Giải mã JSON êm ái (silent=True tránh văng BadRequest 400 thô của Werkzeug) và ép phải là JSON object
    data = request.get_json(silent=True)
    if not isinstance(data, dict):
        return None, _err("VALIDATION_ERROR", "Thân JSON không hợp lệ.", 422)
    return data, None


# ==============================================================================
# FLASK APPLICATION FACTORY: KHỞI TẠO MIDDLEWARE, ERROR HANDLERS & 14 ROUTES
# ==============================================================================
def create_app(cfg: WebConfig | None = None) -> Flask:
    """
    Hàm khởi tạo ứng dụng Flask (Application Factory) cho CE224 v2 Smart Irrigation Web HMI.

    Mẫu thiết kế Factory giúp tách biệt rõ cấu hình kiểm thử (`tests/test_web_flask.py`
    truyền `WebConfig` trỏ tới thư mục tạm & fake Unix sockets) với cấu hình vận hành
    thực tế trên Orange Pi Zero 3W (`run_server.py`).

    Args:
        cfg (WebConfig | None): Cấu hình tùy chọn; nếu `None` sẽ tự động nạp qua `WebConfig.from_env()`.

    Returns:
        Flask: Đối tượng ứng dụng WSGI đã gắn đủ security hooks, error handlers và 14 route.
    """
    # Nạp cấu hình truyền vào hoặc lấy mặc định từ biến môi trường CE224_*
    config = cfg or WebConfig.from_env()
    # Khởi tạo kho truy xuất SQLite WAL chỉ đọc (không mở kết nối cố định, tránh rò rỉ FD)
    repo = Ce224DbRepo(config.db_path, max_sql_rows=config.max_sql_rows)
    # Giới hạn tốc độ cho nhóm điều khiển bơm / phím ảo LCD: tối đa 40 lệnh / 10 giây mỗi IP
    ctrl_limiter = _RateLimiter(max_hits=40, window_sec=10.0)
    # Giới hạn tốc độ cho SQL Explorer: chặt hơn (25 truy vấn / 10 giây mỗi IP) để bảo vệ CPU bo mạch
    sql_limiter = _RateLimiter(max_hits=25, window_sec=10.0)

    # Khởi tạo ứng dụng Flask với thư mục template HTML và tài nguyên tĩnh offline nội bộ
    app = Flask(__name__, template_folder="templates", static_folder="static")
    # Giới hạn kích thước payload request (mặc định 64 KiB) chống tấn công tràn RAM; vượt ngưỡng gọi handler 413
    app.config["MAX_CONTENT_LENGTH"] = config.max_content_bytes
    # Giữ nguyên thứ tự khóa JSON theo khai báo code để dễ đọc khi debug & nhất quán hiển thị
    app.config["JSON_SORT_KEYS"] = False
    # Lưu cấu hình bất biến vào app.config để có thể tra cứu nếu cần mở rộng
    app.config["CE224_CONFIG"] = config

    # ------------------------------------------------------------------
    # Middleware 1: Chặn CSRF Same-Origin trên mọi phương thức ghi trạng thái
    # ------------------------------------------------------------------
    @app.before_request
    def _guard_mutating_requests() -> tuple[Response, int] | None:
        """Kiểm tra Same-Origin trước khi cho phép mọi request POST/PUT/PATCH/DELETE vào route."""
        if request.method in ("POST", "PUT", "PATCH", "DELETE"):
            same_ok, reason = _check_same_origin()
            if not same_ok:
                return _err("CSRF_REJECTED", reason, 403)
        return None

    # ------------------------------------------------------------------
    # Middleware 2: Gắn bộ HTTP Security Headers cho mọi phản hồi ra ngoài
    # ------------------------------------------------------------------
    @app.after_request
    def _apply_security_headers(resp: Response) -> Response:
        """Bổ sung CSP, chống MIME sniffing, chống Clickjacking và tắt cache cho toàn bộ `/api/*`."""
        resp.headers["Content-Security-Policy"] = CSP_POLICY            # Khóa nguồn script/style chỉ từ 'self'
        resp.headers["X-Content-Type-Options"] = "nosniff"              # Cấm trình duyệt đoán sai MIME type
        resp.headers["X-Frame-Options"] = "DENY"                        # Chặn nhúng iframe (bổ trợ frame-ancestors)
        resp.headers["Referrer-Policy"] = "no-referrer"                 # Không rò rỉ đường dẫn nội bộ qua header Referer
        resp.headers["Permissions-Policy"] = "camera=(), microphone=(), geolocation=()"  # Vô hiệu hóa API phần cứng thừa
        if request.path.startswith("/api/"):
            # Cấm trình duyệt/proxy lưu cache dữ liệu cảm biến & trạng thái bơm thời gian thực
            resp.headers["Cache-Control"] = "no-store"
        return resp

    # ------------------------------------------------------------------
    # Bộ xử lý lỗi HTTP chuẩn hóa (404, 405, 413, 500)
    # ------------------------------------------------------------------
    @app.errorhandler(404)
    def _handle_404(_err_obj: Exception) -> tuple[Response, int]:
        """Trả JSON lỗi chuẩn cho endpoint `/api/*` không tồn tại, hoặc text thuần cho trang lạ."""
        if request.path.startswith("/api/"):
            return _err("NOT_FOUND", "Không tìm thấy endpoint API.", 404)
        return Response("404 Not Found", status=404, mimetype="text/plain"), 404

    @app.errorhandler(405)
    def _handle_405(_err_obj: Exception) -> tuple[Response, int]:
        """Trả JSON 405 khi gọi sai phương thức HTTP (ví dụ GET vào API điều khiển POST)."""
        return _err("METHOD_NOT_ALLOWED", "Phương thức HTTP không được hỗ trợ.", 405)

    @app.errorhandler(413)
    def _handle_413(_err_obj: Exception) -> tuple[Response, int]:
        """Trả JSON 413 khi kích thước request vượt trần MAX_CONTENT_LENGTH (64 KiB)."""
        return _err("PAYLOAD_TOO_LARGE", "Kích thước yêu cầu vượt giới hạn 64 KB.", 413)

    @app.errorhandler(500)
    def _handle_500(_err_obj: Exception) -> tuple[Response, int]:
        """Che giấu stacktrace nội bộ khi có lỗi ngoài dự kiến và trả JSON 500 an toàn."""
        return _err("INTERNAL_ERROR", "Lỗi nội bộ máy chủ Web HMI.", 500)

    # ------------------------------------------------------------------
    # Route 1/14: Trang giao diện Web HMI chính (HTML Offline-First)
    # ------------------------------------------------------------------
    @app.get("/")
    def index() -> str:
        """Phục vụ trang đơn `templates/index.html` kèm hostname bo mạch và phiên bản ứng dụng."""
        return render_template(
            "index.html",
            hostname=socket.gethostname(),
            version=APP_VERSION,
        )

    # ------------------------------------------------------------------
    # Route 2-3/14: Giám sát sức khỏe dịch vụ & Telemetry 2 giây (RAM tmpfs)
    # ------------------------------------------------------------------
    @app.get("/api/health")
    def api_health() -> tuple[Response, int]:
        """
        Route 2/14 (`GET /api/health`): Trả ảnh chụp sức khỏe tổng thể của toàn bộ backend.

        Kiểm tra đồng thời 3 trụ cột hệ thống:
          1. Kênh điều khiển trực tiếp `ce224-tcp` (`PING` qua `ctrl.sock` + độ trễ ms).
          2. Khả năng đọc CSDL SQLite WAL (`SELECT 1` chỉ đọc).
          3. Khả dụng tệp `live_state.json` trên tmpfs và trạng thái kết nối ESP32.
        """
        ctrl_ok, ctrl_ms = ping_ctrl(config.ctrl_sock_path)
        db_ok = repo.health_check()
        live = read_live_state(config.live_json_path, esp_stale_ms=config.esp_stale_ms)
        return _ok(
            {
                "version": APP_VERSION,
                "hostname": socket.gethostname(),
                "tcp_ctrl_ok": ctrl_ok,
                "tcp_ctrl_latency_ms": ctrl_ms,
                "db_ok": db_ok,
                "live_state_ok": live["available"],
                "esp_connected": live["esp_connected"],
            }
        )

    @app.get("/api/live")
    def api_live() -> tuple[Response, int]:
        """
        Route 3/14 (`GET /api/live`): Đọc telemetry thời gian thực từ RAM tmpfs (0 lượt ghi Flash).

        Frontend gọi thăm dò định kỳ mỗi 2 giây; luôn trả HTTP 200 kèm cờ fail-safe
        (`available`, `stale`, `waiting_first`, `sensor_fault`, `fault_code`) để UI
        hiển thị cảnh báo mượt mà khi mất kết nối ESP32 hoặc khi gateway chưa sẵn sàng.
        """
        live = read_live_state(config.live_json_path, esp_stale_ms=config.esp_stale_ms)
        return _ok(live)

    # ------------------------------------------------------------------
    # Route 4-6/14: Điều khiển an toàn trực tiếp qua /run/ce224/ctrl.sock
    # (Bỏ qua hoàn toàn Python DB & SQLite để đảm bảo độ trễ ~1 ms)
    # ------------------------------------------------------------------
    @app.post("/api/control/mode")
    def api_control_mode() -> tuple[Response, int]:
        """
        Route 4/14 (`POST /api/control/mode`): Chuyển đổi chế độ tưới `AUTO` (1) / `MANUAL` (0).

        Chấp nhận linh hoạt thân JSON dạng `{"auto_mode": 0|1|bool}` HOẶC `{"mode": "AUTO"|"MANUAL"}`.
        Áp dụng `ctrl_limiter` chống spam lệnh và gửi thẳng `SET_MODE` (kèm `source="WEB"`)
        tới `ce224_tcp_server` qua `ctrl.sock`.
        """
        # Kiểm tra giới hạn tần suất theo IP gửi yêu cầu
        client_ip = request.remote_addr or "local"
        if not ctrl_limiter.allow(client_ip):
            return _err("RATE_LIMITED", "Gửi lệnh quá nhanh, vui lòng thử lại sau giây lát.", 429)

        # Kiểm tra Content-Type và giải mã JSON object đầu vào
        body, err_resp = _parse_json_body()
        if err_resp is not None or body is None:
            # Chuyển thẳng phản hồi lỗi 415/422 về client
            return err_resp  # type: ignore[return-value]

        # Chuẩn hóa đầu vào thành giá trị nhị phân 0 (MANUAL) hoặc 1 (AUTO)
        auto_mode: int | None = None
        if "auto_mode" in body:
            raw_val = body["auto_mode"]
            # Kiểm tra bool TRƯỚC int vì trong Python `bool` là lớp con của `int`
            if isinstance(raw_val, bool):
                auto_mode = 1 if raw_val else 0
            elif isinstance(raw_val, int) and raw_val in (0, 1):
                auto_mode = raw_val
        elif "mode" in body and isinstance(body["mode"], str):
            m = body["mode"].strip().upper()
            if m == "AUTO":
                auto_mode = 1
            elif m == "MANUAL":
                auto_mode = 0

        # Từ chối với mã 422 nếu payload thiếu trường hoặc giá trị nằm ngoài tập hợp lệ
        if auto_mode is None:
            return _err(
                "VALIDATION_ERROR",
                "Thiếu hoặc sai trường auto_mode (0/1) hoặc mode ('AUTO'/'MANUAL').",
                422,
            )

        # Gửi lệnh RPC trực tiếp sang ce224_tcp_server qua /run/ce224/ctrl.sock và đo độ trễ
        ok, resp, latency_ms = send_ctrl_cmd(
            config.ctrl_sock_path,
            {"cmd": "SET_MODE", "auto_mode": auto_mode, "source": "WEB"},
            timeout_sec=config.ctrl_timeout_sec,
        )
        if not ok or not isinstance(resp, dict):
            return _err(
                "IPC_UNAVAILABLE",
                "Không thể kết nối tới ce224-tcp (/run/ce224/ctrl.sock).",
                503,
                details={"latency_ms": latency_ms},
            )

        # Phản hồi trạng thái thực tế đã được ce224_tcp_server xác nhận (ACK)
        return _ok(
            {
                "cmd": "SET_MODE",
                "auto_mode": int(resp.get("auto_mode", auto_mode)),
                "motor_state": int(resp.get("motor_state", 0)),
                "esp_connected": bool(resp.get("esp_connected", False)),
                "latency_ms": latency_ms,
            }
        )

    @app.post("/api/control/motor")
    def api_control_motor() -> tuple[Response, int]:
        """
        Route 5/14 (`POST /api/control/motor`): Bật (`1`) hoặc Tắt (`0`) máy bơm thủ công.

        **Bất biến an toàn (Safety Invariant)**: Mọi lệnh điều khiển bơm thủ công từ Web
        LUÔN đính kèm `"auto_mode": 0` (chuyển về MANUAL) khớp với màn hình LCD và
        `tcp/server_tcp.c`, ngăn vòng lặp điều khiển tự động lập tức bật/tắt ngược lại ý
        muốn của người vận hành.
        """
        # Kiểm tra giới hạn tần suất theo IP gửi yêu cầu
        client_ip = request.remote_addr or "local"
        if not ctrl_limiter.allow(client_ip):
            return _err("RATE_LIMITED", "Gửi lệnh quá nhanh, vui lòng thử lại sau giây lát.", 429)

        # Kiểm tra Content-Type và giải mã JSON object đầu vào
        body, err_resp = _parse_json_body()
        if err_resp is not None or body is None:
            # Chuyển thẳng phản hồi lỗi 415/422 về client
            return err_resp  # type: ignore[return-value]

        # Xác thực nghiêm ngặt trường motor_state chỉ nhận 0/1 hoặc False/True
        raw_val = body.get("motor_state")
        motor_state: int | None = None
        if isinstance(raw_val, bool):
            motor_state = 1 if raw_val else 0
        elif isinstance(raw_val, int) and raw_val in (0, 1):
            motor_state = raw_val

        if motor_state is None:
            return _err(
                "VALIDATION_ERROR",
                "Trường motor_state phải là 0 (Tắt) hoặc 1 (Bật).",
                422,
            )

        # Bất biến an toàn: điều khiển bơm thủ công luôn ép auto_mode=0 (khớp LCD & server_tcp.c)
        # Manual pump control always sets auto_mode=0 (safety invariant matching LCD & server_tcp.c)
        ok, resp, latency_ms = send_ctrl_cmd(
            config.ctrl_sock_path,
            {"cmd": "SET_MOTOR", "motor_state": motor_state, "auto_mode": 0, "source": "WEB"},
            timeout_sec=config.ctrl_timeout_sec,
        )
        if not ok or not isinstance(resp, dict):
            return _err(
                "IPC_UNAVAILABLE",
                "Không thể gửi lệnh điều khiển bơm tới ce224-tcp.",
                503,
                details={"latency_ms": latency_ms},
            )

        return _ok(
            {
                "cmd": "SET_MOTOR",
                "auto_mode": int(resp.get("auto_mode", 0)),
                "motor_state": int(resp.get("motor_state", motor_state)),
                "esp_connected": bool(resp.get("esp_connected", False)),
                "latency_ms": latency_ms,
            }
        )

    @app.post("/api/control/emergency-stop")
    def api_emergency_stop() -> tuple[Response, int]:
        """
        Route 6/14 (`POST /api/control/emergency-stop`): Dừng khẩn cấp máy bơm tức thì (E-STOP).

        Thiết kế ưu tiên an toàn tính mạng/thiết bị:
          - **Cố ý KHÔNG áp dụng Rate Limiter** để người vận hành luôn bấm dừng khẩn cấp
            được ngay lập tức dù vừa thao tác liên tục trước đó.
          - Không yêu cầu trường payload bắt buộc -> giảm thiểu mọi rào cản khi khẩn cấp.
          - Gửi trực tiếp `motor_state=0`, `auto_mode=0` với dấu vết `source="WEB_ESTOP"`
            qua `ctrl.sock` để ngắt bơm và khóa chế độ tự động đồng thời.
        """
        ok, resp, latency_ms = send_ctrl_cmd(
            config.ctrl_sock_path,
            {"cmd": "SET_MOTOR", "motor_state": 0, "auto_mode": 0, "source": "WEB_ESTOP"},
            timeout_sec=config.ctrl_timeout_sec,
        )
        if not ok or not isinstance(resp, dict):
            return _err(
                "IPC_UNAVAILABLE",
                "Không nhận được ACK dừng khẩn cấp từ ce224-tcp!",
                503,
                details={"latency_ms": latency_ms},
            )
        return _ok(
            {
                "cmd": "EMERGENCY_STOP",
                "auto_mode": 0,
                "motor_state": 0,
                "esp_connected": bool(resp.get("esp_connected", False)),
                "latency_ms": latency_ms,
            }
        )

    # ------------------------------------------------------------------
    # Route 7-8/14: Bàn phím ảo LCD & Đồng bộ biểu đồ sang màn hình vật lý
    # ------------------------------------------------------------------
    @app.post("/api/hmi/button")
    def api_hmi_button() -> tuple[Response, int]:
        """
        Route 7/14 (`POST /api/hmi/button`): Bơm sự kiện nhấn phím ảo 4 nút tới `ce224_hmi`.

        Áp dụng `ctrl_limiter`, kiểm tra allowlist 4 phím hợp lệ (`UP`, `DOWN`, `OK`, `ESC`)
        và gửi gói datagram `BTN <KEY>` qua `/run/ce224/hmi.sock`.
        """
        # Chống bấm liên thanh làm nghẽn hàng đợi sự kiện LVGL trên màn hình LCD
        client_ip = request.remote_addr or "local"
        if not ctrl_limiter.allow(client_ip):
            return _err("RATE_LIMITED", "Thao tác nút quá nhanh.", 429)

        body, err_resp = _parse_json_body()
        if err_resp is not None or body is None:
            # Trả lỗi 415/422 nếu không phải JSON object
            return err_resp  # type: ignore[return-value]

        # Xác thực tên phím nằm đúng trong 4 phím vật lý của màn hình ILI9341
        btn = body.get("button")
        if not isinstance(btn, str) or btn.strip().upper() not in ("UP", "DOWN", "OK", "ESC"):
            return _err("VALIDATION_ERROR", "button phải là UP, DOWN, OK hoặc ESC.", 422)

        # Gửi datagram không kết nối sang tiến trình ce224-hmi
        ok, detail = send_hmi_button(config.hmi_sock_path, btn)
        if not ok:
            return _err("HMI_UNAVAILABLE", "Không thể gửi phím tới màn hình LCD (ce224-hmi).", 503)
        return _ok({"sent": detail})

    @app.post("/api/hmi/chart-sync")
    def api_hmi_chart_sync() -> tuple[Response, int]:
        """
        Route 8/14 (`POST /api/hmi/chart-sync`): Kích hoạt đồng bộ vẽ biểu đồ lên màn hình LCD.

        Gửi lệnh `CHART_REQ` qua `/run/ce224/db.sock` tới `Database_manager.py` để tái tạo
        `/run/ce224/chart.bin` và đánh thức `ce224_hmi` hiển thị cùng khung thời gian với Web.
        """
        body, err_resp = _parse_json_body()
        if err_resp is not None or body is None:
            # Trả lỗi 415/422 nếu thân request sai định dạng JSON
            return err_resp  # type: ignore[return-value]

        # Đọc và kiểm tra các tham số đại lượng, chế độ khoảng và giá trị
        metric = str(body.get("metric", "soil_humidity"))
        range_mode = str(body.get("range_mode", "DAYS")).upper()
        value = str(body.get("value", "1"))
        if metric not in ("temperature", "air_humidity", "soil_humidity"):
            return _err("VALIDATION_ERROR", "metric không hợp lệ để đồng bộ lên LCD.", 422)
        if range_mode not in ("TIME", "DAYS"):
            return _err("VALIDATION_ERROR", "range_mode phải là TIME hoặc DAYS.", 422)

        # Gửi yêu cầu RPC đồng bộ biểu đồ sang Database_manager.py
        ok, resp, latency_ms = send_db_chart_sync(config.db_sock_path, metric, range_mode, value)
        if not ok or not isinstance(resp, dict):
            return _err("DB_IPC_UNAVAILABLE", "Không thể đồng bộ biểu đồ sang ce224-db.", 503)
        return _ok({"chart": resp, "latency_ms": latency_ms})

    # ------------------------------------------------------------------
    # Route 9-14/14: Biểu đồ lịch sử, Phân trang SQLite, Xuất CSV & SQL Explorer
    # ------------------------------------------------------------------
    @app.get("/api/charts")
    def api_charts() -> tuple[Response, int]:
        """
        Route 9/14 (`GET /api/charts`): Trả chuỗi thời gian cảm biến và thống kê cho biểu đồ SVG.

        Query params: `metric` (`temperature`/`air_humidity`/`soil_humidity`/`all`),
        `rangeMode` (`TIME`/`DAYS`), `startTime` (`HH:MM:SS`), `days` (`1..30`), `maxPoints` (`10..500`).
        """
        metric = request.args.get("metric", "soil_humidity").strip()
        range_mode = request.args.get("rangeMode", "DAYS").strip()
        start_time = request.args.get("startTime", "00:00:00").strip()
        try:
            days = int(request.args.get("days", "1"))
            max_points = int(request.args.get("maxPoints", "180"))
            data = repo.get_charts(
                metric=metric,
                range_mode=range_mode,
                start_time=start_time,
                days=days,
                max_points=max_points,
            )
            return _ok(data)
        except ValueError as exc:
            # Lỗi ép kiểu số nguyên hoặc tham số ngoài phạm vi hợp lệ
            return _err("VALIDATION_ERROR", str(exc), 422)
        except FileNotFoundError:
            # Chưa có tệp CSDL SQLite trên đĩa
            return _err("DB_UNAVAILABLE", "Không tìm thấy cơ sở dữ liệu SQLite.", 503)

    @app.get("/api/db/overview")
    def api_db_overview() -> tuple[Response, int]:
        """
        Route 10/14 (`GET /api/db/overview`): Trả thống kê dung lượng DB/WAL, số bản ghi và DDL các bảng.
        """
        try:
            return _ok(repo.get_overview())
        except FileNotFoundError:
            return _err("DB_UNAVAILABLE", "Không tìm thấy cơ sở dữ liệu SQLite.", 503)

    @app.get("/api/db/readings")
    def api_db_readings() -> tuple[Response, int]:
        """
        Route 11/14 (`GET /api/db/readings`): Truy vấn bảng `sensor_readings` có phân trang và bộ lọc.

        Query params: `page`, `pageSize`, `from`, `to`, `faceState` (`0..4`), `sortOrder` (`asc`/`desc`).
        """
        try:
            page = int(request.args.get("page", "1"))
            page_size = int(request.args.get("pageSize", "20"))
            # Chỉ chuyển faceState sang số nguyên khi người dùng thực sự chọn giá trị lọc (khác rỗng)
            face_raw = request.args.get("faceState")
            face_state = int(face_raw) if face_raw not in (None, "") else None
            res = repo.list_readings(
                page=page,
                page_size=page_size,
                date_from=request.args.get("from") or None,
                date_to=request.args.get("to") or None,
                face_state=face_state,
                sort_order=request.args.get("sortOrder", "desc"),
            )
            # Trả mảng bản ghi trong `data` và siêu dữ liệu phân trang trong khóa gốc `pagination`
            return _ok(res["data"], extra={"pagination": res["pagination"]})
        except ValueError as exc:
            return _err("VALIDATION_ERROR", str(exc), 422)
        except FileNotFoundError:
            return _err("DB_UNAVAILABLE", "Không tìm thấy cơ sở dữ liệu SQLite.", 503)

    @app.get("/api/db/watering-log")
    def api_db_watering_log() -> tuple[Response, int]:
        """
        Route 12/14 (`GET /api/db/watering-log`): Truy vấn nhật ký tưới `watering_log` có phân trang.

        Query params: `page`, `pageSize`, `mode` (`AUTO`/`MANUAL`), `source`, `sortOrder` (`asc`/`desc`).
        """
        try:
            page = int(request.args.get("page", "1"))
            page_size = int(request.args.get("pageSize", "20"))
            res = repo.list_watering_log(
                page=page,
                page_size=page_size,
                mode=request.args.get("mode") or None,
                source=request.args.get("source") or None,
                sort_order=request.args.get("sortOrder", "desc"),
            )
            return _ok(res["data"], extra={"pagination": res["pagination"]})
        except ValueError as exc:
            return _err("VALIDATION_ERROR", str(exc), 422)
        except FileNotFoundError:
            return _err("DB_UNAVAILABLE", "Không tìm thấy cơ sở dữ liệu SQLite.", 503)

    @app.get("/api/db/export")
    def api_db_export() -> Response | tuple[Response, int]:
        """
        Route 13/14 (`GET /api/db/export`): Tải tệp CSV an toàn (chống CSV Formula Injection).

        Query params: `table` (`sensor_readings`/`watering_log`), `limit` (mặc định 10.000, tối đa 50.000).
        Gắn header `Content-Disposition: attachment` ép trình duyệt tải về máy và `Cache-Control: no-store`.
        """
        table = request.args.get("table", "sensor_readings").strip()
        try:
            limit = int(request.args.get("limit", "10000"))
            filename, csv_text = repo.export_csv(table, limit=limit)
        except ValueError as exc:
            return _err("VALIDATION_ERROR", str(exc), 422)
        except FileNotFoundError:
            return _err("DB_UNAVAILABLE", "Không tìm thấy cơ sở dữ liệu SQLite.", 503)

        # Trả trực tiếp luồng văn bản CSV UTF-8 từ RAM với tên tệp có gắn timestamp
        return Response(
            csv_text,
            status=200,
            mimetype="text/csv; charset=utf-8",
            headers={
                "Content-Disposition": f'attachment; filename="{filename}"',
                "Cache-Control": "no-store",
            },
        )

    @app.post("/api/db/query")
    def api_db_query() -> tuple[Response, int]:
        """
        Route 14/14 (`POST /api/db/query`): Read-Only SQL Explorer được bảo vệ 5 lớp độc lập.

        Áp dụng `sql_limiter` riêng (25 req/10s) chống spam truy vấn nặng CPU, xác thực
        trường `sql` là chuỗi ký tự rồi ủy quyền thực thi cho `repo.execute_readonly_sql()`.
        """
        # Giới hạn tốc độ truy vấn SQL theo IP
        client_ip = request.remote_addr or "local"
        if not sql_limiter.allow(client_ip):
            return _err("RATE_LIMITED", "Quá nhiều truy vấn SQL liên tiếp, vui lòng chờ.", 429)

        body, err_resp = _parse_json_body()
        if err_resp is not None or body is None:
            # Trả lỗi 415/422 nếu không gửi JSON object hợp lệ
            return err_resp  # type: ignore[return-value]

        # Xác thực trường 'sql' phải là chuỗi ký tự
        sql = body.get("sql")
        if not isinstance(sql, str):
            return _err("VALIDATION_ERROR", "Trường 'sql' phải là chuỗi ký tự.", 422)

        try:
            # Chạy truy vấn qua đủ 5 lớp phòng thủ trong Ce224DbRepo
            result = repo.execute_readonly_sql(sql)
            return _ok(result)
        except SqlQueryError as exc:
            # Chuyển trực tiếp mã lỗi bảo mật/cú pháp/timeout (400/403/422) về frontend
            return _err(exc.code, exc.message, exc.status_code)
        except FileNotFoundError:
            return _err("DB_UNAVAILABLE", "Không tìm thấy cơ sở dữ liệu SQLite.", 503)

    # Trả về đối tượng ứng dụng Flask hoàn chỉnh cho Waitress hoặc bộ test
    return app
