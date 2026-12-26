"""
================================================================================
FILE:        webflask_mvc/middlewares/auth_middleware.py
MODULE:      Middleware Xác thực Bearer Token & Phân quyền RBAC (Decorator Pattern)
VAI TRÒ:     Cung cấp decorator `@auth_middleware.require_auth(...)` cho tầng
             Controller nhằm tách bạch hoàn toàn logic kiểm tra đăng nhập/vai trò
             khỏi mã nguồn xử lý nghiệp vụ của từng endpoint.

CƠ CHẾ PHÂN QUYỀN 3 NHÓM NGƯỜI DÙNG (CHỦ ĐỀ 2):
  - `GUEST` (không cần header Authorization):
      Xem `/`, `/api/health`, `/api/live`, `/api/charts`, `/api/charts/image`, `/api/db/readings`.
  - `USER` (đã đăng nhập, header `Authorization: Bearer <token>`):
      Điều khiển bơm/chế độ (`/api/control/*`), phím ảo LCD (`/api/hmi/*`),
      xem tổng quan/nhật ký tưới/xuất CSV (`/api/db/overview`, `/api/db/watering-log`,
      `/api/db/export`), xem hồ sơ & đổi mật khẩu cá nhân (`/api/auth/me*`).
  - `ADMIN` (Quản trị viên):
      Toàn quyền của `USER` + quản lý tài khoản CRUD (`/api/users*`) +
      Read-Only SQL Explorer 5 lớp bảo vệ (`POST /api/db/query`).
================================================================================
"""

from __future__ import annotations

from functools import wraps
from typing import Any, Callable

from flask import g, request

from models.user_model import AuthError, TokenService, UserRepository, UserRole
from views.json_view import JsonApiView


class AuthMiddleware:
    """Bộ kiểm soát xác thực & phân quyền theo mẫu Decorator Pattern."""

    def __init__(
        self,
        user_repo: UserRepository,
        token_service: TokenService,
        json_view: JsonApiView,
    ):
        self._user_repo = user_repo
        self._token_service = token_service
        self._view = json_view

    @staticmethod
    def extract_bearer_token() -> str | None:
        """Trích xuất chuỗi token từ HTTP header `Authorization: Bearer <token>`."""
        header = request.headers.get("Authorization", "").strip()
        if not header:
            return None
        parts = header.split(None, 1)
        if len(parts) != 2 or parts[0].lower() != "bearer":
            return None
        return parts[1].strip() or None

    def require_auth(self, roles: tuple[UserRole, ...] | None = None) -> Callable:
        """
        Decorator bảo vệ route yêu cầu đăng nhập và (tùy chọn) thuộc danh sách vai trò `roles`.

        Khi hợp lệ:
          - Gắn `g.current_user` (`UserAccount`) và `g.token_payload` (`dict`) vào Flask `g`.
        Khi không hợp lệ:
          - Chưa đăng nhập / token sai / hết hạn / đã logout -> HTTP `401`.
          - Tài khoản bị khóa -> HTTP `403 ACCOUNT_DISABLED`.
          - Sai vai trò (ví dụ `USER` gọi API chỉ dành cho `ADMIN`) -> HTTP `403 FORBIDDEN`.
        """
        allowed_roles = set(roles) if roles else None

        def decorator(func: Callable) -> Callable:
            @wraps(func)
            def wrapper(*args: Any, **kwargs: Any) -> Any:
                token = self.extract_bearer_token()
                if not token:
                    return self._view.error(
                        "UNAUTHORIZED",
                        "Yêu cầu đăng nhập: hãy gửi header 'Authorization: Bearer <access_token>'.",
                        401,
                    )
                try:
                    payload = self._token_service.verify_token(token)
                except AuthError as exc:
                    return self._view.error(exc.code, exc.message, exc.status_code)

                user = self._user_repo.get_by_username(str(payload.get("sub", "")))
                if user is None:
                    return self._view.error(
                        "UNAUTHORIZED",
                        "Tài khoản gắn với Token không còn tồn tại.",
                        401,
                    )
                if not user.is_active:
                    return self._view.error(
                        "ACCOUNT_DISABLED",
                        "Tài khoản đã bị vô hiệu hóa bởi Quản trị viên.",
                        403,
                    )
                if allowed_roles is not None and user.role not in allowed_roles:
                    expected = ", ".join(sorted(r.value for r in allowed_roles))
                    return self._view.error(
                        "FORBIDDEN",
                        f"Không đủ quyền truy cập. Yêu cầu vai trò: {expected}.",
                        403,
                    )

                # Lưu thông tin phiên đã xác thực vào Flask request-local context `g`
                g.current_user = user
                g.token_payload = payload
                return func(*args, **kwargs)

            return wrapper

        return decorator

    def require_admin(self) -> Callable:
        """Phím tắt decorator cho các endpoint chỉ dành riêng cho Quản trị viên (`ADMIN`)."""
        return self.require_auth(roles=(UserRole.ADMIN,))
