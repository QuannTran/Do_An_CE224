"""
================================================================================
FILE:        webflask_mvc/controllers/control_controller.py
MODULE:      Controller Điều khiển Bơm & Chế độ An toàn Trực tiếp (Control Plane)
VAI TRÒ:     Bảo toàn 100% logic & bất biến an toàn của `web_flask/app.py` khi
             giao tiếp trực tiếp tới `ce224_tcp_server` (hoặc `SimulatedIpcGateway`
             trên Windows), đồng thời bổ sung xác thực RBAC (`USER`/`ADMIN`) và
             các động từ REST chuẩn (`GET`, `POST`, `PUT`, `DELETE`):
               1. `GET    /api/control/state`          -> Đọc trạng thái bơm & chế độ hiện hành
               2. `POST|PUT /api/control/mode`         -> Chuyển chế độ `AUTO` (1) / `MANUAL` (0)
               3. `POST|PUT /api/control/motor`        -> Bật/Tắt bơm thủ công (LUÔN ép `auto_mode=0`)
               4. `POST   /api/control/emergency-stop` -> Dừng khẩn cấp tức thì (KHÔNG rate-limit!)
               5. `DELETE /api/control/override`       -> Hủy điều khiển thủ công: tắt bơm & trả về `AUTO`
================================================================================
"""

from __future__ import annotations

from flask import Blueprint, Response, g

from controllers.base_controller import BaseController
from middlewares.auth_middleware import AuthMiddleware
from middlewares.security import SlidingWindowRateLimiter
from models.ipc_gateway import BaseIpcGateway
from views.json_view import JsonApiView


