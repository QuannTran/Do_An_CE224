#!/usr/bin/env python3
"""
================================================================================
FILE:        webflask_mvc/run_server.py
MODULE:      Điểm khởi chạy Production WSGI (Waitress) & Demo Postman (Windows/Linux)
VAI TRÒ:     Khởi chạy máy chủ RESTful API CE224 WebFlask MVC trên cổng riêng
             (mặc định `5001` để không xung đột cổng `5000` của `web_flask/` cũ):
               - Trên Orange Pi Linux: kết nối trực tiếp `/var/lib/ce224/sensor_data.db`
                 và các Unix socket `/run/ce224/*`, tích hợp `systemd sd_notify`.
               - Trên Windows (test Postman): tự động chạy `SimulatedIpcGateway` +
                 sinh bản sao DB mẫu 2 bảng cục bộ `webflask_mvc/data/demo_sensor_data.db`.

VÍ DỤ KHỞI CHẠY:
  - Test Postman nhanh trên Windows:
      python run_server.py --port 5001 --mock-ipc
  - Chạy thật trên Orange Pi với dữ liệu SQLite có sẵn:
      python3 run_server.py --port 5001 --unix-ipc --db /var/lib/ce224/sensor_data.db
================================================================================
"""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import signal
import socket
import sys
import threading

# Đảm bảo gói nội bộ webflask_mvc luôn import được dù chạy từ thư mục nào
_THIS_DIR = str(Path(__file__).resolve().parent)
if _THIS_DIR not in sys.path:
    sys.path.insert(0, _THIS_DIR)

from waitress.server import create_server

from app import create_app
from config import MvcConfig


def sd_notify(msg: str) -> None:
    """Gửi thông điệp `READY=1` / `WATCHDOG=1` / `STOPPING=1` tới systemd (no-op trên Windows)."""
    sock_path = os.environ.get("NOTIFY_SOCKET")
    if not sock_path or not hasattr(socket, "AF_UNIX"):
        return
    if sock_path.startswith("@"):
        sock_path = "\0" + sock_path[1:]
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as sock:
            sock.sendto(msg.encode("ascii"), sock_path)
    except OSError:
        pass


def main() -> int:
    """Phân tích tham số CLI, khởi tạo Flask MVC App và chạy máy chủ Waitress WSGI."""
    base = MvcConfig.from_env()
    parser = argparse.ArgumentParser(
        description="CE224 v2 Smart Irrigation RESTful API Server (OOP + MVC)"
    )
    parser.add_argument("--host", default=base.host, help=f"Địa chỉ lắng nghe (mặc định: {base.host})")
    parser.add_argument("--port", type=int, default=base.port, help=f"Cổng TCP (mặc định: {base.port})")
    parser.add_argument("--threads", type=int, default=base.threads, help="Số luồng Waitress (2..16)")
    parser.add_argument("--db", default=base.db_path, help="Đường dẫn tệp SQLite sensor_data.db")
    parser.add_argument("--live-json", default=base.live_json_path, help="Đường dẫn live_state.json")
    parser.add_argument("--chart-bin", default=base.chart_bin_path, help="Đường dẫn chart.bin (600B)")
    parser.add_argument("--ctrl-sock", default=base.ctrl_sock_path, help="Đường dẫn ctrl.sock")
    parser.add_argument("--db-sock", default=base.db_sock_path, help="Đường dẫn db.sock")
    parser.add_argument("--hmi-sock", default=base.hmi_sock_path, help="Đường dẫn hmi.sock")
    parser.add_argument("--users-store", default=base.users_store_path, help="Tệp JSON lưu tài khoản (tùy chọn)")
    mode_group = parser.add_mutually_exclusive_group()
    mode_group.add_argument("--mock-ipc", action="store_true", help="Ép dùng SimulatedIpcGateway (test Postman)")
    mode_group.add_argument("--unix-ipc", action="store_true", help="Ép dùng LinuxUnixIpcGateway (Orange Pi)")
    args = parser.parse_args()

    ipc_mode = "mock" if args.mock_ipc else ("unix" if args.unix_ipc else base.ipc_mode)
    cfg = MvcConfig(
        db_path=args.db,
        live_json_path=args.live_json,
        chart_bin_path=args.chart_bin,
        ctrl_sock_path=args.ctrl_sock,
        db_sock_path=args.db_sock,
        hmi_sock_path=args.hmi_sock,
        host=args.host,
        port=args.port,
        threads=max(2, min(16, args.threads)),
        esp_stale_ms=base.esp_stale_ms,
        ctrl_timeout_sec=base.ctrl_timeout_sec,
        max_sql_rows=base.max_sql_rows,
        max_content_bytes=base.max_content_bytes,
        ipc_mode=ipc_mode,
        auto_seed_demo_db=base.auto_seed_demo_db,
        auth_secret=base.auth_secret,
        token_ttl_sec=base.token_ttl_sec,
        users_store_path=args.users_store,
    )

    app = create_app(cfg)
    resolved_mode = cfg.resolve_ipc_mode()
    server = create_server(
        app,
        host=cfg.host,
        port=cfg.port,
        threads=cfg.threads,
        channel_timeout=30,
        cleanup_interval=10,
        ident="CE224-WebAPI-MVC",
    )

    stop_ev = threading.Event()

    def _watchdog_loop() -> None:
        while not stop_ev.wait(10.0):
            sd_notify("WATCHDOG=1")

    def _handle_sig(_signum: int, _frame: object) -> None:
        stop_ev.set()
        sd_notify("STOPPING=1")
        server.close()

    signal.signal(signal.SIGINT, _handle_sig)
    if hasattr(signal, "SIGTERM"):
        signal.signal(signal.SIGTERM, _handle_sig)

    threading.Thread(target=_watchdog_loop, daemon=True).start()

    print(
        f"[CE224-MVC-API] Listening on http://{cfg.host}:{cfg.port} "
        f"(ipc_mode={resolved_mode}, threads={cfg.threads}, db={cfg.db_path})",
        flush=True,
    )
    print(
        "[CE224-MVC-API] Tài khoản mặc định Postman: "
        "ADMIN = admin / Admin@123  |  USER = operator / User@123",
        flush=True,
    )
    sd_notify("READY=1")
    try:
        server.run()
    finally:
        stop_ev.set()
        sd_notify("STOPPING=1")
    return 0


if __name__ == "__main__":
    sys.exit(main())
