"""
Gói `views` — Tầng View trong kiến trúc Web API MVC (không giao diện HTML).

Khác với Web MVC truyền thống dùng `templates/*.html`, trong Web API MVC
(RESTful API Server) tầng View đóng vai trò trình bày/biểu diễn dữ liệu đầu ra
từ tầng Model thành định dạng chuẩn cho client (Postman, Mobile App, Frontend):
  - `JsonApiView`  : Biểu diễn dữ liệu JSON chuẩn hóa qua `flask.jsonify(...)`.
  - `CsvApiView`   : Biểu diễn luồng tải tệp CSV UTF-8 an toàn.
  - `ChartSvgView` : Biểu diễn biểu đồ ảnh vector SVG hiển thị trực tiếp trên Postman.
"""

from views.base_view import BaseApiView
from views.chart_image_view import ChartSvgView
from views.csv_view import CsvApiView
from views.json_view import JsonApiView

__all__ = ["BaseApiView", "ChartSvgView", "CsvApiView", "JsonApiView"]
