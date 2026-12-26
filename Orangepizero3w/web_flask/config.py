"""
================================================================================
FILE:        web_flask/config.py
MODULE:      Cấu hình trung tâm cho Web HMI Flask (CE224 v2 Smart Irrigation)
VAI TRÒ:     Định nghĩa toàn bộ tham số đường dẫn IPC, cơ sở dữ liệu SQLite,
             cấu hình mạng HTTP/WSGI và các ngưỡng giới hạn an toàn cho máy chủ
             Web HMI chạy trên Orange Pi Zero 3W.

INPUT / OUTPUT:
  - Input  : Các biến môi trường hệ thống mang tiền tố `CE224_*` (thường được
             cấp từ unit `systemd/ce224-web.service` hoặc shell khi chạy thử)
             và/hoặc tham số ghi đè từ CLI trong `run_server.py`.
  - Output : Đối tượng `WebConfig` bất biến (`@dataclass(frozen=True)`) được
             truyền vào `create_app(cfg)` và các lớp tầng dưới.

LIÊN KẾT VỚI CÁC MODULE & TIẾN TRÌNH NỀN:
  - `web_flask/run_server.py` : Gọi `WebConfig.from_env()` làm cấu hình nền rồi
                                cho phép ghi đè qua `argparse` trước khi khởi
                                chạy Waitress WSGI.
  - `web_flask/app.py`        : Lưu `WebConfig` trong `app.config["CE224_CONFIG"]`,
                                dùng giới hạn `max_content_bytes`, `max_sql_rows`,
                                `esp_stale_ms`, `ctrl_timeout_sec` và các đường
                                dẫn socket/DB cho 14 route Flask.
  - `web_flask/ipc_bridge.py` : Sử dụng `live_json_path`, `ctrl_sock_path`,
                                `hmi_sock_path`, `db_sock_path`, `esp_stale_ms`,
                                `ctrl_timeout_sec` để nói chuyện trực tiếp với
                                tiến trình C (`ce224_tcp_server`, `ce224_hmi`)
                                và tiến trình DB (`Database_manager.py`).
  - `web_flask/db_repo.py`    : Sử dụng `db_path` (chế độ chỉ đọc WAL) và
                                `max_sql_rows` cho SQL Explorer.

NGUYÊN TẮC THIẾT KẾ NHÚNG:
  - Tách biệt rõ dữ liệu lưu trữ lâu dài trên thẻ nhớ/eMMC (`/var/lib/ce224`)
    với dữ liệu tức thời và socket IPC trên RAM tmpfs (`/run/ce224`) để tránh
    mài mòn bộ nhớ Flash (Zero Flash Wear).
  - Dùng `frozen=True` để cấu hình hoàn toàn bất biến (immutable) và an toàn
    đa luồng (thread-safe) khi nhiều luồng Waitress cùng đọc đồng thời.
================================================================================
"""

# ==============================================================================
# KHAI BÁO THƯ VIỆN CHUẨN
# ==============================================================================
from dataclasses import dataclass  # Khai báo cấu trúc dữ liệu bất biến gọn nhẹ, sinh sẵn __init__/__repr__
import os                          # Đọc biến môi trường hệ thống (os.environ) khi nạp cấu hình runtime


