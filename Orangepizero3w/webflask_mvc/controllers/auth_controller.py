"""
================================================================================
FILE:        webflask_mvc/controllers/auth_controller.py
MODULE:      Controller Xác thực Người dùng (Đăng ký, Đăng nhập, Đăng xuất, Hồ sơ)
VAI TRÒ:     Đáp ứng đầy đủ nhóm API Đăng ký / Đăng nhập / Quản lý mật khẩu cá
             nhân theo yêu cầu Chủ đề 2, áp dụng Rate Limiter chống tấn công dò
             mật khẩu (brute-force) trên `/api/auth/login` và `/api/auth/register`.

DANH SÁCH ENDPOINT (5 API):
  1. `POST /api/auth/register`    -> Tự đăng ký tài khoản mới (luôn gán vai trò `USER`)
  2. `POST /api/auth/login`       -> Đăng nhập kiểm chứng PBKDF2, cấp Bearer Token
  3. `POST /api/auth/logout`      -> Thu hồi Bearer Token hiện tại (`@require_auth`)
  4. `GET  /api/auth/me`          -> Xem thông tin tài khoản đang đăng nhập (`@require_auth`)
  5. `PUT  /api/auth/me/password` -> Đổi mật khẩu cá nhân sau khi xác minh mật khẩu cũ
================================================================================
"""

from __future__ import annotations

from flask import Blueprint, Response, g

from controllers.base_controller import BaseController
from middlewares.auth_middleware import AuthMiddleware
from middlewares.security import SlidingWindowRateLimiter
from models.user_model import AuthError, TokenService, UserRepository, UserRole
from views.json_view import JsonApiView


class AuthController(BaseController):
    """Controller xử lý vòng đời xác thực phiên làm việc của người dùng."""

    def __init__(
        self,
        user_repo: UserRepository,
        token_service: TokenService,
        auth_middleware: AuthMiddleware,
        auth_limiter: SlidingWindowRateLimiter,
        json_view: JsonApiView,
    ):
        super().__init__(json_view)
        self._user_repo = user_repo
        self._token_service = token_service
        self._auth = auth_middleware
        self._auth_limiter = auth_limiter

    def build_blueprint(self) -> Blueprint:
        bp = Blueprint("auth_controller", __name__, url_prefix="/api/auth")

        @bp.post("/register")
        def api_register() -> tuple[Response, int]:
            """
            `POST /api/auth/register` — Đăng ký tài khoản mới (vai trò cố định `USER`).

            Chống leo thang đặc quyền (Privilege Escalation): dù client cố gửi
            `"role": "ADMIN"` trong body, endpoint tự đăng ký LUÔN ép `role=USER`.
            """
            if not self._auth_limiter.allow(self._client_ip()):
                return self._view.error("RATE_LIMITED", "Thao tác đăng ký quá nhanh, vui lòng thử lại sau.", 429)

            body, err_resp = self._parse_json_body()
            if err_resp is not None or body is None:
                return err_resp  # type: ignore[return-value]

            try:
                user = self._user_repo.create_user(
                    username=body.get("username"),
                    password=body.get("password"),
                    full_name=body.get("full_name", body.get("username", "")),
                    role=UserRole.USER.value,  # Chống leo thang đặc quyền: tự đăng ký luôn là USER
                    email=body.get("email", ""),
                    is_active=True,
                )
            except AuthError as exc:
                return self._view.error(exc.code, exc.message, exc.status_code)

            return self._view.created(
                {"user": user.to_dict()},
                message="Đăng ký tài khoản thành công. Hãy gọi POST /api/auth/login để lấy Token.",
            )

        @bp.post("/login")
        def api_login() -> tuple[Response, int]:
            """`POST /api/auth/login` — Kiểm chứng mật khẩu PBKDF2 và cấp Bearer Token HMAC-SHA256."""
            if not self._auth_limiter.allow(self._client_ip()):
                return self._view.error("RATE_LIMITED", "Quá nhiều lần đăng nhập liên tiếp, vui lòng chờ.", 429)

            body, err_resp = self._parse_json_body()
            if err_resp is not None or body is None:
                return err_resp  # type: ignore[return-value]

            try:
                user = self._user_repo.authenticate(body.get("username"), body.get("password"))
            except AuthError as exc:
                return self._view.error(exc.code, exc.message, exc.status_code)

            token_info = self._token_service.issue_token(user)
            return self._view.ok(
                {
                    **token_info,
                    "user": user.to_dict(),
                },
                message="Đăng nhập thành công.",
            )

        @bp.post("/logout")
        @self._auth.require_auth()
        def api_logout() -> tuple[Response, int]:
            """`POST /api/auth/logout` — Đưa `jti` của Token vào danh sách thu hồi tức thì."""
            self._token_service.revoke_token(g.token_payload)
            return self._view.ok(
                {"username": g.current_user.username, "revoked": True},
                message="Đã đăng xuất và thu hồi Token hiện tại.",
            )

        @bp.get("/me")
        @self._auth.require_auth()
        def api_me() -> tuple[Response, int]:
            """`GET /api/auth/me` — Trả thông tin hồ sơ & quyền hạn của tài khoản đang đăng nhập."""
            user = g.current_user
            return self._view.ok(
                {
                    "user": user.to_dict(),
                    "permissions": (
                        ["READ_TELEMETRY", "CONTROL_PUMP", "CONTROL_HMI", "READ_DB", "EXPORT_CSV", "SQL_EXPLORER", "MANAGE_USERS"]
                        if user.role == UserRole.ADMIN
                        else ["READ_TELEMETRY", "CONTROL_PUMP", "CONTROL_HMI", "READ_DB", "EXPORT_CSV"]
                    ),
                }
            )

        @bp.put("/me/password")
        @self._auth.require_auth()
        def api_change_password() -> tuple[Response, int]:
            """`PUT /api/auth/me/password` — Đổi mật khẩu của chính tài khoản đang đăng nhập."""
            body, err_resp = self._parse_json_body()
            if err_resp is not None or body is None:
                return err_resp  # type: ignore[return-value]

            try:
                updated = self._user_repo.change_own_password(
                    g.current_user.username,
                    body.get("old_password"),
                    body.get("new_password"),
                )
            except AuthError as exc:
                return self._view.error(exc.code, exc.message, exc.status_code)

            return self._view.ok(
                {"user": updated.to_dict()},
                message="Đổi mật khẩu thành công.",
            )

        return bp
