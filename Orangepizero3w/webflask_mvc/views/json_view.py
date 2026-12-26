"""
================================================================================
FILE:        webflask_mvc/views/json_view.py
MODULE:      Tầng View JSON cho Web API MVC (`jsonify(...)`)
VAI TRÒ:     Đóng gói thống nhất 100% phản hồi thành công và lỗi của toàn bộ
             RESTful API theo cùng một chuẩn phong bì JSON:
               - Thành công: `{"ok": true, "data": ..., ("pagination": ...)}`
               - Lỗi       : `{"ok": false, "error": {"code": ..., "message": ...}}`

GIẢI THÍCH MVC KHÔNG GIAO DIỆN:
  Trong kiến trúc Web API theo MVC, tầng View không trả HTML mà chính là lớp
  `JsonApiView` sử dụng `flask.jsonify(...)` để định dạng dữ liệu từ Model sang
  chuỗi JSON tiêu chuẩn phục vụ Postman, ứng dụng di động hoặc frontend tách rời.
================================================================================
"""

from __future__ import annotations

from typing import Any

from flask import Response, jsonify

from models.base_model import BaseEntity
from views.base_view import BaseApiView


class JsonApiView(BaseApiView):
    """Lớp View chuyên trách biểu diễn phản hồi JSON chuẩn hóa qua `flask.jsonify`."""

    @classmethod
    def _serialize(cls, payload: Any) -> Any:
        """Tự động chuyển thực thể `BaseEntity` (hoặc danh sách thực thể) sang dict JSON."""
        if isinstance(payload, BaseEntity):
            return payload.to_dict()
        if isinstance(payload, list):
            return [cls._serialize(item) for item in payload]
        if isinstance(payload, dict):
            return {k: cls._serialize(v) for k, v in payload.items()}
        return payload

    def render(
        self,
        payload: Any,
        status: int = 200,
        *,
        extra: dict[str, Any] | None = None,
        message: str | None = None,
    ) -> tuple[Response, int]:
        """Kết xuất phản hồi JSON thành công (`ok: true`) với mã HTTP tùy chọn (200/201)."""
        body: dict[str, Any] = {"ok": True, "data": self._serialize(payload)}
        if message:
            body["message"] = message
        if extra:
            body.update(extra)
        return jsonify(body), status

    def ok(
        self,
        data: Any,
        status: int = 200,
        *,
        extra: dict[str, Any] | None = None,
        message: str | None = None,
    ) -> tuple[Response, int]:
        """Tên gọi ngắn gọn cho phản hồi thành công (HTTP 200 mặc định)."""
        return self.render(data, status=status, extra=extra, message=message)

    def created(self, data: Any, *, message: str | None = None) -> tuple[Response, int]:
        """Phản hồi tạo tài nguyên mới thành công theo chuẩn REST (HTTP 201 Created)."""
        return self.render(data, status=201, message=message)

    def paginated(
        self, items: list[Any], pagination: dict[str, Any], status: int = 200
    ) -> tuple[Response, int]:
        """Phản hồi danh sách có phân trang giữ nguyên schema `{"ok": true, "data": [...], "pagination": {...}}`."""
        return self.render(items, status=status, extra={"pagination": pagination})

    def error(
        self,
        code: str,
        message: str,
        status: int = 400,
        *,
        details: Any = None,
    ) -> tuple[Response, int]:
        """Kết xuất phản hồi lỗi chuẩn hóa (`ok: false`, mã lỗi máy `code` và thông điệp tiếng Việt)."""
        err_obj: dict[str, Any] = {"code": code, "message": message}
        if details is not None:
            err_obj["details"] = details
        return jsonify({"ok": False, "error": err_obj}), status
