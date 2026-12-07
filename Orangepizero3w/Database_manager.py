#!/usr/bin/env python3
"""
Database_manager.py — Tiến trình Python SQLite WAL + Dual-Plane Split-SHM Writer + Unix Socket
cho hệ thống tự động tưới cây CE224 trên Orange Pi Zero 3W.

Kiến trúc Dual-Plane Split-SHM (/dev/shm/ce224_shm, 664 bytes):
  - Plane 1 (Offset 0..79, 80B — SHM_SENSOR_STRUCT):
      Dữ liệu cảm biến real-time, face_state, motor_state, auto_mode, timestamp.
      Tiến trình C server_tcp.c ghi trực tiếp Plane 1 (< 0.1ms lên LCD) hoặc
      Database_manager cập nhật khi có lệnh từ HMI/Flask/DB_RESYNC.
  - Plane 2 (Offset 80..663, 584B — SHM_CHART_STRUCT):
      Mảng 120 điểm biểu đồ + ticks trục X/Y. Chỉ duy nhất Database_manager
      truy vấn SQLite và ghi vào Plane 2 (flush_chart) — không bao giờ ghi đè Plane 1.
"""

import argparse
import datetime
import json
import math
import mmap
import os
import signal
import socket
import sqlite3
import struct
import sys
import time
from typing import Optional, Tuple

SHM_PATH = "/dev/shm/ce224_shm"
DB_SOCK_PATH = "/run/ce224_db.sock"
HMI_SOCK_PATH = "/run/ce224_hmi.sock"
DEFAULT_DB_PATH = "/home/orangepi/ce224_hmi/db/sensor_data.db"
DEFAULT_DB_INTERVAL_SEC = 300.0  # 5 phút ghi SQLite 1 lần cho luồng SENSOR_LIVE
DEFAULT_TCP_CTRL_HOST = os.environ.get("CE224_TCP_CTRL_HOST", "127.0.0.1")
DEFAULT_TCP_CTRL_PORT = int(os.environ.get("CE224_TCP_CTRL_PORT", "9001"))

SHM_MAGIC = 0x43453234  # "CE24"
SHM_VERSION = 1
MAX_CHART_POINTS = 120
CHART_X_TICKS = 6
CHART_TICK_LEN = 8

# Khớp nhị phân 100% với struct ce224_shm_t trong inc/ce224_ipc.h (664 bytes = 80B + 584B)
SHM_SENSOR_OFFSET = 0
SHM_SENSOR_STRUCT = struct.Struct("<4I 3f 3I Q 32s")           # 80 bytes (offset 0..79)
SHM_CHART_OFFSET = SHM_SENSOR_STRUCT.size                      # 80
SHM_CHART_STRUCT = struct.Struct("<4I 2f 32s 120f 48s")        # 584 bytes (offset 80..663)
SHM_TOTAL_SIZE = SHM_SENSOR_STRUCT.size + SHM_CHART_STRUCT.size  # 664 bytes

FACE_SAD = 0
FACE_NORMAL = 1
FACE_HAPPY = 2
FACE_HOT = 3

CHART_TEMP = 0
CHART_AIR_HUM = 1
CHART_SOIL_HUM = 2

CHART_STATUS_IDLE = 0
CHART_STATUS_LOADING = 1
CHART_STATUS_READY = 2
CHART_STATUS_ERROR = 3

g_running = True


def sd_notify(msg: str) -> None:
    """Gửi thông báo READY=1 / WATCHDOG=1 tới systemd nếu chạy dưới dạng service."""
    sock_path = os.environ.get("NOTIFY_SOCKET")
    if not sock_path:
        return
    if sock_path.startswith("@"):
        sock_path = "\0" + sock_path[1:]
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as s:
            s.sendto(msg.encode("ascii"), sock_path)
    except OSError:
        pass


def compute_face_state(temp: float, soil: float) -> int:
    """Logic khuôn mặt theo Architect.md §5.3."""
    if temp > 35.0:
        return FACE_HOT
    if soil < 30.0:
        return FACE_SAD
    if soil > 60.0:
        return FACE_HAPPY
    return FACE_NORMAL


def _normalize_hms(raw: str) -> str:
    """Chuẩn hóa chuỗi HH:MM:SS hoặc HH:MM về định dạng HH:MM:SS hợp lệ."""
    parts = [p.strip() for p in raw.strip().split(":")]
    try:
        hh = int(parts[0]) if len(parts) >= 1 and parts[0] else 0
        mm = int(parts[1]) if len(parts) >= 2 and parts[1] else 0
        ss = int(parts[2]) if len(parts) >= 3 and parts[2] else 0
    except ValueError:
        return "00:00:00"
    hh = max(0, min(23, hh))
    mm = max(0, min(59, mm))
    ss = max(0, min(59, ss))
    return f"{hh:02d}:{mm:02d}:{ss:02d}"


