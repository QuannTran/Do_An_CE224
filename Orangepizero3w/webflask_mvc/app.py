"""
================================================================================
FILE:        webflask_mvc/app.py
MODULE:      Application Factory — Lắp ráp Kiến trúc Web API MVC (OOP Python)
VAI TRÒ:     Điểm lắp ráp trung tâm theo mẫu **Application Factory** kết hợp
             **Dependency Injection**: kết nối tách bạch 3 tầng MVC:
               - [M] Models     : `SensorDatabaseRepository`, `UserRepository`,
                                  `TokenService`, `BaseIpcGateway` (Unix/Mock).
               - [V] Views      : `JsonApiView` (`jsonify`), `CsvApiView`,
                                  `ChartSvgView` (ảnh SVG biểu đồ).
               - [C] Controllers: 6 Blueprint Controller độc lập (`System`, `Auth`,
                                  `User`, `Control`, `Hmi`, `Database`).
               - [Middleware]   : `SameOriginCsrfGuard`, `SecurityHeadersMiddleware`,
                                  `SlidingWindowRateLimiter`, `AuthMiddleware` (RBAC).

LỢI ÍCH CHO KIẾN TRÚC & KIỂM THỬ:
  - Không dùng biến toàn cục dính cứng: mỗi lời gọi `create_app(cfg)` dựng một
    thể hiện Flask hoàn chỉnh, cô lập cho cả production (`run_server.py`) lẫn
    bộ kiểm thử tự động (`tests/test_webflask_mvc.py`).
  - Bật `app.json.ensure_ascii = False` và `app.json.sort_keys = False` để chuỗi
    tiếng Việt có dấu hiển thị trực tiếp, rõ đẹp ngay trên màn hình Postman.
================================================================================
"""

from __future__ import annotations

from pathlib import Path
import sys

# Đảm bảo import nội bộ hoạt động ổn định dù chạy từ bất kỳ thư mục làm việc nào
_THIS_DIR = str(Path(__file__).resolve().parent)
if _THIS_DIR not in sys.path:
    sys.path.insert(0, _THIS_DIR)

from flask import Flask, Response

from config import MvcConfig
from controllers.auth_controller import AuthController
from controllers.control_controller import ControlController
from controllers.database_controller import DatabaseController
from controllers.hmi_controller import HmiController
from controllers.system_controller import SystemController
from controllers.user_controller import UserController
from middlewares.auth_middleware import AuthMiddleware
from middlewares.security import (
    SameOriginCsrfGuard,
    SecurityHeadersMiddleware,
    SlidingWindowRateLimiter,
)
from models.demo_seeder import DemoDatabaseSeeder
from models.ipc_gateway import BaseIpcGateway, IpcGatewayFactory
from models.sensor_model import SensorDatabaseRepository
from models.user_model import TokenService, UserRepository
from views.chart_image_view import ChartSvgView
from views.csv_view import CsvApiView
from views.json_view import JsonApiView


