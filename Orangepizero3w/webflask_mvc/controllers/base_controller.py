"""
================================================================================
FILE:        webflask_mvc/controllers/base_controller.py
MODULE:      Lớp cơ sở trừu tượng cho toàn bộ tầng Controller MVC
VAI TRÒ:     Chuẩn hóa quy trình đăng ký Flask Blueprint, tách lấy IP client
             và kiểm tra/giải mã thân JSON đầu vào (bắt buộc `application/json`,
             trả chuẩn 415/422 qua `JsonApiView`), giúp loại bỏ mã lặp ở các
             Controller con (nguyên tắc DRY & OOP Inheritance).
================================================================================
"""

from __future__ import annotations

from abc import ABC, abstractmethod
from typing import Any

from flask import Blueprint, Response, request

from views.json_view import JsonApiView


class BaseController(ABC):
    """Lớp cha trừu tượng cho mọi Controller điều phối API của CE224 WebFlask MVC."""

    def __init__(self, json_view: JsonApiView):
        self._view = json_view

    @staticmethod
    def _client_ip() -> str:
        """Lấy địa chỉ IP của client dùng làm khóa cho SlidingWindowRateLimiter."""
        return request.remote_addr or "local"

    def _parse_json_body(self) -> tuple[dict[str, Any] | None, tuple[Response, int] | None]:
        """
        Kiểm tra `Content-Type: application/json` và phân tích JSON object đầu vào.

        Returns:
            - `(dict_body, None)` nếu hợp lệ.
            - `(None, (Response, 415|422))` nếu sai định dạng để route trả ngay.
        """
        if not request.is_json:
            return None, self._view.error(
                "UNSUPPORTED_MEDIA_TYPE",
                "Yêu cầu phải gửi JSON với Content-Type: application/json.",
                415,
            )
        data = request.get_json(silent=True)
        if not isinstance(data, dict):
            return None, self._view.error("VALIDATION_ERROR", "Thân JSON không hợp lệ.", 422)
        return data, None

    @abstractmethod
    def build_blueprint(self) -> Blueprint:
        """Khởi tạo và gắn toàn bộ route của Controller vào một Flask Blueprint."""
        raise NotImplementedError