class ShmWriter:
    """Quản lý Split-SHM /dev/shm/ce224_shm (Plane 1: Sensor 80B | Plane 2: Chart 584B)."""

    def __init__(self, path: str = SHM_PATH):
        fd = os.open(path, os.O_CREAT | os.O_RDWR, 0o666)
        try:
            os.fchmod(fd, 0o666)
        except OSError:
            pass
        os.ftruncate(fd, SHM_TOTAL_SIZE)
        self.fd = fd
        self.mm = mmap.mmap(fd, SHM_TOTAL_SIZE, mmap.MAP_SHARED,
                            mmap.PROT_READ | mmap.PROT_WRITE)
        self.chart_seq = 0
        self.state = {
            "temperature": 27.5,
            "air_humidity": 65.2,
            "soil_humidity": 42.0,
            "face_state": FACE_NORMAL,
            "motor_state": 0,
            "auto_mode": 0,
            "sensor_epoch_ms": int(time.time() * 1000),
            "timestamp_str": datetime.datetime.now().strftime("%Y-%m-%dT%H:%M:%S"),
            "chart_type": CHART_TEMP,
            "chart_status": CHART_STATUS_IDLE,
            "chart_count": 0,
            "chart_min": 0.0,
            "chart_max": 100.0,
            "chart_date": datetime.date.today().isoformat(),
            "chart_values": [0.0] * MAX_CHART_POINTS,
            "chart_ticks": ["--:--"] * CHART_X_TICKS,
        }
        self.flush_all()

    def _next_even_base(self) -> int:
        raw_seq = struct.unpack_from("<I", self.mm, 0)[0]
        if raw_seq == 0:
            return 2
        return raw_seq & ~1

    def read_live_sensor_state(self) -> dict:
        """Đọc an toàn 80 byte Plane 1 từ SHM (Seqlock) để đồng bộ state với server_tcp."""
        for _ in range(32):
            s1 = struct.unpack_from("<I", self.mm, 0)[0]
            if s1 & 1:
                time.sleep(0.0005)
                continue
            raw = self.mm[0:SHM_SENSOR_STRUCT.size]
            s2 = struct.unpack_from("<I", self.mm, 0)[0]
            if s1 == s2:
                fields = SHM_SENSOR_STRUCT.unpack(raw)
                return {
                    "temperature": float(fields[4]),
                    "air_humidity": float(fields[5]),
                    "soil_humidity": float(fields[6]),
                    "face_state": int(fields[7]),
                    "motor_state": int(fields[8]),
                    "auto_mode": int(fields[9]),
                    "sensor_epoch_ms": int(fields[10]),
                    "timestamp_str": fields[11].split(b"\x00", 1)[0].decode("utf-8", "replace"),
                }
        return {}

    def _pack_sensor(self, seq_val: int) -> bytes:
        ts_bytes = self.state["timestamp_str"].encode("utf-8")[:31].ljust(32, b"\x00")
        return SHM_SENSOR_STRUCT.pack(
            seq_val,
            SHM_MAGIC,
            SHM_VERSION,
            0,
            float(self.state["temperature"]),
            float(self.state["air_humidity"]),
            float(self.state["soil_humidity"]),
            int(self.state["face_state"]),
            int(self.state["motor_state"]),
            int(self.state["auto_mode"]),
            int(self.state["sensor_epoch_ms"]),
            ts_bytes,
        )

    def _pack_chart(self) -> bytes:
        date_bytes = self.state["chart_date"].encode("utf-8")[:31].ljust(32, b"\x00")
        vals = list(self.state["chart_values"][:MAX_CHART_POINTS])
        if len(vals) < MAX_CHART_POINTS:
            vals.extend([0.0] * (MAX_CHART_POINTS - len(vals)))

        ticks_bytes = b"".join(
            str(t).encode("ascii", errors="ignore")[:7].ljust(CHART_TICK_LEN, b"\x00")
            for t in (self.state["chart_ticks"][:CHART_X_TICKS] + [""] * CHART_X_TICKS)[:CHART_X_TICKS]
        )
        return SHM_CHART_STRUCT.pack(
            int(self.chart_seq),
            int(self.state["chart_type"]),
            int(self.state["chart_status"]),
            int(self.state["chart_count"]),
            float(self.state["chart_min"]),
            float(self.state["chart_max"]),
            date_bytes,
            *vals,
            ticks_bytes,
        )

    def flush_sensor(self) -> None:
        """Chỉ ghi Plane 1 (offset 0..79) — bảo toàn hoàn toàn dữ liệu Chart ở Plane 2."""
        base = self._next_even_base()
        seq_odd = (base + 1) & 0xFFFFFFFF
        seq_even = (base + 2) & 0xFFFFFFFF

        struct.pack_into("<I", self.mm, 0, seq_odd)
        packed = self._pack_sensor(seq_odd)
        self.mm[0:SHM_SENSOR_STRUCT.size] = packed
        struct.pack_into("<I", self.mm, 0, seq_even)
        self.mm.flush()

    def flush_chart(self) -> None:
        """Chỉ ghi Plane 2 (offset 80..663) — bảo toàn hoàn toàn Plane 1 của server_tcp."""
        base = self._next_even_base()
        seq_odd = (base + 1) & 0xFFFFFFFF
        seq_even = (base + 2) & 0xFFFFFFFF

        struct.pack_into("<I", self.mm, 0, seq_odd)
        packed = self._pack_chart()
        self.mm[SHM_CHART_OFFSET:SHM_TOTAL_SIZE] = packed
        struct.pack_into("<I", self.mm, 0, seq_even)
        self.mm.flush()

    def flush_all(self) -> None:
        """Khởi tạo toàn bộ 664 byte lần đầu lúc startup."""
        base = self._next_even_base()
        seq_odd = (base + 1) & 0xFFFFFFFF
        seq_even = (base + 2) & 0xFFFFFFFF

        struct.pack_into("<I", self.mm, 0, seq_odd)
        self.mm[0:SHM_SENSOR_STRUCT.size] = self._pack_sensor(seq_odd)
        self.mm[SHM_CHART_OFFSET:SHM_TOTAL_SIZE] = self._pack_chart()
        struct.pack_into("<I", self.mm, 0, seq_even)
        self.mm.flush()

    def flush(self) -> None:
        self.flush_sensor()

    def close(self) -> None:
        if self.mm:
            self.mm.close()
            self.mm = None
        if self.fd >= 0:
            os.close(self.fd)
            self.fd = -1


