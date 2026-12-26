#!/usr/bin/env python3
"""
================================================================================
FILE:        web_flask/run_server.py
SERVICE:     ce224-web.service (systemd Type=notify, chạy dưới User=ce224)
VAI TRÒ:     Điểm khởi chạy Production WSGI cho Web HMI Flask của hệ thống Tưới
             Cây Thông Minh CE224 v2 trên Orange Pi Zero 3W.

KIẾN TRÚC VẬN HÀNH PRODUCTION (WAITRESS + SYSTEMD WATCHDOG):
  - Sử dụng máy chủ WSGI đa luồng thuần Python `Waitress` thay thế hoàn toàn
    dev server đơn luồng của Flask, phục vụ ổn định nhiều trình duyệt LAN/AP
    song song trong giới hạn tài nguyên nhúng (`MemoryMax=128M`).
  - Tích hợp đầy đủ giao thức `sd_notify` của systemd không cần thư viện C ngoài:
      1. Gửi `READY=1` ngay khi máy chủ Waitress đã bind cổng và sẵn sàng nhận HTTP.
      2. Chạy luồng nền daemon `_watchdog_loop()` gửi nhịp tim `WATCHDOG=1` mỗi
         10 giây để systemd giám sát tiến trình còn sống (tự khởi động lại nếu treo).
      3. Bắt tín hiệu `SIGTERM` / `SIGINT` gửi `STOPPING=1` và gọi `server.close()`
         đóng socket lắng nghe gọn gàng (graceful shutdown).

INPUT / OUTPUT:
  - Input  :
      + Biến môi trường `CE224_*` (qua `WebConfig.from_env()`) và `NOTIFY_SOCKET`
        (do systemd tự động bơm vào tiến trình khi chạy dưới `Type=notify`).
      + Tham số dòng lệnh CLI tùy chọn (`--host`, `--port`, `--threads`, `--db`,
        `--live-json`, `--ctrl-sock`, `--db-sock`, `--hmi-sock`) ghi đè cấu hình nền.
  - Output :
      + Máy chủ HTTP WSGI lắng nghe tại `http://<host>:<port>` (mặc định `:5000`).
      + Dòng log trạng thái khởi động xả ngay ra `stdout` cho `journald` và mã
        thoát tiến trình `0` khi dừng sạch.

LIÊN KẾT VỚI CÁC MODULE & TỆP KHÁC:
  - `web_flask/config.py`         : Cung cấp lớp `WebConfig` và `from_env()`.
  - `web_flask/app.py`            : Cung cấp factory `create_app(cfg)` trả về ứng dụng Flask.
  - `systemd/ce224-web.service`   : Khai báo chạy `run_server.py`, bật `Type=notify`,
                                    `WatchdogSec`, `MemoryMax=128M`, `User=ce224`.
================================================================================
"""

# ==============================================================================
# KHAI BÁO THƯ VIỆN CHUẨN & THƯ VIỆN PRODUCTION WSGI
# ==============================================================================
import argparse       # Phân tích các cờ dòng lệnh ghi đè cấu hình môi trường (--host, --port, --threads...)
import os             # Đọc biến môi trường NOTIFY_SOCKET do systemd cấp phát
import signal         # Đăng ký bộ xử lý tín hiệu SIGTERM / SIGINT để tắt máy chủ an toàn
import socket         # Mở Unix Datagram Socket gửi thông điệp sd_notify tới systemd
import sys            # Trả mã thoát chuẩn UNIX của tiến trình thông qua sys.exit()
import threading      # Chạy luồng nền Watchdog và đồng bộ dừng sạch bằng threading.Event
import time           # Giữ sẵn cho các thao tác thời gian/chẩn đoán nếu cần mở rộng

from waitress.server import create_server  # Máy chủ WSGI đa luồng chuẩn production, gọn nhẹ cho ARM64 nhúng

from app import create_app                 # Hàm factory dựng ứng dụng Flask kèm 14 route & security middleware
from config import WebConfig               # Lớp cấu hình bất biến đọc từ môi trường và tham số CLI


