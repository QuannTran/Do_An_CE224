"""
================================================================================
FILE:        webflask_mvc/middlewares/security.py
MODULE:      Bảo mật đa tầng (Rate Limiter cửa sổ trượt, CSRF Same-Origin, Security Headers)
VAI TRÒ:     Tách riêng các lớp phòng vệ bảo mật khỏi `app.py` để tuân thủ nguyên
             tắc Đơn trách nhiệm (Single Responsibility Principle — SOLID), đồng
             thời bảo toàn 100% cơ chế phòng thủ của `web_flask` gốc:
               1. `SlidingWindowRateLimiter`: Giới hạn tần suất theo IP dùng
                  `collections.deque` + `time.monotonic()` + `threading.Lock()`
                  và trần 256 IP tự dọn rác chống rò RAM.
               2. `SameOriginCsrfGuard`: Kiểm tra `Origin` / `Referer` cho mọi
                  request thay đổi trạng thái (`POST`/`PUT`/`PATCH`/`DELETE`),
                  nhưng vẫn cho phép Postman/curl không gắn Origin hoạt động.
               3. `SecurityHeadersMiddleware`: Gắn CSP, `X-Frame-Options: DENY`,
                  `X-Content-Type-Options: nosniff`, `Referrer-Policy`,
                  `Permissions-Policy` và `Cache-Control: no-store` cho `/api/*`.
================================================================================
"""

from __future__ import annotations

from collections import deque
import threading
import time
from urllib.parse import urlparse

from flask import Flask, Response, request

from views.json_view import JsonApiView


# Chính sách Content-Security-Policy chặt cho API Server Offline-First
CSP_POLICY = (
    "default-src 'self'; "
    "script-src 'self'; "
    "style-src 'self'; "
    "img-src 'self' data:; "
    "font-src 'self'; "
    "connect-src 'self'; "
    "frame-ancestors 'none'; "
    "base-uri 'self'; "
    "form-action 'self'"
)


class SlidingWindowRateLimiter:
    """Bộ giới hạn tốc độ yêu cầu theo cửa sổ trượt (thread-safe, giới hạn bộ nhớ)."""

    def __init__(self, max_hits: int, window_sec: float, max_tracked_ips: int = 256):
        self.max_hits = int(max_hits)
        self.window_sec = float(window_sec)
        self._max_tracked_ips = int(max_tracked_ips)
        self._buckets: dict[str, deque[float]] = {}
        self._lock = threading.Lock()

    def allow(self, key: str) -> bool:
        """Trả `True` và ghi nhận lượt gọi nếu IP chưa chạm trần trong cửa sổ trượt."""
        now = time.monotonic()
        cutoff = now - self.window_sec
        with self._lock:
            if len(self._buckets) > self._max_tracked_ips:
                stale_keys = [k for k, q in self._buckets.items() if not q or q[-1] < cutoff]
                for k in stale_keys:
                    del self._buckets[k]
            q = self._buckets.setdefault(key, deque())
            while q and q[0] < cutoff:
                q.popleft()
            if len(q) >= self.max_hits:
                return False
            q.append(now)
            return True


class SameOriginCsrfGuard:
    """Kiểm tra cùng nguồn gốc (Same-Origin) chặn CSRF từ tab trình duyệt độc hại trong mạng LAN."""

    MUTATING_METHODS = frozenset({"POST", "PUT", "PATCH", "DELETE"})

    @staticmethod
    def check_request() -> tuple[bool, str]:
        host = (request.host or "").lower()
        origin = request.headers.get("Origin")
        if origin:
            parsed = urlparse(origin)
            if parsed.netloc.lower() != host:
                return False, "Yêu cầu bị chặn do sai Origin (chống CSRF)."
        referer = request.headers.get("Referer")
        if referer and not origin:
            parsed = urlparse(referer)
            if parsed.netloc and parsed.netloc.lower() != host:
                return False, "Yêu cầu bị chặn do sai Referer (chống CSRF)."
        return True, ""

    @classmethod
    def register(cls, app: Flask, json_view: JsonApiView) -> None:
        """Gắn hook `@app.before_request` bảo vệ toàn bộ endpoint thay đổi trạng thái."""

        @app.before_request
        def _guard_mutating_requests() -> tuple[Response, int] | None:
            if request.method in cls.MUTATING_METHODS:
                ok, reason = cls.check_request()
                if not ok:
                    return json_view.error("CSRF_REJECTED", reason, 403)
            return None


class SecurityHeadersMiddleware:
    """Gắn bộ HTTP Security Headers chuẩn OWASP cho mọi phản hồi ra ngoài."""

    @staticmethod
    def register(app: Flask) -> None:
        @app.after_request
        def _apply_security_headers(resp: Response) -> Response:
            resp.headers["Content-Security-Policy"] = CSP_POLICY
            resp.headers["X-Content-Type-Options"] = "nosniff"
            resp.headers["X-Frame-Options"] = "DENY"
            resp.headers["Referrer-Policy"] = "no-referrer"
            resp.headers["Permissions-Policy"] = "camera=(), microphone=(), geolocation=()"
            if request.path.startswith("/api/"):
                resp.headers["Cache-Control"] = "no-store"
            return resp
