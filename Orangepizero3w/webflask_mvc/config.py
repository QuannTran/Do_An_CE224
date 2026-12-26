"""
================================================================================
FILE:        webflask_mvc/config.py
MODULE:      Cấu hình trung tâm bất biến cho RESTful Web API MVC (CE224 v2)
VAI TRÒ:     Đóng gói toàn bộ đường dẫn SQLite WAL, Unix Domain Socket IPC,
             tham số bảo mật xác thực (PBKDF2 + HMAC Token), giới hạn tài nguyên
             và chế độ hoạt động (Orange Pi thực tế / Mô phỏng trên Windows).

NGUYÊN TẮC OOP & NHÚNG:
  - Dùng `@dataclass(frozen=True)` để cấu hình hoàn toàn bất biến (immutable) và
    an toàn đa luồng (thread-safe) khi nhiều worker Waitress cùng đọc song song.
  - Tự động nhận diện nền tảng:
      + Trên Orange Pi Linux (`socket.AF_UNIX` khả dụng): dùng `LinuxUnixIpcGateway`
        đọc thẳng `/var/lib/ce224/sensor_data.db` và `/run/ce224/*`.
      + Trên Windows (hoặc khi bật `CE224_MOCK_IPC=1`): tự động kích hoạt
        `SimulatedIpcGateway` + DB mẫu cục bộ để kiểm thử 100% API bằng Postman
        mà không cần cắm phần cứng vật lý và KHÔNG đụng vào CSDL thật.
================================================================================
"""

from dataclasses import dataclass
import os
from pathlib import Path
import socket


# Thư mục gốc của gói webflask_mvc (dùng xác định đường dẫn DB demo khi chạy trên Windows)
PACKAGE_ROOT = Path(__file__).resolve().parent


def _parse_bool_env(name: str, default: bool = False) -> bool:
    """Chuyển đổi biến môi trường dạng '1'/'true'/'yes' sang bool an toàn."""
    raw = os.environ.get(name)
    if raw is None:
        return default
    return raw.strip().lower() in ("1", "true", "yes", "on")


