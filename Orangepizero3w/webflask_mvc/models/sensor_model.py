"""
================================================================================
FILE:        webflask_mvc/models/sensor_model.py
MODULE:      Thực thể Cảm biến/Tưới & Kho SQLite WAL Chỉ đọc (Repository Pattern)
VAI TRÒ:     Truy xuất trực tiếp 2 bảng có sẵn trên Orange Pi (`sensor_readings`,
             `watering_log`) trong `sensor_data.db` ở chế độ CHỈ ĐỌC TUYỆT ĐỐI
             (`?mode=ro` + `PRAGMA query_only = ON`), bảo toàn 100% logic & các
             lớp bảo vệ phòng thủ chiều sâu của `web_flask/db_repo.py`:
               1. Không bao giờ sửa đổi CSDL gốc của `Database_manager.py` (Zero Flash Wear).
               2. Context manager `_open_readonly()` gọi tường minh `conn.close()`
                  trong `finally:` chống rò rỉ file descriptor (Zero FD Leak).
               3. Xuống mẫu biểu đồ (Bucket Averaging) bảo toàn điểm đầu/cuối và
                  tính thống kê (`min`, `max`, `avg`, `last`) trên tập thô.
               4. Xuất CSV an toàn chống CSV Formula Injection (`=`, `+`, `-`, `@`, `\t`, `\r`).
               5. Read-Only SQL Explorer được bảo vệ bởi **5 LỚP ĐỘC LẬP**:
                    - Lớp 1: Scanner từng ký tự chặn stacked queries (`;`).
                    - Lớp 2: Regex allowlist từ khóa đầu (`SELECT`/`WITH`/`EXPLAIN`/`PRAGMA`).
                    - Lớp 3: Mở SQLite URI `?mode=ro` + `PRAGMA query_only = ON`.
                    - Lớp 4: `conn.set_authorizer()` chính sách mặc định từ chối (Default-Deny).
                    - Lớp 5: `conn.set_progress_handler()` ngắt cứng sau 50.000 bước SQLite VM.
================================================================================
"""

from __future__ import annotations

import contextlib
import csv
import datetime
import io
from pathlib import Path
import re
import sqlite3
import time
from typing import Any, Iterator

from models.base_model import BaseEntity, BaseRepository


# Danh sách trắng (Allowlist) cột cảm biến, bảng CSV & PRAGMA chỉ đọc
METRIC_COLUMNS: dict[str, tuple[str, str, str]] = {
    "temperature": ("temperature", "Nhiệt độ", "°C"),
    "air_humidity": ("air_humidity", "Độ ẩm không khí", "%"),
    "soil_humidity": ("soil_humidity", "Độ ẩm đất", "%"),
}
EXPORT_TABLES = frozenset({"sensor_readings", "watering_log"})
ALLOWED_READONLY_PRAGMAS_WITH_ARG = frozenset(
    {"table_info", "table_xinfo", "index_list", "index_info", "foreign_key_list"}
)
ALLOWED_READONLY_PRAGMAS_NO_ARG = frozenset(
    {"table_list", "database_list", "journal_mode", "page_count", "page_size", "freelist_count"}
)

_SQL_LEADING_OK = re.compile(r"^\s*(SELECT|WITH|EXPLAIN|PRAGMA)\b", re.IGNORECASE)
_ISO_DATE_RE = re.compile(r"^\d{4}-\d{2}-\d{2}(?:[T ]\d{2}:\d{2}(?::\d{2})?)?$")
_HMS_RE = re.compile(r"^(\d{1,2}):(\d{1,2})(?::(\d{1,2}))?$")


class SqlQueryError(ValueError):
    """Ngoại lệ nghiệp vụ cho Read-Only SQL Explorer mang sẵn mã lỗi và mã HTTP."""

    def __init__(self, code: str, message: str, status_code: int = 422):
        super().__init__(message)
        self.code = code
        self.message = message
        self.status_code = status_code


