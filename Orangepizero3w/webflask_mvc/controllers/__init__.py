"""
Gói `controllers` — Tầng Controller trong kiến trúc Web API MVC.

Mỗi lớp Controller kế thừa `BaseController`, đóng gói 1 nhóm nghiệp vụ thành
Flask `Blueprint`, nhận HTTP request -> kiểm tra dữ liệu đầu vào -> gọi tầng
Model (`models/`) -> giao dữ liệu cho tầng View (`views/`) kết xuất phản hồi.
"""

from controllers.auth_controller import AuthController
from controllers.base_controller import BaseController
from controllers.control_controller import ControlController
from controllers.database_controller import DatabaseController
from controllers.hmi_controller import HmiController
from controllers.system_controller import SystemController
from controllers.user_controller import UserController

__all__ = [
    "AuthController",
    "BaseController",
    "ControlController",
    "DatabaseController",
    "HmiController",
    "SystemController",
    "UserController",
]
