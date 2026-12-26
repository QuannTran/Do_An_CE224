"""
================================================================================
FILE:        webflask_mvc/models/base_model.py
MODULE:      Lớp cơ sở trừu tượng (Abstract Base Classes) cho tầng Model OOP
VAI TRÒ:     Định nghĩa hợp đồng chung cho mọi thực thể nghiệp vụ (`BaseEntity`)
             và mọi kho lưu trữ/truy xuất dữ liệu (`BaseRepository`) theo đúng
             4 tính chất Lập trình Hướng đối tượng (Đóng gói, Kế thừa, Đa hình,
             Trừu tượng hóa).
================================================================================
"""

from abc import ABC, abstractmethod
from typing import Any


class BaseEntity(ABC):
    """
    Lớp trừu tượng gốc cho các thực thể miền nghiệp vụ (Domain Entities) như
    `UserAccount`, `SensorReading`, `WateringEvent`, `ChartBlobData`.

    Mỗi lớp con BẮT BUỘC cài đặt `to_dict()` để chuyển đối tượng OOP thành
    từ điển thuần JSON an toàn trước khi giao cho tầng View (`JsonApiView`),
    đảm bảo tính đóng gói (không bao giờ vô tình rò rỉ thuộc tính nhạy cảm
    như `_password_hash`).
    """

    @abstractmethod
    def to_dict(self) -> dict[str, Any]:
        """Tuần tự hóa thực thể thành từ điển dữ liệu sẵn sàng trả JSON."""
        raise NotImplementedError


class BaseRepository(ABC):
    """
    Lớp trừu tượng gốc cho mẫu thiết kế Repository Pattern.

    Tách biệt hoàn toàn cách lưu trữ vật lý (SQLite WAL chỉ đọc, bộ nhớ RAM,
    hoặc tệp JSON cục bộ) khỏi tầng Controller, giúp dễ kiểm thử đơn vị (unit test)
    và dễ mở rộng mà không phải sửa mã nguồn định tuyến API.
    """

    @abstractmethod
    def health_check(self) -> bool:
        """Kiểm tra tình trạng sẵn sàng của nguồn dữ liệu phía sau repository."""
        raise NotImplementedError