class SensorReading(BaseEntity):
    """Thực thể OOP biểu diễn 1 bản ghi đo môi trường từ bảng `sensor_readings`."""

    def __init__(
        self,
        *,
        record_id: int,
        timestamp: str,
        temperature: float,
        air_humidity: float,
        soil_humidity: float,
        face_state: int,
    ):
        self.id = int(record_id)
        self.timestamp = str(timestamp)
        self.temperature = round(float(temperature), 2)
        self.air_humidity = round(float(air_humidity), 2)
        self.soil_humidity = round(float(soil_humidity), 2)
        self.face_state = int(face_state)

    @classmethod
    def from_row(cls, row: sqlite3.Row) -> "SensorReading":
        """Factory method ánh xạ từ `sqlite3.Row` sang thực thể `SensorReading`."""
        return cls(
            record_id=int(row["id"]),
            timestamp=str(row["timestamp"]),
            temperature=float(row["temperature"]),
            air_humidity=float(row["air_humidity"]),
            soil_humidity=float(row["soil_humidity"]),
            face_state=int(row["face_state"]),
        )

    def to_dict(self) -> dict[str, Any]:
        return {
            "id": self.id,
            "timestamp": self.timestamp,
            "temperature": self.temperature,
            "air_humidity": self.air_humidity,
            "soil_humidity": self.soil_humidity,
            "face_state": self.face_state,
        }


class WateringEvent(BaseEntity):
    """Thực thể OOP biểu diễn 1 phiên bật/tắt máy bơm từ bảng `watering_log`."""

    def __init__(
        self,
        *,
        event_id: int,
        start_time: str,
        end_time: str | None,
        mode: str,
        source: str,
        trigger_humidity: float | None,
    ):
        self.id = int(event_id)
        self.start_time = str(start_time)
        self.end_time = str(end_time) if end_time else None
        self.mode = str(mode)
        self.source = str(source)
        self.trigger_humidity = (
            round(float(trigger_humidity), 2) if trigger_humidity is not None else None
        )

    @property
    def duration_sec(self) -> int | None:
        """Tính thời lượng chạy máy bơm (giây, không âm) khi phiên đã có đủ `end_time`."""
        if not self.start_time or not self.end_time:
            return None
        try:
            t0 = datetime.datetime.fromisoformat(self.start_time.replace(" ", "T")[:19])
            t1 = datetime.datetime.fromisoformat(self.end_time.replace(" ", "T")[:19])
            return max(0, int((t1 - t0).total_seconds()))
        except ValueError:
            return None

    @classmethod
    def from_row(cls, row: sqlite3.Row) -> "WateringEvent":
        return cls(
            event_id=int(row["id"]),
            start_time=str(row["start_time"]),
            end_time=str(row["end_time"]) if row["end_time"] else None,
            mode=str(row["mode"]),
            source=str(row["source"]),
            trigger_humidity=row["trigger_humidity"],
        )

    def to_dict(self) -> dict[str, Any]:
        return {
            "id": self.id,
            "start_time": self.start_time,
            "end_time": self.end_time,
            "duration_sec": self.duration_sec,
            "mode": self.mode,
            "source": self.source,
            "trigger_humidity": self.trigger_humidity,
        }


@contextlib.contextmanager
def _open_readonly(db_path: str, timeout_ms: int = 5000) -> Iterator[sqlite3.Connection]:
    """
    Mở kết nối SQLite WAL chỉ đọc (`?mode=ro` + `PRAGMA query_only=ON`) và
    đóng tường minh `conn.close()` trong `finally:` để tránh rò rỉ FD / `ResourceWarning`.
    """
    resolved = Path(db_path).resolve()
    if not resolved.exists():
        raise FileNotFoundError(f"SQLite database not found: {db_path}")
    uri = f"{resolved.as_uri()}?mode=ro"
    conn = sqlite3.connect(uri, uri=True, timeout=timeout_ms / 1000.0)
    try:
        conn.row_factory = sqlite3.Row
        conn.execute(f"PRAGMA busy_timeout = {int(timeout_ms)};")
        conn.execute("PRAGMA query_only = ON;")
        yield conn
    finally:
        conn.close()