@dataclass(frozen=True)
class MvcConfig:
    """
    Cấu hình bất biến cho toàn bộ máy chủ RESTful API CE224 WebFlask MVC.

    Thuộc tính quan trọng:
      - db_path          : Đường dẫn tệp SQLite WAL (`sensor_data.db`, chỉ mở `?mode=ro`).
      - live_json_path   : Đường dẫn tệp JSON telemetry 2s trên RAM tmpfs (`/run/ce224/live_state.json`).
      - chart_bin_path   : Đường dẫn tệp biểu đồ nhị phân 600 byte (`/run/ce224/chart.bin`).
      - ctrl_sock_path   : Unix SOCK_STREAM điều khiển bơm trực tiếp (`/run/ce224/ctrl.sock`).
      - db_sock_path     : Unix SOCK_STREAM gửi lệnh `CHART_REQ` tới `Database_manager.py`.
      - hmi_sock_path    : Unix SOCK_DGRAM bơm phím ảo 4 nút tới màn hình LVGL (`/run/ce224/hmi.sock`).
      - ipc_mode         : `"auto"` | `"unix"` | `"mock"` — chế độ chọn IPC Gateway (Strategy Pattern).
      - auto_seed_demo_db: Tự tạo bản sao DB mẫu cục bộ 2 bảng khi chạy chế độ mock mà chưa có file DB.
      - auth_secret      : Khóa bí mật ký Bearer Token HMAC-SHA256 (nên ghi đè qua biến môi trường).
      - token_ttl_sec    : Thời hạn hiệu lực của Bearer Token sau khi đăng nhập (mặc định 8 giờ).
      - users_store_path : Tùy chọn tệp JSON lưu tài khoản cục bộ (nếu `None` -> lưu trong RAM).
    """

    # Đường dẫn CSDL SQLite WAL chỉ đọc (2 bảng gốc sensor_readings & watering_log)
    db_path: str = "/var/lib/ce224/sensor_data.db"
    # Đường dẫn tệp trạng thái tức thời trên RAM tmpfs (Zero Flash Wear)
    live_json_path: str = "/run/ce224/live_state.json"
    # Đường dẫn tệp nhị phân 600 byte + CRC32 biểu đồ do Database_manager.py xuất cho LCD
    chart_bin_path: str = "/run/ce224/chart.bin"
    # Đường dẫn 3 Unix Domain Socket tới các daemon nền C11 & Python trên Orange Pi
    ctrl_sock_path: str = "/run/ce224/ctrl.sock"
    db_sock_path: str = "/run/ce224/db.sock"
    hmi_sock_path: str = "/run/ce224/hmi.sock"

    # Cấu hình mạng HTTP / Waitress WSGI (mặc định cổng 5001 tránh xung đột cổng 5000 của web_flask cũ)
    host: str = "0.0.0.0"
    port: int = 5001
    threads: int = 4

    # Tham số an toàn thời gian thực & chống DoS tài nguyên trên bo mạch nhúng
    esp_stale_ms: int = 15000          # Quá 15 giây không có gói mới từ ESP32 -> cờ stale + FAULT
    ctrl_timeout_sec: float = 1.5      # Giới hạn chờ ACK lệnh điều khiển trên ctrl.sock
    max_sql_rows: int = 500            # Trần dòng kết quả của Read-Only SQL Explorer
    max_content_bytes: int = 65536     # Trần thân HTTP request = 64 KiB chống tràn RAM

    # Cấu hình chế độ IPC & CSDL mẫu cục bộ (hỗ trợ test Postman mượt mà trên Windows)
    ipc_mode: str = "auto"             # "auto" | "unix" | "mock"
    auto_seed_demo_db: bool = True     # Chỉ sinh file demo khi không tìm thấy DB ở chế độ mock

    # Cấu hình Xác thực & Phân quyền (Auth / RBAC)
    auth_secret: str = "ce224-mvc-hmac-secret-change-in-prod-2026"
    token_ttl_sec: int = 28800         # Token có hiệu lực 8 tiếng (28.800 giây)
    users_store_path: str | None = None

    def resolve_ipc_mode(self) -> str:
        """
        Xác định chế độ IPC thực tế (`"unix"` hay `"mock"`) tại thời điểm khởi chạy.

        Quy tắc:
          - Nếu cấu hình ép `"unix"` hoặc `"mock"` -> trả đúng giá trị đó.
          - Nếu là `"auto"`:
              + Nền tảng KHÔNG hỗ trợ `socket.AF_UNIX` (như Windows) -> tự động chọn `"mock"`.
              + Nền tảng Linux nhưng chưa có tiến trình Orange Pi (`/run/ce224/ctrl.sock` và
                `/run/ce224/live_state.json` đều chưa tồn tại) -> tự chuyển `"mock"` khi test cục bộ,
                còn trên Orange Pi có sẵn daemon thì dùng `"unix"` thật.
        """
        mode = (self.ipc_mode or "auto").strip().lower()
        if mode in ("unix", "mock"):
            return mode
        if not hasattr(socket, "AF_UNIX"):
            return "mock"
        if os.path.exists(self.ctrl_sock_path) or os.path.exists(self.live_json_path):
            return "unix"
        return "mock"

    @classmethod
    def from_env(cls) -> "MvcConfig":
        """
        Nạp cấu hình bất biến từ các biến môi trường `CE224_*`.

        Giữ tương thích tên biến môi trường với `web_flask` cũ, đồng thời bổ sung
        các biến riêng cho tầng Auth và chế độ `CE224_MVC_PORT` / `CE224_IPC_MODE`.
        """
        default_ipc = "mock" if _parse_bool_env("CE224_MOCK_IPC", False) else os.environ.get(
            "CE224_IPC_MODE", cls.ipc_mode
        )
        default_db = os.environ.get("CE224_DB_PATH", cls.db_path)
        # Trên Windows nếu chưa truyền CE224_DB_PATH và đường dẫn Linux không tồn tại -> trỏ về bản demo cục bộ
        if not hasattr(socket, "AF_UNIX") and "CE224_DB_PATH" not in os.environ:
            default_db = str(PACKAGE_ROOT / "data" / "demo_sensor_data.db")

        return cls(
            db_path=default_db,
            live_json_path=os.environ.get("CE224_LIVE_JSON", cls.live_json_path),
            chart_bin_path=os.environ.get("CE224_CHART_BIN", cls.chart_bin_path),
            ctrl_sock_path=os.environ.get("CE224_CTRL_SOCK", cls.ctrl_sock_path),
            db_sock_path=os.environ.get("CE224_DB_SOCK", cls.db_sock_path),
            hmi_sock_path=os.environ.get("CE224_HMI_SOCK", cls.hmi_sock_path),
            host=os.environ.get("CE224_WEB_HOST", cls.host),
            port=int(os.environ.get("CE224_MVC_PORT", os.environ.get("CE224_WEB_PORT", str(cls.port)))),
            threads=max(2, min(16, int(os.environ.get("CE224_WEB_THREADS", str(cls.threads))))),
            esp_stale_ms=int(os.environ.get("CE224_ESP_STALE_MS", str(cls.esp_stale_ms))),
            ctrl_timeout_sec=float(os.environ.get("CE224_CTRL_TIMEOUT", str(cls.ctrl_timeout_sec))),
            max_sql_rows=int(os.environ.get("CE224_MAX_SQL_ROWS", str(cls.max_sql_rows))),
            max_content_bytes=int(os.environ.get("CE224_MAX_CONTENT_BYTES", str(cls.max_content_bytes))),
            ipc_mode=default_ipc,
            auto_seed_demo_db=_parse_bool_env("CE224_AUTO_SEED_DEMO", True),
            auth_secret=os.environ.get("CE224_AUTH_SECRET", cls.auth_secret),
            token_ttl_sec=max(300, int(os.environ.get("CE224_TOKEN_TTL_SEC", str(cls.token_ttl_sec)))),
            users_store_path=os.environ.get("CE224_USERS_STORE") or None,
        )