class ControlController(BaseController):
    """Controller điều khiển máy bơm và chế độ tưới (yêu cầu đăng nhập `USER` hoặc `ADMIN`)."""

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
        bp = Blueprint("control_controller", __name__, url_prefix="/api/control")

        @bp.get("/state")
        @self._auth.require_auth()
        def api_control_state() -> tuple[Response, int]:
            """`GET /api/control/state` — Xem trạng thái điều khiển bơm & chế độ hiện hành."""
            live = self._ipc.read_live_state()
            return self._view.ok(
                {
                    "auto_mode": live["auto_mode"],
                    "mode": "AUTO" if live["auto_mode"] else "MANUAL",
                    "motor_state": live["motor_state"],
                    "esp_connected": live["esp_connected"],
                    "ipc_mode": self._ipc.mode_name,
                    "timestamp": live["timestamp"],
                }
            )

        @bp.route("/mode", methods=["POST", "PUT"])
        @self._auth.require_auth()
        def api_control_mode() -> tuple[Response, int]:
            """
            `POST/PUT /api/control/mode` — Chuyển chế độ tưới `AUTO` (1) / `MANUAL` (0).

            Chấp nhận `{"auto_mode": 0|1|bool}` HOẶC `{"mode": "AUTO"|"MANUAL"}`.
            """
            if not self._ctrl_limiter.allow(self._client_ip()):
                return self._view.error(
                    "RATE_LIMITED", "Gửi lệnh quá nhanh, vui lòng thử lại sau giây lát.", 429
                )

            body, err_resp = self._parse_json_body()
            if err_resp is not None or body is None:
                return err_resp  # type: ignore[return-value]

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

            if auto_mode is None:
                return self._view.error(
                    "VALIDATION_ERROR",
                    "Thiếu hoặc sai trường auto_mode (0/1) hoặc mode ('AUTO'/'MANUAL').",
                    422,
                )

            ok, resp, latency_ms = self._ipc.send_ctrl_cmd(
                {"cmd": "SET_MODE", "auto_mode": auto_mode, "source": "WEB"}
            )
            if not ok or not isinstance(resp, dict):
                return self._view.error(
                    "IPC_UNAVAILABLE",
                    "Không thể kết nối tới ce224-tcp (/run/ce224/ctrl.sock).",
                    503,
                    details={"latency_ms": latency_ms},
                )

            return self._view.ok(
                {
                    "cmd": "SET_MODE",
                    "auto_mode": int(resp.get("auto_mode", auto_mode)),
                    "motor_state": int(resp.get("motor_state", 0)),
                    "esp_connected": bool(resp.get("esp_connected", False)),
                    "latency_ms": latency_ms,
                    "actor": g.current_user.username,
                    "ipc_mode": self._ipc.mode_name,
                }
            )

        @bp.route("/motor", methods=["POST", "PUT"])
        @self._auth.require_auth()
        def api_control_motor() -> tuple[Response, int]:
            """
            `POST/PUT /api/control/motor` — Bật (`1`) hoặc Tắt (`0`) máy bơm thủ công.

            **Bất biến an toàn (Safety Invariant)**: Mọi lệnh bật/tắt bơm thủ công
            LUÔN gửi kèm `"auto_mode": 0` (khớp `hmi_lvgl` và `tcp/server_tcp.c`) để
            ngăn vòng lặp AUTO tự động bật/tắt ngược lại thao tác của người vận hành.
            """
            if not self._ctrl_limiter.allow(self._client_ip()):
                return self._view.error(
                    "RATE_LIMITED", "Gửi lệnh quá nhanh, vui lòng thử lại sau giây lát.", 429
                )

            body, err_resp = self._parse_json_body()
            if err_resp is not None or body is None:
                return err_resp  # type: ignore[return-value]

            raw_val = body.get("motor_state")
            motor_state: int | None = None
            if isinstance(raw_val, bool):
                motor_state = 1 if raw_val else 0
            elif isinstance(raw_val, int) and raw_val in (0, 1):
                motor_state = raw_val

            if motor_state is None:
                return self._view.error(
                    "VALIDATION_ERROR",
                    "Trường motor_state phải là 0 (Tắt) hoặc 1 (Bật).",
                    422,
                )

            ok, resp, latency_ms = self._ipc.send_ctrl_cmd(
                {"cmd": "SET_MOTOR", "motor_state": motor_state, "auto_mode": 0, "source": "WEB"}
            )
            if not ok or not isinstance(resp, dict):
                return self._view.error(
                    "IPC_UNAVAILABLE",
                    "Không thể gửi lệnh điều khiển bơm tới ce224-tcp.",
                    503,
                    details={"latency_ms": latency_ms},
                )

            return self._view.ok(
                {
                    "cmd": "SET_MOTOR",
                    "auto_mode": int(resp.get("auto_mode", 0)),
                    "motor_state": int(resp.get("motor_state", motor_state)),
                    "esp_connected": bool(resp.get("esp_connected", False)),
                    "latency_ms": latency_ms,
                    "actor": g.current_user.username,
                    "ipc_mode": self._ipc.mode_name,
                }
            )

        @bp.post("/emergency-stop")
        @self._auth.require_auth()
        def api_emergency_stop() -> tuple[Response, int]:
            """
            `POST /api/control/emergency-stop` — Dừng khẩn cấp tức thì (E-STOP).

            Thiết kế an toàn: cố ý KHÔNG áp dụng Rate Limiter và không đòi trường
            payload bắt buộc để người vận hành ngắt bơm lập tức trong mọi tình huống.
            """
            ok, resp, latency_ms = self._ipc.send_ctrl_cmd(
                {"cmd": "SET_MOTOR", "motor_state": 0, "auto_mode": 0, "source": "WEB_ESTOP"}
            )
            if not ok or not isinstance(resp, dict):
                return self._view.error(
                    "IPC_UNAVAILABLE",
                    "Không nhận được ACK dừng khẩn cấp từ ce224-tcp!",
                    503,
                    details={"latency_ms": latency_ms},
                )
            return self._view.ok(
                {
                    "cmd": "EMERGENCY_STOP",
                    "auto_mode": 0,
                    "motor_state": 0,
                    "esp_connected": bool(resp.get("esp_connected", False)),
                    "latency_ms": latency_ms,
                    "actor": g.current_user.username,
                    "ipc_mode": self._ipc.mode_name,
                }
            )

        @bp.delete("/override")
        @self._auth.require_auth()
        def api_clear_manual_override() -> tuple[Response, int]:
            """
            `DELETE /api/control/override` — Hủy trạng thái điều khiển thủ công:
            ngắt bơm an toàn (`motor_state=0`) và trả hệ thống về chế độ tự động (`AUTO=1`).
            """
            ok1, _r1, ms1 = self._ipc.send_ctrl_cmd(
                {"cmd": "SET_MOTOR", "motor_state": 0, "auto_mode": 0, "source": "WEB"}
            )
            if not ok1:
                return self._view.error(
                    "IPC_UNAVAILABLE",
                    "Không thể ngắt bơm trước khi khôi phục chế độ AUTO.",
                    503,
                    details={"latency_ms": ms1},
                )
            ok2, resp2, ms2 = self._ipc.send_ctrl_cmd(
                {"cmd": "SET_MODE", "auto_mode": 1, "source": "WEB"}
            )
            if not ok2 or not isinstance(resp2, dict):
                return self._view.error(
                    "IPC_UNAVAILABLE",
                    "Đã tắt bơm nhưng không thể chuyển về chế độ AUTO.",
                    503,
                    details={"latency_ms": round(ms1 + ms2, 2)},
                )
            return self._view.ok(
                {
                    "cmd": "CLEAR_OVERRIDE",
                    "auto_mode": int(resp2.get("auto_mode", 1)),
                    "motor_state": int(resp2.get("motor_state", 0)),
                    "esp_connected": bool(resp2.get("esp_connected", False)),
                    "latency_ms": round(ms1 + ms2, 2),
                    "actor": g.current_user.username,
                },
                message="Đã hủy ghi đè thủ công và đưa hệ thống về chế độ AUTO.",
            )

        return bp
