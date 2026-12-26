"""
================================================================================
FILE:        webflask_mvc/models/demo_seeder.py
MODULE:      Bộ sinh CSDL SQLite mẫu cục bộ (2 bảng gốc) cho kiểm thử trên Windows
VAI TRÒ:     Khi chạy `webflask_mvc` trên máy tính Windows (chưa gắn Orange Pi và
             chưa có tệp `/var/lib/ce224/sensor_data.db`), lớp `DemoDatabaseSeeder`
             tự động tạo một tệp SQLite cục bộ tại `webflask_mvc/data/demo_sensor_data.db`
             với đúng lược đồ **2 bảng gốc** (`sensor_readings`, `watering_log`)
             khớp 100% `Database_manager.py` để test ngay lập tức toàn bộ API trên
             Postman (biểu đồ số, biểu đồ ảnh SVG, phân trang, xuất CSV, SQL Explorer).

CAM KẾT AN TOÀN:
  - TUYỆT ĐỐI KHÔNG bao giờ ghi đè hoặc sửa đổi tệp SQLite đã tồn tại trên đĩa
    (nếu tệp đã tồn tại -> thoát sớm ngay lập tức).
  - Trên Orange Pi thật trỏ tới `/var/lib/ce224/sensor_data.db`, lớp này không
    bao giờ thực hiện bất kỳ lệnh ghi nào.
================================================================================
"""

from __future__ import annotations

import datetime
import math
from pathlib import Path
import sqlite3

from models.ipc_gateway import compute_face_state


class DemoDatabaseSeeder:
    """Sinh tệp SQLite mẫu 2 bảng giống hệt `Database_manager.py` khi chưa có DB thật."""

    @staticmethod
    def ensure_demo_db(db_path: str) -> bool:
        """
        Kiểm tra tệp `db_path`; nếu CHƯA tồn tại thì tạo mới 2 bảng và chèn 36 mẫu
        cảm biến (18 giờ gần nhất, bước 30 phút) cùng 6 phiên tưới mẫu.

        Returns:
            bool: `True` nếu vừa tạo mới DB mẫu, `False` nếu tệp đã tồn tại từ trước.
        """
        target = Path(db_path)
        if target.exists():
            return False

        target.parent.mkdir(parents=True, exist_ok=True)
        conn = sqlite3.connect(str(target))
        try:
            conn.execute("PRAGMA journal_mode=WAL;")
            conn.executescript(
                """
                CREATE TABLE IF NOT EXISTS sensor_readings (
                    id            INTEGER PRIMARY KEY AUTOINCREMENT,
                    timestamp     TEXT    NOT NULL,
                    temperature   REAL    NOT NULL,
                    air_humidity  REAL    NOT NULL,
                    soil_humidity REAL    NOT NULL,
                    face_state    INTEGER NOT NULL DEFAULT 1,
                    created_at    DATETIME DEFAULT CURRENT_TIMESTAMP
                );
                CREATE INDEX IF NOT EXISTS idx_sensor_ts ON sensor_readings(timestamp);

                CREATE TABLE IF NOT EXISTS watering_log (
                    id               INTEGER PRIMARY KEY AUTOINCREMENT,
                    start_time       TEXT    NOT NULL,
                    end_time         TEXT,
                    mode             TEXT    NOT NULL,
                    source           TEXT    NOT NULL DEFAULT 'HMI',
                    trigger_humidity REAL
                );
                CREATE INDEX IF NOT EXISTS idx_watering_start ON watering_log(start_time);
                """
            )

            now = datetime.datetime.now().replace(second=0, microsecond=0)
            readings = []
            # Sinh 36 điểm đo hình sin chân thực trải đều trong 18 giờ gần nhất
            for idx in range(36):
                dt = now - datetime.timedelta(minutes=(35 - idx) * 30)
                phase = idx / 5.5
                temp = round(29.0 + 6.8 * math.sin(phase), 2)
                air_hum = round(65.0 - 12.0 * math.sin(phase), 2)
                soil_hum = round(45.0 + 21.0 * math.cos(phase * 0.8), 2)
                face = compute_face_state(temp, soil_hum)
                readings.append(
                    (dt.strftime("%Y-%m-%dT%H:%M:%S"), temp, air_hum, soil_hum, face)
                )

            conn.executemany(
                "INSERT INTO sensor_readings (timestamp, temperature, air_humidity, soil_humidity, face_state) "
                "VALUES (?, ?, ?, ?, ?)",
                readings,
            )

            # Sinh 6 nhật ký tưới AUTO / MANUAL (từ TCP, HMI, WEB)
            logs = [
                (
                    (now - datetime.timedelta(hours=14)).strftime("%Y-%m-%dT%H:%M:%S"),
                    (now - datetime.timedelta(hours=14) + datetime.timedelta(seconds=45)).strftime("%Y-%m-%dT%H:%M:%S"),
                    "AUTO",
                    "TCP",
                    26.5,
                ),
                (
                    (now - datetime.timedelta(hours=10)).strftime("%Y-%m-%dT%H:%M:%S"),
                    (now - datetime.timedelta(hours=10) + datetime.timedelta(seconds=30)).strftime("%Y-%m-%dT%H:%M:%S"),
                    "MANUAL",
                    "HMI",
                    34.0,
                ),
                (
                    (now - datetime.timedelta(hours=6)).strftime("%Y-%m-%dT%H:%M:%S"),
                    (now - datetime.timedelta(hours=6) + datetime.timedelta(seconds=60)).strftime("%Y-%m-%dT%H:%M:%S"),
                    "AUTO",
                    "TCP",
                    24.8,
                ),
                (
                    (now - datetime.timedelta(hours=3)).strftime("%Y-%m-%dT%H:%M:%S"),
                    (now - datetime.timedelta(hours=3) + datetime.timedelta(seconds=25)).strftime("%Y-%m-%dT%H:%M:%S"),
                    "MANUAL",
                    "WEB",
                    28.2,
                ),
                (
                    (now - datetime.timedelta(hours=1)).strftime("%Y-%m-%dT%H:%M:%S"),
                    (now - datetime.timedelta(hours=1) + datetime.timedelta(seconds=40)).strftime("%Y-%m-%dT%H:%M:%S"),
                    "AUTO",
                    "TCP",
                    27.4,
                ),
                (
                    (now - datetime.timedelta(minutes=20)).strftime("%Y-%m-%dT%H:%M:%S"),
                    (now - datetime.timedelta(minutes=20) + datetime.timedelta(seconds=15)).strftime("%Y-%m-%dT%H:%M:%S"),
                    "MANUAL",
                    "WEB_ESTOP",
                    41.0,
                ),
            ]
            conn.executemany(
                "INSERT INTO watering_log (start_time, end_time, mode, source, trigger_humidity) "
                "VALUES (?, ?, ?, ?, ?)",
                logs,
            )
            conn.commit()
            return True
        finally:
            conn.close()