class DatabaseManager:
    def __init__(
        self,
        db_path: str,
        db_interval_sec: float = DEFAULT_DB_INTERVAL_SEC,
        tcp_host: str = DEFAULT_TCP_CTRL_HOST,
        tcp_port: int = DEFAULT_TCP_CTRL_PORT,
    ):
        os.makedirs(os.path.dirname(db_path), exist_ok=True)
        self.db_path = db_path
        self.db_interval_sec = max(0.0, float(db_interval_sec))
        self.tcp_host = tcp_host
        self.tcp_port = int(tcp_port)

        self.conn = sqlite3.connect(db_path, check_same_thread=False)
        self.conn.execute("PRAGMA journal_mode=WAL;")
        self.conn.execute("PRAGMA synchronous=NORMAL;")
        self.conn.execute("PRAGMA busy_timeout=5000;")
        self._init_schema()
        self._seed_if_empty()

        row_id = self.conn.execute("SELECT COALESCE(MAX(id), 0) FROM sensor_readings").fetchone()
        self.last_seen_id = int(row_id[0] or 0)
        self.last_db_insert_mono = 0.0

        self.shm = ShmWriter()
        self._sync_latest_to_shm()
        self._sync_system_state_to_db("INIT")

        # Khởi tạo đồng hồ throttle dựa vào độ tuổi dòng mới nhất trong DB
        latest_ts = str(self.shm.state["timestamp_str"])
        try:
            latest_dt = datetime.datetime.fromisoformat(latest_ts.replace(" ", "T")[:19])
            age_s = (datetime.datetime.now() - latest_dt).total_seconds()
            if 0.0 <= age_s < self.db_interval_sec:
                self.last_db_insert_mono = time.monotonic()
        except ValueError:
            pass

        # Tạo Unix DGRAM socket
        if os.path.exists(DB_SOCK_PATH):
            os.unlink(DB_SOCK_PATH)
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
        self.sock.bind(DB_SOCK_PATH)
        os.chmod(DB_SOCK_PATH, 0o666)
        self.sock.settimeout(0.5)

    def _init_schema(self) -> None:
        self.conn.executescript(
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
            CREATE INDEX IF NOT EXISTS idx_timestamp ON sensor_readings(timestamp);
            CREATE INDEX IF NOT EXISTS idx_created_at ON sensor_readings(created_at);

            CREATE TABLE IF NOT EXISTS watering_log (
                id               INTEGER PRIMARY KEY AUTOINCREMENT,
                start_time       TEXT    NOT NULL,
                end_time         TEXT,
                mode             TEXT    NOT NULL,
                trigger_humidity REAL
            );

            CREATE TABLE IF NOT EXISTS system_state (
                id            INTEGER PRIMARY KEY CHECK (id = 1),
                temperature   REAL    NOT NULL DEFAULT 27.5,
                air_humidity  REAL    NOT NULL DEFAULT 65.2,
                soil_humidity REAL    NOT NULL DEFAULT 42.0,
                face_state    INTEGER NOT NULL DEFAULT 1,
                motor_state   INTEGER NOT NULL DEFAULT 0,
                auto_mode     INTEGER NOT NULL DEFAULT 0,
                last_source   TEXT    NOT NULL DEFAULT 'INIT',
                updated_at    TEXT    NOT NULL
            );

            CREATE TABLE IF NOT EXISTS command_queue (
                id         INTEGER PRIMARY KEY AUTOINCREMENT,
                created_at TEXT    NOT NULL,
                source     TEXT    NOT NULL,
                cmd_type   TEXT    NOT NULL,
                payload    TEXT    NOT NULL,
                dispatched INTEGER NOT NULL DEFAULT 0
            );
            """
        )
        now_ts = datetime.datetime.now().strftime("%Y-%m-%dT%H:%M:%S")
        self.conn.execute(
            "INSERT OR IGNORE INTO system_state "
            "(id, temperature, air_humidity, soil_humidity, face_state, motor_state, auto_mode, last_source, updated_at) "
            "VALUES (1, 27.5, 65.2, 42.0, 1, 0, 0, 'INIT', ?)",
            (now_ts,),
        )
        self.conn.commit()

    def _seed_if_empty(self) -> None:
        cur = self.conn.execute("SELECT COUNT(*) FROM sensor_readings")
        if cur.fetchone()[0] > 0:
            return
        now = datetime.datetime.now()
        start = now.replace(hour=0, minute=0, second=0, microsecond=0)
        span_min = max(1, (now - start).seconds // 60)
        rows = []
        for i in range(24):
            t = start + datetime.timedelta(minutes=int((i * span_min) / 23))
            phase = i * (2.0 * math.pi / 24.0)
            temp = round(26.5 + 4.5 * math.sin(phase - 1.2), 1)
            air = round(68.0 - 8.0 * math.sin(phase - 1.2), 1)
            soil = round(45.0 - 0.6 * i + 3.0 * math.cos(phase), 1)
            face = compute_face_state(temp, soil)
            rows.append((t.strftime("%Y-%m-%dT%H:%M:%S"), temp, air, soil, face))
        self.conn.executemany(
            "INSERT INTO sensor_readings (timestamp, temperature, air_humidity, soil_humidity, face_state) "
            "VALUES (?, ?, ?, ?, ?)",
            rows,
        )
        self.conn.commit()

    def _sync_system_state_to_db(self, source: str) -> None:
        now_ts = datetime.datetime.now().strftime("%Y-%m-%dT%H:%M:%S")
        self.conn.execute(
            """
            INSERT INTO system_state
                (id, temperature, air_humidity, soil_humidity, face_state, motor_state, auto_mode, last_source, updated_at)
            VALUES (1, ?, ?, ?, ?, ?, ?, ?, ?)
            ON CONFLICT(id) DO UPDATE SET
                temperature   = excluded.temperature,
                air_humidity  = excluded.air_humidity,
                soil_humidity = excluded.soil_humidity,
                face_state    = excluded.face_state,
                motor_state   = excluded.motor_state,
                auto_mode     = excluded.auto_mode,
                last_source   = excluded.last_source,
                updated_at    = excluded.updated_at
            """,
            (
                float(self.shm.state["temperature"]),
                float(self.shm.state["air_humidity"]),
                float(self.shm.state["soil_humidity"]),
                int(self.shm.state["face_state"]),
                int(self.shm.state["motor_state"]),
                int(self.shm.state["auto_mode"]),
                source,
                now_ts,
            ),
        )
        self.conn.commit()

    def _sync_latest_to_shm(self) -> None:
        cur = self.conn.execute(
            "SELECT timestamp, temperature, air_humidity, soil_humidity, face_state "
            "FROM sensor_readings ORDER BY id DESC LIMIT 1"
        )
        row = cur.fetchone()
        if row:
            ts, temp, air, soil, face = row
            self.shm.state["temperature"] = float(temp)
            self.shm.state["air_humidity"] = float(air)
            self.shm.state["soil_humidity"] = float(soil)
            self.shm.state["face_state"] = int(face)
            self.shm.state["timestamp_str"] = str(ts)
            self.shm.state["sensor_epoch_ms"] = int(time.time() * 1000)

        st_row = self.conn.execute(
            "SELECT motor_state, auto_mode FROM system_state WHERE id = 1"
        ).fetchone()
        if st_row:
            self.shm.state["motor_state"] = int(st_row[0])
            self.shm.state["auto_mode"] = int(st_row[1])
        self.shm.flush_sensor()

    def notify_hmi(self, msg: str) -> None:
        if not os.path.exists(HMI_SOCK_PATH):
            return
        try:
            self.sock.sendto(msg.encode("ascii"), HMI_SOCK_PATH)
        except OSError:
            pass

    def forward_to_tcp_bridge(self, cmd_type: str, payload_dict: dict, source: str) -> bool:
        """Ghi command_queue và gửi JSON line non-blocking (timeout 150ms) tới server_tcp (127.0.0.1:9001)."""
        now_ts = datetime.datetime.now().strftime("%Y-%m-%dT%H:%M:%S")
        payload_json = json.dumps(payload_dict, ensure_ascii=False)
        cur = self.conn.execute(
            "INSERT INTO command_queue (created_at, source, cmd_type, payload, dispatched) "
            "VALUES (?, ?, ?, ?, 0)",
            (now_ts, source, cmd_type, payload_json),
        )
        cmd_id = int(cur.lastrowid or 0)
        self.conn.commit()

        sent = False
        try:
            with socket.create_connection((self.tcp_host, self.tcp_port), timeout=0.15) as cli:
                cli.settimeout(0.15)
                cli.sendall((payload_json + "\n").encode("utf-8"))
            sent = True
        except OSError:
            sent = False

        if sent and cmd_id > 0:
            self.conn.execute("UPDATE command_queue SET dispatched = 1 WHERE id = ?", (cmd_id,))
            self.conn.commit()
        return sent

    def _apply_pump_state_change(self, new_motor: Optional[int], new_auto: Optional[int], ts: str) -> None:
        if new_auto is not None:
            self.shm.state["auto_mode"] = 1 if int(new_auto) else 0
        if new_motor is not None:
            m_i = 1 if int(new_motor) else 0
            prev_m = int(self.shm.state["motor_state"])
            self.shm.state["motor_state"] = m_i
            mode_str = "AUTO" if int(self.shm.state["auto_mode"]) else "MANUAL"
            if m_i == 1 and prev_m == 0:
                self.conn.execute(
                    "INSERT INTO watering_log (start_time, mode, trigger_humidity) VALUES (?, ?, ?)",
                    (ts, mode_str, float(self.shm.state["soil_humidity"])),
                )
            elif m_i == 0 and prev_m == 1:
                self.conn.execute(
                    "UPDATE watering_log SET end_time = ? "
                    "WHERE id = (SELECT id FROM watering_log WHERE end_time IS NULL ORDER BY id DESC LIMIT 1)",
                    (ts,),
                )

    def handle_sensor_live(
        self,
        temp: float,
        air: float,
        soil: float,
        motor_state: Optional[int] = None,
        auto_mode: Optional[int] = None,
        persist: Optional[bool] = None,
        timestamp_str: Optional[str] = None,
        source: str = "TCP",
        shm_already_written: bool = False,
    ) -> Tuple[int, bool]:
        """Xử lý dữ liệu cảm biến real-time; chỉ INSERT SQLite mỗi 5 phút để bảo vệ Flash."""
        ts = timestamp_str or datetime.datetime.now().strftime("%Y-%m-%dT%H:%M:%S")
        face = compute_face_state(temp, soil)

        self.shm.state["temperature"] = temp
        self.shm.state["air_humidity"] = air
        self.shm.state["soil_humidity"] = soil
        self.shm.state["face_state"] = face
        self.shm.state["timestamp_str"] = ts
        self.shm.state["sensor_epoch_ms"] = int(time.time() * 1000)

        self._apply_pump_state_change(motor_state, auto_mode, ts)

        now_mono = time.monotonic()
        if persist is True:
            should_insert = True
        elif persist is False:
            should_insert = False
        else:
            should_insert = (self.last_db_insert_mono <= 0.0) or (
                (now_mono - self.last_db_insert_mono) >= self.db_interval_sec
            )

        if should_insert:
            cur = self.conn.execute(
                "INSERT INTO sensor_readings (timestamp, temperature, air_humidity, soil_humidity, face_state) "
                "VALUES (?, ?, ?, ?, ?)",
                (ts, temp, air, soil, face),
            )
            self.last_seen_id = max(self.last_seen_id, int(cur.lastrowid or 0))
            self.last_db_insert_mono = now_mono

        self._sync_system_state_to_db(source)
        if not shm_already_written:
            self.shm.flush_sensor()
            self.notify_hmi("SENSOR_UPD")
        return face, should_insert

    def insert_sensor(
        self,
        temp: float,
        air: float,
        soil: float,
        timestamp_str: Optional[str] = None,
        source: str = "TCP",
    ) -> None:
        """Ghi ép buộc ngay vào SQLite + SHM (dùng cho test case hoặc mốc 5 phút)."""
        self.handle_sensor_live(
            temp=temp,
            air=air,
            soil=soil,
            persist=True,
            timestamp_str=timestamp_str,
            source=source,
            shm_already_written=False,
        )

    def handle_chart_req(self, chart_type: int, range_mode: str, value: str = "") -> None:
        col_map = {
            CHART_TEMP: "temperature",
            CHART_AIR_HUM: "air_humidity",
            CHART_SOIL_HUM: "soil_humidity",
        }
        col = col_map.get(chart_type, "temperature")
        now = datetime.datetime.now()
        today_date = now.date()
        today_iso = today_date.isoformat()
        now_iso = now.strftime("%Y-%m-%dT%H:%M:%S")
        rmode = range_mode.upper().strip()

        is_multi_day = False
        if rmode == "TIME":
            hms = _normalize_hms(value or "00:00:00")
            start_iso = f"{today_iso}T{hms}"
            chart_date = f"{today_date.strftime('%d/%m')} {hms[:5]}-Nay"
            rows = self.conn.execute(
                f"SELECT timestamp, {col} FROM sensor_readings "
                "WHERE timestamp >= ? AND timestamp <= ? ORDER BY timestamp ASC, id ASC",
                (start_iso, now_iso),
            ).fetchall()
        elif rmode == "DAYS":
            is_multi_day = True
            try:
                n_days = int(value)
            except (TypeError, ValueError):
                n_days = 1
            n_days = max(1, min(30, n_days))
            start_day_dt = today_date - datetime.timedelta(days=n_days)
            start_day = start_day_dt.isoformat()
            start_iso = f"{start_day}T00:00:00"
            chart_date = f"{n_days}ng ({start_day_dt.strftime('%d/%m')})"
            rows = self.conn.execute(
                f"SELECT timestamp, {col} FROM sensor_readings "
                "WHERE timestamp >= ? AND timestamp <= ? ORDER BY timestamp ASC, id ASC",
                (start_iso, now_iso),
            ).fetchall()
        elif rmode == "TODAY" or not rmode:
            start_iso = f"{today_iso}T00:00:00"
            chart_date = f"{today_date.strftime('%d/%m')} 00:00-Nay"
            rows = self.conn.execute(
                f"SELECT timestamp, {col} FROM sensor_readings "
                "WHERE timestamp >= ? AND timestamp <= ? ORDER BY timestamp ASC, id ASC",
                (start_iso, now_iso),
            ).fetchall()
        else:
            date_iso = value if value else rmode
            chart_date = date_iso[:31]
            rows = self.conn.execute(
                f"SELECT timestamp, {col} FROM sensor_readings "
                "WHERE timestamp LIKE ? ORDER BY timestamp ASC, id ASC",
                (f"{date_iso}%",),
            ).fetchall()

        if not rows:
            self.shm.chart_seq += 1
            self.shm.state["chart_type"] = chart_type
            self.shm.state["chart_status"] = CHART_STATUS_ERROR
            self.shm.state["chart_count"] = 0
            self.shm.state["chart_min"] = 0.0
            self.shm.state["chart_max"] = 0.0
            self.shm.state["chart_date"] = chart_date
            self.shm.state["chart_values"] = [0.0] * MAX_CHART_POINTS
            self.shm.state["chart_ticks"] = ["--:--"] * CHART_X_TICKS
            self.shm.flush_chart()
            self.notify_hmi("CHART_ERR Khong co du lieu")
            return

        if len(rows) > MAX_CHART_POINTS:
            rows = [
                rows[round(i * (len(rows) - 1) / (MAX_CHART_POINTS - 1))]
                for i in range(MAX_CHART_POINTS)
            ]

        values = [float(r[1]) for r in rows]
        ticks = []
        for k in range(CHART_X_TICKS):
            idx = round((k * (len(rows) - 1)) / max(1, CHART_X_TICKS - 1))
            ts = str(rows[idx][0])
            if is_multi_day and len(ts) >= 10:
                ticks.append(f"{ts[8:10]}/{ts[5:7]}")
            else:
                ticks.append(ts[11:16] if len(ts) >= 16 else ts[:5])

        self.shm.chart_seq += 1
        self.shm.state["chart_type"] = chart_type
        self.shm.state["chart_status"] = CHART_STATUS_READY
        self.shm.state["chart_count"] = len(values)
        self.shm.state["chart_min"] = min(values)
        self.shm.state["chart_max"] = max(values)
        self.shm.state["chart_date"] = chart_date
        self.shm.state["chart_values"] = values
        self.shm.state["chart_ticks"] = ticks
        self.shm.flush_chart()
        self.notify_hmi(f"CHART_READY {chart_type}")

    def handle_motor_cmd(self, state: int, mode: str = "MANUAL", source: str = "HMI") -> None:
        now_ts = datetime.datetime.now().strftime("%Y-%m-%dT%H:%M:%S")
        mode_u = mode.upper() if mode else "MANUAL"
        auto_i = 1 if mode_u == "AUTO" else 0
        state_i = 1 if state else 0
        src_u = source.upper() if source else "HMI"

        self._apply_pump_state_change(state_i, auto_i, now_ts)
        self.conn.commit()
        self._sync_system_state_to_db(src_u)
        self.shm.flush_sensor()
        self.notify_hmi("SENSOR_UPD")

        if src_u != "TCP":
            self.forward_to_tcp_bridge(
                "SET_MOTOR",
                {
                    "cmd": "SET_MOTOR",
                    "motor_state": state_i,
                    "mode": mode_u,
                    "auto_mode": auto_i,
                    "source": src_u,
                    "timestamp": now_ts,
                },
                src_u,
            )

    def handle_mode_cmd(self, auto_mode: int, source: str = "HMI") -> None:
        now_ts = datetime.datetime.now().strftime("%Y-%m-%dT%H:%M:%S")
        auto_i = 1 if auto_mode else 0
        src_u = source.upper() if source else "HMI"

        self.shm.state["auto_mode"] = auto_i
        self._sync_system_state_to_db(src_u)
        self.shm.flush_sensor()
        self.notify_hmi("SENSOR_UPD")

        if src_u != "TCP":
            self.forward_to_tcp_bridge(
                "SET_MODE",
                {
                    "cmd": "SET_MODE",
                    "mode": "AUTO" if auto_i else "MANUAL",
                    "auto_mode": auto_i,
                    "source": src_u,
                    "timestamp": now_ts,
                },
                src_u,
            )

    def _reply(self, peer, payload: bytes) -> None:
        if peer:
            try:
                self.sock.sendto(payload, peer)
            except OSError:
                pass

    def _process_json(self, obj: dict, peer) -> None:
        action = str(obj.get("action", obj.get("cmd", ""))).lower().strip()
        source = str(obj.get("source", "TCP")).upper()

        if action in ("sensor_live", "sensor"):
            d = obj.get("sensors", obj.get("data", obj))
            temp = float(d.get("temperature", d.get("temp")))
            air = float(d.get("air_humidity", d.get("humidity", d.get("hum"))))
            soil = float(d.get("soil_humidity", d.get("soil_moisture", d.get("soil"))))
            motor = obj.get("motor_state", d.get("motor_state"))
            auto = obj.get("auto_mode", d.get("auto_mode"))
            persist = obj.get("persist")
            ts = obj.get("timestamp") or d.get("timestamp")
            shm_done = bool(obj.get("shm_already_written", False))
            face, inserted = self.handle_sensor_live(
                temp, air, soil, motor_state=motor, auto_mode=auto,
                persist=persist, timestamp_str=ts, source=source,
                shm_already_written=shm_done,
            )
            self._reply(peer, json.dumps({
                "status": "ok",
                "shm_updated": True,
                "db_inserted": inserted,
                "face_state": face,
            }).encode("utf-8"))
        elif action == "insert":
            d = obj.get("data", obj.get("sensors", obj))
            ts = obj.get("timestamp") or d.get("timestamp")
            self.insert_sensor(
                float(d.get("temperature", d.get("temp"))),
                float(d.get("air_humidity", d.get("humidity", d.get("hum")))),
                float(d.get("soil_humidity", d.get("soil_moisture", d.get("soil")))),
                timestamp_str=ts,
                source=source,
            )
            self._reply(peer, json.dumps({"status": "ok", "db_inserted": True}).encode("utf-8"))
        elif action == "motor":
            st = int(obj["state"])
            mode = str(obj.get("mode", "MANUAL"))
            self.handle_motor_cmd(st, mode, source=str(obj.get("source", "FLASK")))
            self._reply(peer, json.dumps({"status": "ok"}).encode("utf-8"))
        elif action == "mode":
            am = int(obj["auto_mode"])
            self.handle_mode_cmd(am, source=str(obj.get("source", "FLASK")))
            self._reply(peer, json.dumps({"status": "ok"}).encode("utf-8"))
        elif action == "chart":
            ctype = int(obj.get("type", 0))
            rmode = str(obj.get("range_mode", "TODAY"))
            val = str(obj.get("value", obj.get("date", "")))
            self.handle_chart_req(ctype, rmode, val)
            self._reply(peer, json.dumps({
                "status": "ok",
                "chart_seq": self.shm.chart_seq,
                "chart_status": int(self.shm.state["chart_status"]),
            }).encode("utf-8"))
        elif action == "db_resync":
            row = self.conn.execute("SELECT COALESCE(MAX(id), 0) FROM sensor_readings").fetchone()
            self.last_seen_id = int(row[0] or 0)
            self.last_db_insert_mono = time.monotonic()
            self._sync_latest_to_shm()
            self._sync_system_state_to_db("RESYNC")
            self.notify_hmi("SENSOR_UPD")
            self._reply(peer, json.dumps({"status": "ok"}).encode("utf-8"))
        elif action == "ping":
            self._reply(peer, json.dumps({"status": "ok", "msg": "PONG"}).encode("utf-8"))

    def process_message(self, msg: str, peer) -> None:
        raw = msg.strip()
        if not raw:
            return
        if raw.startswith("{"):
            try:
                obj = json.loads(raw)
                if isinstance(obj, dict):
                    self._process_json(obj, peer)
            except (ValueError, KeyError, TypeError) as exc:
                self._reply(peer, json.dumps({"status": "error", "msg": str(exc)}).encode("utf-8"))
            return

        parts = raw.split()
        cmd = parts[0].upper()

        if cmd == "CHART_REQ" and len(parts) >= 2:
            ctype = int(parts[1])
            if len(parts) >= 4:
                self.handle_chart_req(ctype, parts[2], parts[3])
            elif len(parts) == 3:
                arg = parts[2].upper()
                if arg == "TODAY":
                    self.handle_chart_req(ctype, "TODAY", "")
                elif ":" in parts[2]:
                    self.handle_chart_req(ctype, "TIME", parts[2])
                elif parts[2].isdigit():
                    self.handle_chart_req(ctype, "DAYS", parts[2])
                else:
                    self.handle_chart_req(ctype, "DATE", parts[2])
            else:
                self.handle_chart_req(ctype, "TODAY", "")
        elif cmd == "MOTOR_CMD" and len(parts) >= 2:
            st = int(parts[1])
            mode = parts[2] if len(parts) >= 3 else "MANUAL"
            src = parts[3] if len(parts) >= 4 else "HMI"
            self.handle_motor_cmd(st, mode, source=src)
        elif cmd == "MODE_CMD" and len(parts) >= 2:
            src = parts[2] if len(parts) >= 3 else "HMI"
            self.handle_mode_cmd(int(parts[1]), source=src)
        elif cmd == "SENSOR_LIVE" and len(parts) >= 4:
            t, a, s = float(parts[1]), float(parts[2]), float(parts[3])
            motor = int(parts[4]) if len(parts) >= 5 else None
            auto = int(parts[5]) if len(parts) >= 6 else None
            face, inserted = self.handle_sensor_live(t, a, s, motor_state=motor, auto_mode=auto, source="TCP")
            self._reply(peer, json.dumps({
                "status": "ok",
                "shm_updated": True,
                "db_inserted": inserted,
                "face_state": face,
            }).encode("utf-8"))
        elif cmd == "SENSOR_INSERT" and len(parts) >= 4:
            iso_ts = parts[4] if len(parts) >= 5 else None
            self.insert_sensor(float(parts[1]), float(parts[2]), float(parts[3]), timestamp_str=iso_ts)
            self._reply(peer, b"OK")
        elif cmd == "DB_RESYNC":
            row = self.conn.execute("SELECT COALESCE(MAX(id), 0) FROM sensor_readings").fetchone()
            self.last_seen_id = int(row[0] or 0)
            self.last_db_insert_mono = time.monotonic()
            self._sync_latest_to_shm()
            self._sync_system_state_to_db("RESYNC")
            self.notify_hmi("SENSOR_UPD")
            self._reply(peer, b"OK")
        elif cmd == "PING":
            self._reply(peer, b"PONG")

    def run(self) -> None:
        sd_notify("READY=1")
        print(
            f"[DB] Ready (Split-SHM): db={self.db_path}, interval={self.db_interval_sec:.0f}s, "
            f"tcp={self.tcp_host}:{self.tcp_port}, shm={SHM_PATH} ({SHM_TOTAL_SIZE}B), sock={DB_SOCK_PATH}",
            flush=True,
        )
        last_wd = time.monotonic()
        last_ext_check = last_wd
        while g_running:
            try:
                data, peer = self.sock.recvfrom(2048)
                self.process_message(data.decode("utf-8", errors="replace"), peer)
            except socket.timeout:
                pass
            except OSError:
                if not g_running:
                    break

            now = time.monotonic()
            if (now - last_ext_check) >= 1.0:
                last_ext_check = now
                try:
                    row = self.conn.execute("SELECT COALESCE(MAX(id), 0) FROM sensor_readings").fetchone()
                    max_id = int(row[0] or 0)
                    if max_id > self.last_seen_id:
                        self.last_seen_id = max_id
                        self._sync_latest_to_shm()
                        self._sync_system_state_to_db("EXT_SQL")
                        self.notify_hmi("SENSOR_UPD")
                except sqlite3.Error:
                    pass

            if (now - last_wd) >= 10.0:
                sd_notify("WATCHDOG=1")
                last_wd = now

    def close(self) -> None:
        sd_notify("STOPPING=1")
        try:
            self.sock.close()
        except OSError:
            pass
        if os.path.exists(DB_SOCK_PATH):
            try:
                os.unlink(DB_SOCK_PATH)
            except OSError:
                pass
        self.shm.close()
        self.conn.close()


def _sig_handler(_signum, _frame) -> None:
    global g_running
    g_running = False


def main() -> int:
    parser = argparse.ArgumentParser(description="CE224 SQLite + Shared Memory Manager")
    parser.add_argument("--db", default=DEFAULT_DB_PATH, help="Đường dẫn file SQLite")
    parser.add_argument(
        "--db-interval",
        type=float,
        default=DEFAULT_DB_INTERVAL_SEC,
        help="Chu kỳ tối thiểu ghi SENSOR_LIVE xuống SQLite (giây, mặc định 300s = 5 phút)",
    )
    parser.add_argument("--tcp-ctrl-host", default=DEFAULT_TCP_CTRL_HOST, help="IP tiến trình TCP")
    parser.add_argument("--tcp-ctrl-port", type=int, default=DEFAULT_TCP_CTRL_PORT, help="Port TCP lệnh")
    args = parser.parse_args()

    signal.signal(signal.SIGINT, _sig_handler)
    signal.signal(signal.SIGTERM, _sig_handler)

    mgr = DatabaseManager(
        args.db,
        db_interval_sec=args.db_interval,
        tcp_host=args.tcp_ctrl_host,
        tcp_port=args.tcp_ctrl_port,
    )
    try:
        mgr.run()
    finally:
        mgr.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