def _normalize_hms(raw: str) -> str:
    """Chuẩn hóa chuỗi giờ `HH:MM[:SS]` sang định dạng cố định 8 ký tự `HH:MM:SS`."""
    match = _HMS_RE.match((raw or "").strip())
    if not match:
        raise ValueError("startTime phải có dạng HH:MM hoặc HH:MM:SS")
    hh = int(match.group(1))
    mm = int(match.group(2))
    ss = int(match.group(3) or "0")
    if not (0 <= hh <= 23 and 0 <= mm <= 59 and 0 <= ss <= 59):
        raise ValueError("startTime ngoài phạm vi hợp lệ (00:00:00..23:59:59)")
    return f"{hh:02d}:{mm:02d}:{ss:02d}"


def _sanitize_csv_cell(value: Any) -> Any:
    """Vô hiệu hóa CSV Formula Injection bằng tiền tố `'` cho các ký tự `= + - @ \\t \\r`."""
    if value is None:
        return ""
    if isinstance(value, (int, float)):
        return value
    text = str(value)
    if text and text[0] in ("=", "+", "-", "@", "\t", "\r"):
        return "'" + text
    return text


def _downsample_rows(rows: list[sqlite3.Row], max_points: int) -> list[dict[str, Any]]:
    """Thuật toán Bucket Averaging giảm mật độ điểm biểu đồ nhưng bảo toàn điểm đầu & cuối."""
    total = len(rows)
    if total <= max_points or max_points < 3:
        return [
            {
                "timestamp": str(r["timestamp"]),
                "temperature": round(float(r["temperature"]), 2),
                "air_humidity": round(float(r["air_humidity"]), 2),
                "soil_humidity": round(float(r["soil_humidity"]), 2),
            }
            for r in rows
        ]

    out: list[dict[str, Any]] = [
        {
            "timestamp": str(rows[0]["timestamp"]),
            "temperature": round(float(rows[0]["temperature"]), 2),
            "air_humidity": round(float(rows[0]["air_humidity"]), 2),
            "soil_humidity": round(float(rows[0]["soil_humidity"]), 2),
        }
    ]
    interior = rows[1:-1]
    buckets = max_points - 2
    step = len(interior) / float(buckets)
    for idx in range(buckets):
        lo = int(idx * step)
        hi = max(lo + 1, int((idx + 1) * step))
        chunk = interior[lo:hi]
        mid = chunk[len(chunk) // 2]
        n = float(len(chunk))
        out.append(
            {
                "timestamp": str(mid["timestamp"]),
                "temperature": round(sum(float(r["temperature"]) for r in chunk) / n, 2),
                "air_humidity": round(sum(float(r["air_humidity"]) for r in chunk) / n, 2),
                "soil_humidity": round(sum(float(r["soil_humidity"]) for r in chunk) / n, 2),
            }
        )
    last = rows[-1]
    out.append(
        {
            "timestamp": str(last["timestamp"]),
            "temperature": round(float(last["temperature"]), 2),
            "air_humidity": round(float(last["air_humidity"]), 2),
            "soil_humidity": round(float(last["soil_humidity"]), 2),
        }
    )
    return out


def _calc_stats(values: list[float]) -> dict[str, float | None]:
    """Tính thống kê `min`, `max`, `avg`, `last` trên dữ liệu gốc trước khi downsampling."""
    if not values:
        return {"min": None, "max": None, "avg": None, "last": None}
    return {
        "min": round(min(values), 2),
        "max": round(max(values), 2),
        "avg": round(sum(values) / float(len(values)), 2),
        "last": round(values[-1], 2),
    }


def _strip_single_statement(sql: str) -> str:
    """Lớp bảo vệ 1 (chặn stacked queries `;`) & Lớp 2 (allowlist từ khóa mở đầu SQL)."""
    cleaned = (sql or "").strip()
    if not cleaned:
        raise SqlQueryError("VALIDATION_ERROR", "Câu lệnh SQL không được để trống.", 422)
    if len(cleaned) > 4000:
        raise SqlQueryError("VALIDATION_ERROR", "Câu lệnh SQL vượt quá 4000 ký tự.", 422)
    if cleaned.endswith(";"):
        cleaned = cleaned[:-1].rstrip()
    if not cleaned:
        raise SqlQueryError("VALIDATION_ERROR", "Câu lệnh SQL không hợp lệ.", 422)

    in_single = False
    in_double = False
    i = 0
    n = len(cleaned)
    while i < n:
        ch = cleaned[i]
        if in_single:
            if ch == "'" and i + 1 < n and cleaned[i + 1] == "'":
                i += 2
                continue
            if ch == "'":
                in_single = False
        elif in_double:
            if ch == '"' and i + 1 < n and cleaned[i + 1] == '"':
                i += 2
                continue
            if ch == '"':
                in_double = False
        else:
            if ch == "'":
                in_single = True
            elif ch == '"':
                in_double = True
            elif ch == ";":
                raise SqlQueryError(
                    "FORBIDDEN_SQL",
                    "Chỉ cho phép 1 câu lệnh truy vấn mỗi lần (chặn stacked queries).",
                    403,
                )
        i += 1

    if not _SQL_LEADING_OK.match(cleaned):
        raise SqlQueryError(
            "FORBIDDEN_SQL",
            "Chế độ chỉ đọc: chỉ cho phép SELECT, WITH, EXPLAIN hoặc PRAGMA đọc metadata.",
            403,
        )
    return cleaned


def _readonly_authorizer(
    action: int, arg1: str | None, arg2: str | None, _db_name: str | None, _trigger: str | None
) -> int:
    """Lớp bảo vệ 4: SQLite C Authorizer Default-Deny chặn mọi hành động ghi/DDL/ATTACH."""
    allowed_actions = {
        sqlite3.SQLITE_SELECT,
        sqlite3.SQLITE_READ,
        sqlite3.SQLITE_FUNCTION,
    }
    if hasattr(sqlite3, "SQLITE_RECURSIVE"):
        allowed_actions.add(sqlite3.SQLITE_RECURSIVE)
    if action in allowed_actions:
        return sqlite3.SQLITE_OK

    if action == sqlite3.SQLITE_PRAGMA:
        pname = (arg1 or "").lower()
        if pname in ALLOWED_READONLY_PRAGMAS_NO_ARG and arg2 is None:
            return sqlite3.SQLITE_OK
        if pname in ALLOWED_READONLY_PRAGMAS_WITH_ARG:
            return sqlite3.SQLITE_OK
        return sqlite3.SQLITE_DENY
    return sqlite3.SQLITE_DENY


class SensorDatabaseRepository(BaseRepository):
    """
    Kho truy xuất dữ liệu SQLite WAL chỉ đọc kế thừa từ `BaseRepository`.

    Đọc trực tiếp 2 bảng `sensor_readings` và `watering_log` có sẵn trên Orange Pi
    mà hoàn toàn không ghi xuống Flash hay làm ảnh hưởng tiến trình `Database_manager.py`.
    """

    def __init__(self, db_path: str, max_sql_rows: int = 500):
        self.db_path = db_path
        self.max_sql_rows = int(max_sql_rows)

    def health_check(self) -> bool:
        try:
            with _open_readonly(self.db_path, timeout_ms=1500) as conn:
                conn.execute("SELECT 1").fetchone()
            return True
        except (OSError, sqlite3.Error):
            return False

    def get_overview(self) -> dict[str, Any]:
        """Tổng hợp dung lượng DB/WAL, số dòng 2 bảng gốc và lược đồ DDL."""
        db_file = Path(self.db_path)
        wal_file = Path(f"{self.db_path}-wal")
        size_bytes = db_file.stat().st_size if db_file.exists() else 0
        wal_bytes = wal_file.stat().st_size if wal_file.exists() else 0

        with _open_readonly(self.db_path) as conn:
            journal_mode = conn.execute("PRAGMA journal_mode;").fetchone()[0]
            r_row = conn.execute(
                "SELECT COUNT(*) AS cnt, MIN(timestamp) AS first_ts, MAX(timestamp) AS last_ts "
                "FROM sensor_readings"
            ).fetchone()
            w_row = conn.execute(
                "SELECT COUNT(*) AS cnt, MAX(start_time) AS last_ts, "
                "SUM(CASE WHEN mode = 'AUTO' THEN 1 ELSE 0 END) AS auto_cnt, "
                "SUM(CASE WHEN mode = 'MANUAL' THEN 1 ELSE 0 END) AS manual_cnt "
                "FROM watering_log"
            ).fetchone()
            tables_raw = conn.execute(
                "SELECT name, sql FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%' "
                "ORDER BY name ASC"
            ).fetchall()

        return {
            "db_name": db_file.name,
            "journal_mode": str(journal_mode).upper(),
            "size_bytes": size_bytes,
            "wal_bytes": wal_bytes,
            "retention_days": 90,
            "sensor_readings_count": int(r_row["cnt"] or 0),
            "sensor_first_timestamp": r_row["first_ts"],
            "sensor_last_timestamp": r_row["last_ts"],
            "watering_log_count": int(w_row["cnt"] or 0),
            "watering_auto_count": int(w_row["auto_cnt"] or 0),
            "watering_manual_count": int(w_row["manual_cnt"] or 0),
            "watering_last_timestamp": w_row["last_ts"],
            "tables": [{"name": t["name"], "sql": t["sql"]} for t in tables_raw],
        }

    def get_charts(
        self,
        metric: str = "soil_humidity",
        range_mode: str = "DAYS",
        start_time: str = "00:00:00",
        days: int = 1,
        max_points: int = 180,
    ) -> dict[str, Any]:
        """Truy vấn chuỗi thời gian cảm biến (nhiệt độ, độ ẩm không khí, độ ẩm đất hoặc `all`)."""
        if metric != "all" and metric not in METRIC_COLUMNS:
            raise ValueError("metric phải là temperature, air_humidity, soil_humidity hoặc all")
        rm = (range_mode or "DAYS").strip().upper()
        if rm not in ("TIME", "DAYS"):
            raise ValueError("rangeMode phải là TIME hoặc DAYS")

        now = datetime.datetime.now()
        now_iso = now.strftime("%Y-%m-%dT%H:%M:%S")
        if rm == "TIME":
            hms = _normalize_hms(start_time)
            today_iso = now.date().isoformat()
            start_iso = f"{today_iso}T{hms}"
            range_label = f"Hôm nay ({now.strftime('%d/%m')}) {hms[:5]} -> Hiện tại"
        else:
            n_days = max(1, min(30, int(days)))
            start_dt = now - datetime.timedelta(days=n_days)
            start_iso = start_dt.strftime("%Y-%m-%dT%H:%M:%S")
            range_label = f"{n_days} ngày gần nhất ({start_dt.strftime('%d/%m')} -> {now.strftime('%d/%m')})"

        clamped_pts = max(10, min(500, int(max_points)))
        with _open_readonly(self.db_path) as conn:
            rows = conn.execute(
                "SELECT timestamp, temperature, air_humidity, soil_humidity "
                "FROM sensor_readings "
                "WHERE timestamp >= ? AND timestamp <= ? "
                "ORDER BY timestamp ASC, id ASC",
                (start_iso, now_iso),
            ).fetchall()

        points = _downsample_rows(rows, clamped_pts)
        timestamps = [p["timestamp"] for p in points]

        if metric == "all":
            series = {
                key: [p[key] for p in points]
                for key in ("temperature", "air_humidity", "soil_humidity")
            }
            stats_map = {
                key: _calc_stats([float(r[key]) for r in rows])
                for key in ("temperature", "air_humidity", "soil_humidity")
            }
            return {
                "metric": "all",
                "rangeMode": rm,
                "rangeLabel": range_label,
                "rawCount": len(rows),
                "count": len(points),
                "timestamps": timestamps,
                "series": series,
                "statsByMetric": stats_map,
            }

        col, label, unit = METRIC_COLUMNS[metric]
        raw_vals = [float(r[col]) for r in rows]
        sampled_vals = [p[col] for p in points]
        return {
            "metric": metric,
            "label": label,
            "unit": unit,
            "rangeMode": rm,
            "rangeLabel": range_label,
            "rawCount": len(rows),
            "count": len(points),
            "timestamps": timestamps,
            "values": sampled_vals,
            "stats": _calc_stats(raw_vals),
        }

    def list_readings(
        self,
        page: int = 1,
        page_size: int = 20,
        date_from: str | None = None,
        date_to: str | None = None,
        face_state: int | None = None,
        sort_order: str = "desc",
    ) -> dict[str, Any]:
        """Liệt kê phân trang bảng `sensor_readings` qua thực thể OOP `SensorReading`."""
        page = max(1, int(page))
        page_size = max(1, min(200, int(page_size)))
        order_sql = "ASC" if (sort_order or "").lower() == "asc" else "DESC"

        clauses: list[str] = []
        params: list[Any] = []
        if date_from:
            if not _ISO_DATE_RE.match(date_from):
                raise ValueError("Tham số 'from' không đúng định dạng YYYY-MM-DD")
            clauses.append("timestamp >= ?")
            params.append(date_from)
        if date_to:
            if not _ISO_DATE_RE.match(date_to):
                raise ValueError("Tham số 'to' không đúng định dạng YYYY-MM-DD")
            bound = f"{date_to}T23:59:59" if len(date_to) == 10 else date_to
            clauses.append("timestamp <= ?")
            params.append(bound)
        if face_state is not None:
            if face_state not in (0, 1, 2, 3, 4):
                raise ValueError("faceState phải nằm trong 0..4")
            clauses.append("face_state = ?")
            params.append(face_state)

        where_sql = ("WHERE " + " AND ".join(clauses)) if clauses else ""
        offset = (page - 1) * page_size

        with _open_readonly(self.db_path) as conn:
            total = int(
                conn.execute(
                    f"SELECT COUNT(*) FROM sensor_readings {where_sql}", params
                ).fetchone()[0]
            )
            rows = conn.execute(
                f"SELECT id, timestamp, temperature, air_humidity, soil_humidity, face_state "
                f"FROM sensor_readings {where_sql} "
                f"ORDER BY timestamp {order_sql}, id {order_sql} LIMIT ? OFFSET ?",
                [*params, page_size, offset],
            ).fetchall()

        entities = [SensorReading.from_row(r) for r in rows]
        total_pages = max(1, (total + page_size - 1) // page_size)
        return {
            "data": [e.to_dict() for e in entities],
            "pagination": {
                "page": page,
                "pageSize": page_size,
                "totalItems": total,
                "totalPages": total_pages,
            },
        }

    def list_watering_log(
        self,
        page: int = 1,
        page_size: int = 20,
        mode: str | None = None,
        source: str | None = None,
        sort_order: str = "desc",
    ) -> dict[str, Any]:
        """Liệt kê phân trang bảng `watering_log` qua thực thể OOP `WateringEvent`."""
        page = max(1, int(page))
        page_size = max(1, min(200, int(page_size)))
        order_sql = "ASC" if (sort_order or "").lower() == "asc" else "DESC"

        clauses: list[str] = []
        params: list[Any] = []
        if mode:
            m = mode.strip().upper()
            if m not in ("AUTO", "MANUAL"):
                raise ValueError("mode phải là AUTO hoặc MANUAL")
            clauses.append("mode = ?")
            params.append(m)
        if source:
            clauses.append("UPPER(source) = ?")
            params.append(source.strip().upper()[:20])

        where_sql = ("WHERE " + " AND ".join(clauses)) if clauses else ""
        offset = (page - 1) * page_size

        with _open_readonly(self.db_path) as conn:
            total = int(
                conn.execute(
                    f"SELECT COUNT(*) FROM watering_log {where_sql}", params
                ).fetchone()[0]
            )
            rows = conn.execute(
                f"SELECT id, start_time, end_time, mode, source, trigger_humidity "
                f"FROM watering_log {where_sql} "
                f"ORDER BY id {order_sql} LIMIT ? OFFSET ?",
                [*params, page_size, offset],
            ).fetchall()

        events = [WateringEvent.from_row(r) for r in rows]
        total_pages = max(1, (total + page_size - 1) // page_size)
        return {
            "data": [e.to_dict() for e in events],
            "pagination": {
                "page": page,
                "pageSize": page_size,
                "totalItems": total,
                "totalPages": total_pages,
            },
        }

    def export_csv(self, table: str, limit: int = 10000) -> tuple[str, str]:
        """Xuất CSV an toàn từ bộ đệm RAM (không tạo file tạm) kèm phòng chống Formula Injection."""
        if table not in EXPORT_TABLES:
            raise ValueError("table phải là sensor_readings hoặc watering_log")
        clamped_limit = max(1, min(50000, int(limit)))

        buf = io.StringIO()
        writer = csv.writer(buf)
        with _open_readonly(self.db_path) as conn:
            if table == "sensor_readings":
                cols = ["id", "timestamp", "temperature", "air_humidity", "soil_humidity", "face_state"]
                rows = conn.execute(
                    "SELECT id, timestamp, temperature, air_humidity, soil_humidity, face_state "
                    "FROM sensor_readings ORDER BY id DESC LIMIT ?",
                    (clamped_limit,),
                ).fetchall()
            else:
                cols = ["id", "start_time", "end_time", "mode", "source", "trigger_humidity"]
                rows = conn.execute(
                    "SELECT id, start_time, end_time, mode, source, trigger_humidity "
                    "FROM watering_log ORDER BY id DESC LIMIT ?",
                    (clamped_limit,),
                ).fetchall()

        writer.writerow(cols)
        for r in rows:
            writer.writerow([_sanitize_csv_cell(r[c]) for c in cols])

        stamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
        filename = f"ce224_{table}_{stamp}.csv"
        return filename, buf.getvalue()

    def execute_readonly_sql(self, sql: str) -> dict[str, Any]:
        """Thực thi Read-Only SQL Explorer được bọc bởi 5 lớp bảo vệ độc lập."""
        cleaned = _strip_single_statement(sql)
        t0 = time.perf_counter()
        op_budget = {"remaining": 50}  # 50 * 1000 = 50,000 lệnh máy ảo SQLite tối đa

        def _progress_guard() -> int:
            op_budget["remaining"] -= 1
            return 1 if op_budget["remaining"] <= 0 else 0

        try:
            with _open_readonly(self.db_path, timeout_ms=3000) as conn:
                conn.set_authorizer(_readonly_authorizer)
                conn.set_progress_handler(_progress_guard, 1000)
                cur = conn.execute(cleaned)
                columns = [desc[0] for desc in (cur.description or [])]
                fetched = cur.fetchmany(self.max_sql_rows + 1)
        except sqlite3.DatabaseError as exc:
            msg = str(exc)
            if "not authorized" in msg.lower():
                raise SqlQueryError(
                    "FORBIDDEN_SQL",
                    "Truy vấn bị từ chối bởi bộ lọc bảo mật chỉ đọc (SQLite authorizer).",
                    403,
                ) from exc
            if "interrupted" in msg.lower():
                raise SqlQueryError(
                    "QUERY_TIMEOUT",
                    "Truy vấn vượt giới hạn tài nguyên cho phép, hãy thêm LIMIT hoặc điều kiện lọc.",
                    400,
                ) from exc
            raise SqlQueryError("SQL_ERROR", f"Lỗi cú pháp SQL: {msg}", 400) from exc

        truncated = len(fetched) > self.max_sql_rows
        rows = [[row[i] for i in range(len(columns))] for row in fetched[: self.max_sql_rows]]
        elapsed_ms = round((time.perf_counter() - t0) * 1000.0, 2)
        return {
            "columns": columns,
            "rows": rows,
            "rowCount": len(rows),
            "truncated": truncated,
            "maxRows": self.max_sql_rows,
            "elapsedMs": elapsed_ms,
        }
