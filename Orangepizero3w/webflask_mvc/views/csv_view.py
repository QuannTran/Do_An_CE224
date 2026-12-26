"""
================================================================================
FILE:        webflask_mvc/views/csv_view.py
MODULE:      Tầng View xuất tệp CSV tải xuống cho Web API MVC
VAI TRÒ:     Đóng gói chuỗi CSV đã làm sạch (chống CSV Formula Injection) thành
             `flask.Response` với `Content-Type: text/csv; charset=utf-8`,
             `Content-Disposition: attachment` và `Cache-Control: no-store`.
================================================================================
"""

from __future__ import annotations

from flask import Response

from views.base_view import BaseApiView


class CsvApiView(BaseApiView):
    """Lớp View chuyên trách trả về tệp tải xuống định dạng CSV UTF-8."""

    def render(self, payload: tuple[str, str], status: int = 200) -> Response:
        """
        Kết xuất phản hồi tải tệp CSV từ cặp `(filename, csv_text)` lấy từ Model.

        Args:
            payload (tuple[str, str]): `(tên_tệp_csv, nội_dung_văn_bản_csv)`.
            status (int): Mã HTTP (mặc định 200).
        """
        filename, csv_text = payload
        return Response(
            csv_text,
            status=status,
            mimetype="text/csv; charset=utf-8",
            headers={
                "Content-Disposition": f'attachment; filename="{filename}"',
                "Cache-Control": "no-store",
            },
        )