# ==============================================================================
# GIAO THỨC THÔNG BÁO TRẠNG THÁI CHO SYSTEMD (SD_NOTIFY)
# ==============================================================================
def sd_notify(msg: str) -> None:
    """
    Gửi thông điệp trạng thái (`READY=1`, `WATCHDOG=1`, `STOPPING=1`) tới systemd
    thông qua Unix Datagram Socket khai báo trong biến môi trường `NOTIFY_SOCKET`.

    Cơ chế an toàn:
      - Tự động bỏ qua êm ái (no-op) khi chạy trực tiếp trên terminal phát triển
        hoặc trên Windows (nơi không có biến `NOTIFY_SOCKET`).
      - Hỗ trợ chuẩn Linux Abstract Namespace Socket (đường dẫn bắt đầu bằng `@`
        được đổi thành byte NUL `\\0` theo đặc tả `sd_notify(3)`).
      - Bắt mọi `OSError` để lỗi nhỏ trên kênh giám sát không làm sập Web HMI.

    Args:
        msg (str): Thông điệp ASCII chuẩn systemd (ví dụ `"READY=1"`, `"WATCHDOG=1"`).
    """
    # Đọc đường dẫn socket thông báo do systemd bơm vào tiến trình Type=notify
    sock_path = os.environ.get("NOTIFY_SOCKET")
    if not sock_path:
        # Không chạy dưới systemd -> thoát sớm không làm gì cả
        return
    if sock_path.startswith("@"):
        # Quy ước Linux Abstract Socket: thay ký tự '@' đầu tiên bằng byte NUL '\0'
        sock_path = "\0" + sock_path[1:]
    try:
        # Mở socket DGRAM cục bộ trong khối with (tự đóng FD), gửi gói ASCII rồi kết thúc ngay
        with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as sock:
            sock.sendto(msg.encode("ascii"), sock_path)
    except OSError:
        # Nuốt lỗi I/O phòng trường hợp socket systemd tạm thời chưa sẵn sàng hoặc đang shutdown
        pass