def create_app(
    cfg: MvcConfig | None = None,
    *,
    sensor_repo: SensorDatabaseRepository | None = None,
    user_repo: UserRepository | None = None,
    ipc_gateway: BaseIpcGateway | None = None,
    hash_iterations: int | None = None,
) -> Flask:
    """
    Khởi tạo ứng dụng Flask RESTful API theo kiến trúc MVC thuần JSON/CSV/SVG.

    Args:
        cfg (MvcConfig | None): Cấu hình bất biến; mặc định gọi `MvcConfig.from_env()`.
        sensor_repo: Tùy chọn tiêm `SensorDatabaseRepository` (Dependency Injection).
        user_repo: Tùy chọn tiêm `UserRepository` (Dependency Injection).
        ipc_gateway: Tùy chọn tiêm `BaseIpcGateway` (Unix thật hoặc Mock mô phỏng).
        hash_iterations: Cho phép giảm vòng PBKDF2 khi chạy unit test tăng tốc.

    Returns:
        Flask: Ứng dụng WSGI hoàn chỉnh với 6 Blueprint Controller và đầy đủ bảo mật.
    """
    config = cfg or MvcConfig.from_env()
    resolved_ipc_mode = config.resolve_ipc_mode()

    # Nếu đang ở chế độ mô phỏng (vd: chạy Postman trên Windows) và chưa có tệp DB -> tự tạo DB mẫu 2 bảng
    if resolved_ipc_mode == "mock" and config.auto_seed_demo_db:
        DemoDatabaseSeeder.ensure_demo_db(config.db_path)

    # ------------------------------------------------------------------
    # 1. KHỞI TẠO TẦNG MODEL (Dữ liệu, Xác thực, IPC Gateway)
    # ------------------------------------------------------------------
    s_repo = sensor_repo or SensorDatabaseRepository(
        config.db_path, max_sql_rows=config.max_sql_rows
    )
    u_repo = user_repo or UserRepository(
        store_path=config.users_store_path, hash_iterations=hash_iterations
    )
    token_service = TokenService(secret=config.auth_secret, ttl_sec=config.token_ttl_sec)
    gateway = ipc_gateway or IpcGatewayFactory.create(config, sensor_repo=s_repo)

    # ------------------------------------------------------------------
    # 2. KHỞI TẠO TẦNG VIEW (JSON View, CSV View, SVG Chart Image View)
    # ------------------------------------------------------------------
    json_view = JsonApiView()
    csv_view = CsvApiView()
    chart_svg_view = ChartSvgView()

    # ------------------------------------------------------------------
    # 3. KHỞI TẠO TẦNG MIDDLEWARE (Rate Limiter, Auth RBAC)
    # ------------------------------------------------------------------
    auth_middleware = AuthMiddleware(u_repo, token_service, json_view)
    auth_limiter = SlidingWindowRateLimiter(max_hits=20, window_sec=10.0)
    ctrl_limiter = SlidingWindowRateLimiter(max_hits=40, window_sec=10.0)
    sql_limiter = SlidingWindowRateLimiter(max_hits=25, window_sec=10.0)

    # ------------------------------------------------------------------
    # 4. KHỞI TẠO ĐỐI TƯỢNG FLASK & CẤU HÌNH JSON TIẾNG VIỆT UTF-8
    # ------------------------------------------------------------------
    app = Flask(__name__)
    app.config["MAX_CONTENT_LENGTH"] = config.max_content_bytes
    app.config["CE224_MVC_CONFIG"] = config
    app.json.sort_keys = False       # Giữ nguyên thứ tự khóa JSON dễ đọc trên Postman
    app.json.ensure_ascii = False    # Xuất thẳng tiếng Việt có dấu UTF-8 thay vì \uXXXX

    # Lưu tham chiếu các thành phần MVC vào app.extensions để tiện kiểm thử & chẩn đoán
    app.extensions["ce224_mvc"] = {
        "config": config,
        "sensor_repo": s_repo,
        "user_repo": u_repo,
        "token_service": token_service,
        "ipc_gateway": gateway,
    }

    # Đăng ký bảo vệ HTTP toàn cục (CSRF Same-Origin + OWASP Security Headers)
    SameOriginCsrfGuard.register(app, json_view)
    SecurityHeadersMiddleware.register(app)

    # ------------------------------------------------------------------
    # 5. BỘ XỬ LÝ LỖI HTTP TOÀN CỤC (CHUẨN HÓA JSON ENVELOPE)
    # ------------------------------------------------------------------
    @app.errorhandler(404)
    def _handle_404(_err: Exception) -> tuple[Response, int]:
        return json_view.error("NOT_FOUND", "Không tìm thấy endpoint API.", 404)

    @app.errorhandler(405)
    def _handle_405(_err: Exception) -> tuple[Response, int]:
        return json_view.error("METHOD_NOT_ALLOWED", "Phương thức HTTP không được hỗ trợ.", 405)

    @app.errorhandler(413)
    def _handle_413(_err: Exception) -> tuple[Response, int]:
        return json_view.error("PAYLOAD_TOO_LARGE", "Kích thước yêu cầu vượt giới hạn 64 KB.", 413)

    @app.errorhandler(500)
    def _handle_500(_err: Exception) -> tuple[Response, int]:
        return json_view.error("INTERNAL_ERROR", "Lỗi nội bộ máy chủ REST API MVC.", 500)

    # ------------------------------------------------------------------
    # 6. ĐĂNG KÝ TẦNG CONTROLLER (6 FLASK BLUEPRINT ĐỘC LẬP)
    # ------------------------------------------------------------------
    controllers = [
        SystemController(gateway, s_repo, u_repo, json_view),
        AuthController(u_repo, token_service, auth_middleware, auth_limiter, json_view),
        UserController(u_repo, auth_middleware, json_view),
        ControlController(gateway, auth_middleware, ctrl_limiter, json_view),
        HmiController(gateway, auth_middleware, ctrl_limiter, json_view),
        DatabaseController(
            s_repo, gateway, auth_middleware, sql_limiter, json_view, csv_view, chart_svg_view
        ),
    ]
    for controller in controllers:
        app.register_blueprint(controller.build_blueprint())

    return app
