"""
Gói `models` — Tầng Model trong kiến trúc MVC (OOP Python).

Tập trung toàn bộ thực thể dữ liệu (Entities), kho truy xuất dữ liệu (Repositories),
xác thực người dùng (Auth & PBKDF2/HMAC), giải mã tệp nhị phân `chart.bin` và
cầu nối giao tiếp IPC phần cứng (Strategy/Adapter Pattern).
"""

from models.base_model import BaseEntity, BaseRepository
from models.chart_blob_model import ChartBlobData, ChartBlobDecoder
from models.ipc_gateway import (
    BaseIpcGateway,
    IpcGatewayFactory,
    LinuxUnixIpcGateway,
    SimulatedIpcGateway,
)
from models.sensor_model import (
    SensorDatabaseRepository,
    SensorReading,
    SqlQueryError,
    WateringEvent,
)
from models.user_model import (
    AuthError,
    PasswordHasher,
    TokenService,
    UserAccount,
    UserRepository,
    UserRole,
)

__all__ = [
    "AuthError",
    "BaseEntity",
    "BaseIpcGateway",
    "BaseRepository",
    "ChartBlobData",
    "ChartBlobDecoder",
    "IpcGatewayFactory",
    "LinuxUnixIpcGateway",
    "PasswordHasher",
    "SensorDatabaseRepository",
    "SensorReading",
    "SimulatedIpcGateway",
    "SqlQueryError",
    "TokenService",
    "UserAccount",
    "UserRepository",
    "UserRole",
    "WateringEvent",
]