# ==============================================================================
# HÀM CHÍNH KHỞI TẠO CẤU HÌNH, WAITRESS WSGI, WATCHDOG & SIGNAL HANDLERS
# ==============================================================================
def main() -> int:
    """
    Hàm entrypoint chính khởi tạo và vận hành máy chủ Waitress WSGI cho Web HMI.

    Quy trình thực thi:
      1. Nạp cấu hình mặc định từ biến môi trường bằng `WebConfig.from_env()`.
      2. Phân tích tham số CLI (`argparse`) cho phép ghi đè bất kỳ đường dẫn/cổng nào.
      3. Tạo ứng dụng Flask (`create_app`) và gắn vào máy chủ đa luồng Waitress.
      4. Thiết lập luồng daemon Watchdog (nhịp 10 giây) và bộ bắt tín hiệu SIGTERM/SIGINT.
      5. Báo `READY=1` cho systemd, chạy vòng lặp phục vụ HTTP `server.run()` và
         đảm bảo phát `STOPPING=1` trong khối `finally:` trước khi thoát.

    Returns:
        int: Mã thoát tiến trình (`0` khi dừng sạch không lỗi).
    """
    # Bước 1: Nạp cấu hình cơ sở từ biến môi trường CE224_* làm giá trị mặc định cho CLI
    base = WebConfig.from_env()
    # Bước 2: Khai báo các tham số dòng lệnh cho phép linh hoạt triển khai/kiểm thử
    parser = argparse.ArgumentParser(description="CE224 v2 Smart Irrigation Flask Web Server")
    parser.add_argument("--host", default=base.host, help="Bind host (default: 0.0.0.0)")
    parser.add_argument("--port", type=int, default=base.port, help="Bind port (default: 5000)")
    parser.add_argument("--threads", type=int, default=base.threads, help="Worker threads")
    parser.add_argument("--db", default=base.db_path, help="SQLite database path")
    parser.add_argument("--live-json", default=base.live_json_path, help="tmpfs live_state.json")
    parser.add_argument("--ctrl-sock", default=base.ctrl_sock_path, help="ce224-tcp ctrl.sock")
    parser.add_argument("--db-sock", default=base.db_sock_path, help="ce224-db db.sock")
    parser.add_argument("--hmi-sock", default=base.hmi_sock_path, help="ce224-hmi hmi.sock")
    args = parser.parse_args()

    # Bước 3: Hợp nhất cấu hình cuối cùng thành đối tượng WebConfig bất biến (frozen)
    cfg = WebConfig(
        db_path=args.db,
        live_json_path=args.live_json,
        ctrl_sock_path=args.ctrl_sock,
        db_sock_path=args.db_sock,
        hmi_sock_path=args.hmi_sock,
        host=args.host,
        port=args.port,
        # Kẹp cứng số luồng worker trong [2..16] tránh quá tải RAM/CPU trên Orange Pi Zero 3W
        threads=max(2, min(16, args.threads)),
    )

    # Bước 4: Khởi tạo ứng dụng Flask qua Application Factory với cấu hình đã xác thực
    app = create_app(cfg)
    # Khởi tạo đối tượng máy chủ Waitress (đã bind socket lắng nghe ngay lúc create_server trả về)
    server = create_server(
        app,
        host=cfg.host,
        port=cfg.port,
        threads=cfg.threads,        # Hồ luồng (thread pool) phục vụ đồng thời nhiều trình duyệt
        channel_timeout=30,         # Tự đóng kết nối HTTP keep-alive nhàn rỗi quá 30s (chống cạn FD)
        cleanup_interval=10,        # Chu kỳ quét dọn kênh kết nối chết mỗi 10 giây
        ident="CE224-WebHMI",       # Ghi đè header Server mặc định của Waitress để ẩn phiên bản phần mềm
    )

    # Cờ sự kiện đồng bộ giữa luồng chính, signal handler và luồng Watchdog để dừng tức thì
    stop_ev = threading.Event()

    def _watchdog_loop() -> None:
        """
        Vòng lặp nhịp tim (heartbeat) gửi `WATCHDOG=1` mỗi 10 giây cho systemd.

        Sử dụng `stop_ev.wait(10.0)` thay vì `time.sleep(10.0)` để luồng thoát ngay
        lập tức khi `stop_ev.set()` được gọi lúc tắt dịch vụ (không bị trì hoãn 10s).
        """
        while not stop_ev.wait(10.0):
            sd_notify("WATCHDOG=1")

    def _handle_sig(_signum: int, _frame: object) -> None:
        """
        Bộ xử lý tín hiệu dừng sạch (Graceful Shutdown) cho `SIGTERM` và `SIGINT`.

        Bật cờ dừng Watchdog, thông báo `STOPPING=1` cho systemd rồi đóng socket lắng
        nghe của Waitress để vòng lặp `server.run()` kết thúc an toàn.
        """
        stop_ev.set()
        sd_notify("STOPPING=1")
        server.close()

    # Đăng ký bắt SIGTERM (từ `systemctl stop/restart`) và SIGINT (Ctrl+C khi chạy tay)
    signal.signal(signal.SIGTERM, _handle_sig)
    signal.signal(signal.SIGINT, _handle_sig)

    # Khởi chạy luồng nền Watchdog ở chế độ daemon=True để không chặn tiến trình thoát
    wd_thread = threading.Thread(target=_watchdog_loop, daemon=True)
    wd_thread.start()

    # In thông báo khởi động kèm flush=True để systemd-journald ghi nhận ngay không bị đệm
    print(
        f"[WEB-HMI] CE224 Flask/Waitress listening on http://{cfg.host}:{cfg.port} "
        f"(threads={cfg.threads}, db={cfg.db_path})",
        flush=True,
    )
    # Thông báo systemd rằng dịch vụ đã sẵn sàng nhận kết nối HTTP trên cổng cấu hình
    sd_notify("READY=1")
    try:
        # Chạy vòng lặp phục vụ HTTP đồng bộ (chặn tại đây cho tới khi nhận tín hiệu dừng)
        server.run()
    finally:
        # Đảm bảo luôn báo dừng cho luồng Watchdog và systemd kể cả khi có ngoại lệ bất ngờ
        stop_ev.set()
        sd_notify("STOPPING=1")
    return 0


# ==============================================================================
# ĐIỂM VÀO CHƯƠNG TRÌNH KHI THỰC THI TRỰC TIẾP
# ==============================================================================
if __name__ == "__main__":
    # Trả mã thoát của hàm main() về hệ điều hành / systemd
    sys.exit(main())
