"""
================================================================================
FILE:        webflask_mvc/views/base_view.py
MODULE:      Lớp cơ sở trừu tượng cho tầng View của Web API MVC
VAI TRÒ:     Định nghĩa hợp đồng đa hình `render(...)` cho mọi lớp View đầu ra
             (`JsonApiView`, `CsvApiView`, `ChartSvgView`), giúp tách bạch hoàn
             toàn cách biểu diễn dữ liệu khỏi logic nghiệp vụ ở Model và điều
             phối định tuyến ở Controller.
================================================================================
"""

from abc import ABC, abstractmethod
from typing import Any

from flask import Response


class BaseApiView(ABC):
    """Lớp trừu tượng đại diện cho một bộ kết xuất phản hồi HTTP ở tầng View."""

    @abstractmethod
    def render(self, payload: Any, status: int = 200) -> tuple[Response, int] | Response:
        """Biểu diễn dữ liệu đầu vào thành đối tượng `flask.Response` kèm mã trạng thái HTTP."""
        raise NotImplementedError
