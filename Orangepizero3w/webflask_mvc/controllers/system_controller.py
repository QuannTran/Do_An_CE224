"""
================================================================================
FILE:        webflask_mvc/controllers/system_controller.py
MODULE:      Controller Giám sát Hệ thống, API Catalog & Telemetry Thời gian thực
VAI TRÒ:     Phục vụ 3 endpoint công khai (`GUEST` / `USER` / `ADMIN` đều gọi được):
               1. `GET /`           : Danh mục API (JSON View thay thế HTML cũ).
               2. `GET /api/health` : Kiểm tra sống IPC (`ctrl.sock`), SQLite WAL RO,
                                      `live_state.json` và tầng Auth.
               3. `GET /api/live`   : Trả số liệu cảm biến tức thời ~2s (nhiệt độ,
                                      độ ẩm không khí, độ ẩm đất, trạng thái bơm).
================================================================================
"""

from __future__ import annotations

import socket
from flask import Blueprint, Response

from controllers.base_controller import BaseController
from models.ipc_gateway import BaseIpcGateway
from models.sensor_model import SensorDatabaseRepository
from models.user_model import UserRepository
from views.json_view import JsonApiView


APP_VERSION = "2.2.0-mvc"


class SystemController(BaseController):
    """Controller điều phối các API trạng thái tổng thể và telemetry thời gian thực."""

    def __init__(
        self,
        ipc_gateway: BaseIpcGateway,
        sensor_repo: SensorDatabaseRepository,
        user_repo: UserRepository,
        json_view: JsonApiView,
    ):
        super().__init__(json_view)
        self._ipc = ipc_gateway
        self._sensor_repo = sensor_repo
        self._user_repo = user_repo

    def build_blueprint(self) -> Blueprint:
        bp = Blueprint("system_controller", __name__)

        @bp.get("/")
        def index() -> tuple[Response, int]:
            """
            `GET /` — Trang chủ Web API MVC trả danh mục endpoint dạng JSON (`jsonify`).
            Không phục vụ giao diện HTML để tách biệt hoàn toàn với `web_flask/` cũ.
            """
            return self._view.ok(
                {
                    "service": "CE224 Smart Irrigation RESTful API (OOP + MVC)",
                    "version": APP_VERSION,
                    "architecture": "Web API MVC (Models + JSON/CSV/SVG Views + Blueprint Controllers)",
                    "hostname": socket.gethostname(),
                    "ipc_mode": self._ipc.mode_name,
                    "roles": ["ADMIN", "USER", "GUEST"],
                    "endpoints": [
                        {"method": "GET", "path": "/", "role": "GUEST", "desc": "Danh mục REST API"},
                        {"method": "GET", "path": "/api/health", "role": "GUEST", "desc": "Kiểm tra sức khỏe dịch vụ"},
                        {"method": "GET", "path": "/api/live", "role": "GUEST", "desc": "Telemetry 2s (nhiệt độ, ẩm KK, ẩm đất)"},
                        {"method": "POST", "path": "/api/auth/register", "role": "GUEST", "desc": "Đăng ký tài khoản mới (USER)"},
                        {"method": "POST", "path": "/api/auth/login", "role": "GUEST", "desc": "Đăng nhập nhận Bearer Token"},
                        {"method": "POST", "path": "/api/auth/logout", "role": "USER/ADMIN", "desc": "Đăng xuất & thu hồi Token"},
                        {"method": "GET", "path": "/api/auth/me", "role": "USER/ADMIN", "desc": "Xem hồ sơ cá nhân"},
                        {"method": "PUT", "path": "/api/auth/me/password", "role": "USER/ADMIN", "desc": "Đổi mật khẩu cá nhân"},
                        {"method": "GET", "path": "/api/users", "role": "ADMIN", "desc": "Danh sách tài khoản"},
                        {"method": "GET", "path": "/api/users/<username>", "role": "ADMIN", "desc": "Chi tiết tài khoản"},
                        {"method": "POST", "path": "/api/users", "role": "ADMIN", "desc": "Tạo tài khoản mới"},
                        {"method": "PUT", "path": "/api/users/<username>", "role": "ADMIN", "desc": "Cập nhật tài khoản/quyền"},
                        {"method": "DELETE", "path": "/api/users/<username>", "role": "ADMIN", "desc": "Xóa tài khoản"},
                        {"method": "GET", "path": "/api/control/state", "role": "USER/ADMIN", "desc": "Trạng thái bơm & chế độ"},
                        {"method": "POST/PUT", "path": "/api/control/mode", "role": "USER/ADMIN", "desc": "Đổi chế độ AUTO/MANUAL"},
                        {"method": "POST/PUT", "path": "/api/control/motor", "role": "USER/ADMIN", "desc": "Bật/Tắt bơm thủ công"},
                        {"method": "POST", "path": "/api/control/emergency-stop", "role": "USER/ADMIN", "desc": "Dừng khẩn cấp (không rate-limit)"},
                        {"method": "DELETE", "path": "/api/control/override", "role": "USER/ADMIN", "desc": "Hủy ghi đè thủ công về AUTO"},
                        {"method": "POST", "path": "/api/hmi/button", "role": "USER/ADMIN", "desc": "Bơm phím ảo 4 nút LCD"},
                        {"method": "POST", "path": "/api/hmi/chart-sync", "role": "USER/ADMIN", "desc": "Đồng bộ biểu đồ sang LCD"},
                        {"method": "GET", "path": "/api/hmi/chart-bin", "role": "USER/ADMIN", "desc": "Giải mã chart.bin 600B + CRC32"},
                        {"method": "GET", "path": "/api/charts", "role": "GUEST", "desc": "Dữ liệu chuỗi thời gian JSON"},
                        {"method": "GET", "path": "/api/charts/image", "role": "GUEST", "desc": "Biểu đồ dạng ảnh SVG (SQLite/chart.bin)"},
                        {"method": "GET", "path": "/api/db/overview", "role": "USER/ADMIN", "desc": "Tổng quan SQLite WAL 2 bảng"},
                        {"method": "GET", "path": "/api/db/readings", "role": "GUEST", "desc": "Phân trang bảng sensor_readings"},
                        {"method": "GET", "path": "/api/db/watering-log", "role": "USER/ADMIN", "desc": "Phân trang bảng watering_log"},
                        {"method": "GET", "path": "/api/db/export", "role": "USER/ADMIN", "desc": "Xuất CSV an toàn chống Formula Injection"},
                        {"method": "POST", "path": "/api/db/query", "role": "ADMIN", "desc": "SQL Explorer chỉ đọc 5 lớp bảo vệ"},
                    ],
                }
            )

        @bp.get("/api/health")
        def api_health() -> tuple[Response, int]:
            """`GET /api/health` — Kiểm tra đồng thời IPC `ctrl.sock`, SQLite RO, live telemetry & Auth."""
            ctrl_ok, ctrl_ms = self._ipc.ping_ctrl()
            db_ok = self._sensor_repo.health_check()
            auth_ok = self._user_repo.health_check()
            live = self._ipc.read_live_state()
            return self._view.ok(
                {
                    "version": APP_VERSION,
                    "hostname": socket.gethostname(),
                    "ipc_mode": self._ipc.mode_name,
                    "tcp_ctrl_ok": ctrl_ok,
                    "tcp_ctrl_latency_ms": ctrl_ms,
                    "db_ok": db_ok,
                    "auth_ok": auth_ok,
                    "live_state_ok": live["available"],
                    "esp_connected": live["esp_connected"],
                }
            )

        @bp.get("/api/live")
        def api_live() -> tuple[Response, int]:
            """`GET /api/live` — Số liệu cảm biến thực tế (~2s) kèm phát hiện `stale > 15s`."""
            live = self._ipc.read_live_state()
            return self._view.ok(live)

        return bp
