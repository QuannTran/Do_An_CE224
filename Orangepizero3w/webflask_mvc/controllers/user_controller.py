"""
================================================================================
FILE:        webflask_mvc/controllers/user_controller.py
MODULE:      Controller Quản trị Tài khoản & Phân quyền (Full REST CRUD - ADMIN)
VAI TRÒ:     Cung cấp đầy đủ 4 phương thức RESTful (`GET`, `POST`, `PUT`, `DELETE`)
             dành riêng cho vai trò Quản trị viên (`ADMIN`) để quản lý người dùng
             trên Postman mà KHÔNG ảnh hưởng tệp `sensor_data.db`.

DANH SÁCH ENDPOINT (5 API - YÊU CẦU QUYỀN ADMIN):
  1. `GET    /api/users`            -> Liệt kê danh sách tài khoản (hỗ trợ lọc `role`, `is_active`)
  2. `GET    /api/users/<username>` -> Xem chi tiết một tài khoản
  3. `POST   /api/users`            -> Tạo mới tài khoản (`ADMIN` hoặc `USER`) -> HTTP 201
  4. `PUT    /api/users/<username>` -> Cập nhật họ tên, email, vai trò, trạng thái hoặc đặt lại mật khẩu
  5. `DELETE /api/users/<username>` -> Xóa tài khoản (chặn tự xóa mình & xóa Admin cuối cùng)
================================================================================
"""

from __future__ import annotations

from flask import Blueprint, Response, g, request

from controllers.base_controller import BaseController
from middlewares.auth_middleware import AuthMiddleware
from models.user_model import AuthError, UserRepository
from views.json_view import JsonApiView


class UserController(BaseController):
    """Controller CRUD tài khoản chỉ dành cho Quản trị viên (`ADMIN`)."""

    def __init__(
        self,
        user_repo: UserRepository,
        auth_middleware: AuthMiddleware,
        json_view: JsonApiView,
    ):
        super().__init__(json_view)
        self._user_repo = user_repo
        self._auth = auth_middleware

    def build_blueprint(self) -> Blueprint:
        bp = Blueprint("user_controller", __name__, url_prefix="/api/users")

        @bp.get("")
        @self._auth.require_admin()
        def list_users() -> tuple[Response, int]:
            """`GET /api/users` — Liệt kê tài khoản, lọc tùy chọn theo `?role=` và `?is_active=`."""
            role_filter = request.args.get("role") or None
            active_raw = request.args.get("is_active")
            active_filter: bool | None = None
            if active_raw not in (None, ""):
                low = active_raw.strip().lower()
                if low in ("true", "1", "yes"):
                    active_filter = True
                elif low in ("false", "0", "no"):
                    active_filter = False
                else:
                    return self._view.error("VALIDATION_ERROR", "is_active phải là true hoặc false.", 422)

            try:
                users = self._user_repo.list_users(role=role_filter, is_active=active_filter)
            except AuthError as exc:
                return self._view.error(exc.code, exc.message, exc.status_code)

            return self._view.ok(users, extra={"total": len(users)})

        @bp.get("/<username>")
        @self._auth.require_admin()
        def get_user(username: str) -> tuple[Response, int]:
            """`GET /api/users/<username>` — Tra cứu chi tiết 1 tài khoản."""
            user = self._user_repo.get_by_username(username)
            if user is None:
                return self._view.error("USER_NOT_FOUND", f"Không tìm thấy tài khoản '{username}'.", 404)
            return self._view.ok(user.to_dict())

        @bp.post("")
        @self._auth.require_admin()
        def create_user() -> tuple[Response, int]:
            """`POST /api/users` — Quản trị viên tạo tài khoản mới kèm chọn vai trò (`ADMIN`/`USER`)."""
            body, err_resp = self._parse_json_body()
            if err_resp is not None or body is None:
                return err_resp  # type: ignore[return-value]

            try:
                user = self._user_repo.create_user(
                    username=body.get("username"),
                    password=body.get("password"),
                    full_name=body.get("full_name", ""),
                    role=body.get("role", "USER"),
                    email=body.get("email", ""),
                    is_active=body.get("is_active", True),
                )
            except AuthError as exc:
                return self._view.error(exc.code, exc.message, exc.status_code)

            return self._view.created(user.to_dict(), message="Tạo tài khoản mới thành công.")

        @bp.put("/<username>")
        @self._auth.require_admin()
        def update_user(username: str) -> tuple[Response, int]:
            """`PUT /api/users/<username>` — Cập nhật thông tin, phân quyền hoặc đặt lại mật khẩu."""
            body, err_resp = self._parse_json_body()
            if err_resp is not None or body is None:
                return err_resp  # type: ignore[return-value]

            try:
                updated = self._user_repo.update_user(
                    username,
                    actor_username=g.current_user.username,
                    full_name=body.get("full_name"),
                    email=body.get("email"),
                    role=body.get("role"),
                    is_active=body.get("is_active"),
                    password=body.get("password"),
                )
            except AuthError as exc:
                return self._view.error(exc.code, exc.message, exc.status_code)

            return self._view.ok(updated.to_dict(), message="Cập nhật tài khoản thành công.")

        @bp.delete("/<username>")
        @self._auth.require_admin()
        def delete_user(username: str) -> tuple[Response, int]:
            """`DELETE /api/users/<username>` — Xóa tài khoản khỏi hệ thống."""
            try:
                deleted = self._user_repo.delete_user(
                    username, actor_username=g.current_user.username
                )
            except AuthError as exc:
                return self._view.error(exc.code, exc.message, exc.status_code)

            return self._view.ok(
                {"deleted": deleted},
                message=f"Đã xóa tài khoản '{deleted['username']}'.",
            )

        return bp