# ==============================================================================
# LỚP CẤU HÌNH BẤT BIẾN CHO MÁY CHỦ WEB HMI
# ==============================================================================
@dataclass(frozen=True)
class WebConfig:
    """
    Cấu hình bất biến (immutable) cho toàn bộ ứng dụng Flask Web HMI CE224 v2.

    Việc đặt `frozen=True` khóa toàn bộ thuộc tính ngay sau khi khởi tạo:
      - Ngăn mọi thao tác vô tình sửa đổi cấu hình trong lúc runtime.
      - Đảm bảo an toàn tuyệt đối (thread-safety) khi 2..16 luồng worker của
        Waitress cùng truy cập đọc đồng thời mà không cần cơ chế khóa (lock).

    Thuộc tính:
        db_path (str): Đường dẫn tệp CSDL SQLite WAL trên Flash (mở chỉ đọc).
        live_json_path (str): Đường dẫn tệp JSON trạng thái tức thời trên RAM tmpfs.
        ctrl_sock_path (str): Unix SOCK_STREAM điều khiển trực tiếp tới `ce224_tcp_server`.
        db_sock_path (str): Unix SOCK_STREAM gửi yêu cầu đồng bộ biểu đồ tới `Database_manager.py`.
        hmi_sock_path (str): Unix SOCK_DGRAM bơm phím ảo 4 nút tới màn hình `ce224_hmi`.
        host (str): Địa chỉ IP lắng nghe HTTP (mặc định `0.0.0.0` cho toàn mạng LAN/Hotspot).
        port (int): Cổng TCP phục vụ Web HMI (mặc định `5000`).
        threads (int): Số luồng worker xử lý request của Waitress (kẹp cứng trong `[2..16]`).
        esp_stale_ms (int): Ngưỡng quá hạn mất kết nối ESP32 tính bằng mili-giây (`15000 ms`).
        ctrl_timeout_sec (float): Thời gian chờ tối đa (giây) cho mỗi lệnh RPC điều khiển.
        max_sql_rows (int): Số dòng kết quả tối đa trả về từ Read-Only SQL Explorer.
        max_content_bytes (int): Giới hạn kích thước thân HTTP request (64 KiB) chống DoS RAM.
    """

    # Đường dẫn CSDL lịch sử SQLite WAL nằm trên lưu trữ bền vững; web_flask chỉ mở ?mode=ro
    db_path: str = "/var/lib/ce224/sensor_data.db"
    # Tệp trạng thái cảm biến & bơm cập nhật mỗi ~2s trên RAM tmpfs do ce224_tcp_server ghi nguyên tử
    live_json_path: str = "/run/ce224/live_state.json"
    # Socket Unix SOCK_STREAM của ce224_tcp_server: nhận lệnh SET_MODE, SET_MOTOR, PING trực tiếp
    ctrl_sock_path: str = "/run/ce224/ctrl.sock"
    # Socket Unix SOCK_STREAM của Database_manager.py: nhận lệnh CHART_REQ để vẽ biểu đồ lên LCD
    db_sock_path: str = "/run/ce224/db.sock"
    # Socket Unix SOCK_DGRAM của ce224_hmi (LVGL): nhận gói phím ảo "BTN UP/DOWN/OK/ESC"
    hmi_sock_path: str = "/run/ce224/hmi.sock"
    # Lắng nghe trên mọi giao diện mạng (Wi-Fi LAN / AP Hotspot của Orange Pi Zero 3W)
    host: str = "0.0.0.0"
    # Cổng HTTP mặc định của dịch vụ ce224-web.service
    port: int = 5000
    # Số luồng Waitress mặc định = 4: cân bằng giữa đáp ứng đa thiết bị và mức RAM tối đa 128 MB
    threads: int = 4
    # Ngưỡng 15.000 ms (15 giây): nếu không nhận gói mới từ ESP32 quá ngưỡng này sẽ báo STALE/FAULT
    esp_stale_ms: int = 15000
    # Timeout 1.5 giây cho mỗi cuộc gọi Unix RPC điều khiển để không treo luồng worker Web
    ctrl_timeout_sec: float = 1.5
    # Trần 500 dòng cho SQL Explorer nhằm tránh phình bộ nhớ JSON response trên bo mạch nhúng
    max_sql_rows: int = 500
    # Giới hạn thân HTTP request 65.536 byte (64 KiB) ngăn tấn công gửi payload khổng lồ gây OOM
    max_content_bytes: int = 65536

    @classmethod
    def from_env(cls) -> "WebConfig":
        """
        Khởi tạo đối tượng `WebConfig` bằng cách đọc các biến môi trường `CE224_*`.

        Nếu biến môi trường nào không được thiết lập, phương thức sẽ tự động quay về
        giá trị mặc định khai báo trên lớp `WebConfig`. Tham số số luồng `threads`
        luôn được kẹp an toàn trong đoạn `[2, 16]` để tránh nghẽn (quá ít luồng)
        hoặc cạn RAM trên Orange Pi Zero 3W (quá nhiều luồng).

        Returns:
            WebConfig: Bản thể cấu hình bất biến đã hoàn tất nạp từ môi trường.

        Raises:
            ValueError: Nếu `CE224_WEB_PORT` hoặc `CE224_WEB_THREADS` chứa chuỗi
                không thể chuyển đổi sang số nguyên.
        """
        return cls(
            # Ghi đè đường dẫn tệp SQLite nếu có biến môi trường CE224_DB_PATH
            db_path=os.environ.get("CE224_DB_PATH", cls.db_path),
            # Ghi đè đường dẫn live_state.json trên RAM tmpfs nếu có CE224_LIVE_JSON
            live_json_path=os.environ.get("CE224_LIVE_JSON", cls.live_json_path),
            # Ghi đè socket điều khiển ce224-tcp nếu có CE224_CTRL_SOCK
            ctrl_sock_path=os.environ.get("CE224_CTRL_SOCK", cls.ctrl_sock_path),
            # Ghi đè socket dịch vụ DB nếu có CE224_DB_SOCK
            db_sock_path=os.environ.get("CE224_DB_SOCK", cls.db_sock_path),
            # Ghi đè socket phím ảo HMI nếu có CE224_HMI_SOCK
            hmi_sock_path=os.environ.get("CE224_HMI_SOCK", cls.hmi_sock_path),
            # Ghi đè địa chỉ IP lắng nghe HTTP nếu có CE224_WEB_HOST
            host=os.environ.get("CE224_WEB_HOST", cls.host),
            # Đọc cổng TCP từ CE224_WEB_PORT và ép kiểu sang số nguyên
            port=int(os.environ.get("CE224_WEB_PORT", str(cls.port))),
            # Đọc số luồng worker và kẹp cứng (clamp) trong [2..16] bảo vệ CPU/RAM bo mạch nhúng
            threads=max(2, min(16, int(os.environ.get("CE224_WEB_THREADS", str(cls.threads))))),
        )
