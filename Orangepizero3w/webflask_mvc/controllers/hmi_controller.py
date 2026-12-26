"""
================================================================================
FILE:        webflask_mvc/controllers/hmi_controller.py
MODULE:      Controller Tương tác Màn hình LCD Vật lý & Tệp `chart.bin` (HMI Plane)
VAI TRÒ:     Điều phối 3 endpoint tương tác với màn hình ILI9341 LVGL (`ce224_hmi`)
             và khối biểu đồ nhị phân 600 byte của `Database_manager.py`:
               1. `POST /api/hmi/button`     -> Bơm phím ảo `UP`/`DOWN`/`OK`/`ESC`
               2. `POST /api/hmi/chart-sync` -> Gửi `CHART_REQ` tái tạo `/run/ce224/chart.bin`
               3. `GET  /api/hmi/chart-bin`  -> Giải mã `chart.bin` (kiểm tra CRC32) trả JSON
================================================================================
"""

from __future__ import annotations

from flask import Blueprint, Response

from controllers.base_controller import BaseController
from middlewares.auth_middleware import AuthMiddleware
from middlewares.security import SlidingWindowRateLimiter
from models.ipc_gateway import BaseIpcGateway
from views.json_view import JsonApiView


class HmiController(BaseController):
    """Controller điều khiển từ xa màn hình LCD vật lý (yêu cầu đăng nhập `USER`/`ADMIN`)."""

    def __init__(
        self,
        ipc_gateway: BaseIpcGateway,
        auth_middleware: AuthMiddleware,
        ctrl_limiter: SlidingWindowRateLimiter,
        json_view: JsonApiView,
    ):
        super().__init__(json_view)
        self._ipc = ipc_gateway
        self._auth = auth_middleware
        self._ctrl_limiter = ctrl_limiter

    def build_blueprint(self) -> Blueprint:
        bp = Blueprint("hmi_controller", __name__, url_prefix="/api/hmi")

        @bp.post("/button")
        @self._auth.require_auth()
        def api_hmi_button() -> tuple[Response, int]:
            """`POST /api/hmi/button` — Bơm sự kiện nhấn 1 trong 4 phím `UP`/`DOWN`/`OK`/`ESC`."""
            if not self._ctrl_limiter.allow(self._client_ip()):
                return self._view.error("RATE_LIMITED", "Thao tác nút quá nhanh.", 429)

            body, err_resp = self._parse_json_body()
            if err_resp is not None or body is None:
                return err_resp  # type: ignore[return-value]

            btn = body.get("button")
            if not isinstance(btn, str) or btn.strip().upper() not in ("UP", "DOWN", "OK", "ESC"):
                return self._view.error("VALIDATION_ERROR", "button phải là UP, DOWN, OK hoặc ESC.", 422)

            ok, detail = self._ipc.send_hmi_button(btn)
            if not ok:
                return self._view.error(
                    "HMI_UNAVAILABLE", "Không thể gửi phím tới màn hình LCD (ce224-hmi).", 503
                )
            return self._view.ok({"sent": detail, "ipc_mode": self._ipc.mode_name})

        @bp.post("/chart-sync")
        @self._auth.require_auth()
        def api_hmi_chart_sync() -> tuple[Response, int]:
            """`POST /api/hmi/chart-sync` — Kích hoạt `Database_manager.py` dựng lại `chart.bin`."""
            body, err_resp = self._parse_json_body()
            if err_resp is not None or body is None:
                return err_resp  # type: ignore[return-value]

            metric = str(body.get("metric", "soil_humidity"))
            range_mode = str(body.get("range_mode", "DAYS")).upper()
            value = str(body.get("value", "1"))
            if metric not in ("temperature", "air_humidity", "soil_humidity"):
                return self._view.error("VALIDATION_ERROR", "metric không hợp lệ để đồng bộ lên LCD.", 422)
            if range_mode not in ("TIME", "DAYS"):
                return self._view.error("VALIDATION_ERROR", "range_mode phải là TIME hoặc DAYS.", 422)

            ok, resp, latency_ms = self._ipc.send_db_chart_sync(metric, range_mode, value)
            if not ok or not isinstance(resp, dict):
                return self._view.error(
                    "DB_IPC_UNAVAILABLE", "Không thể đồng bộ biểu đồ sang ce224-db.", 503
                )
            return self._view.ok({"chart": resp, "latency_ms": latency_ms})

        @bp.get("/chart-bin")
        @self._auth.require_auth()
        def api_hmi_chart_bin() -> tuple[Response, int]:
            """`GET /api/hmi/chart-bin` — Đọc và giải mã trực tiếp tệp nhị phân 600B `/run/ce224/chart.bin`."""
            try:
                blob = self._ipc.read_chart_blob()
                return self._view.ok(blob)
            except FileNotFoundError:
                return self._view.error(
                    "CHART_BIN_UNAVAILABLE",
                    "Chưa tìm thấy tệp /run/ce224/chart.bin. Hãy gọi POST /api/hmi/chart-sync trước.",
                    503,
                )
            except ValueError as exc:
                return self._view.error("CHART_BIN_CORRUPT", str(exc), 422)

        return bp
