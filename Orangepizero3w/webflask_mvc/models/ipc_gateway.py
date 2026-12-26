"""
================================================================================
FILE:        webflask_mvc/models/ipc_gateway.py
MODULE:      Cầu nối giao tiếp phần cứng IPC theo Strategy / Adapter & Factory Pattern
VAI TRÒ:     Trừu tượng hóa toàn bộ giao tiếp thời gian thực giữa tầng Web MVC và
             các tiến trình nền CE224 (`ce224_tcp_server`, `ce224_hmi`,
             `Database_manager.py`) thành 1 giao diện OOP thống nhất (`BaseIpcGateway`):
               1. `LinuxUnixIpcGateway` : Giao tiếp thật trên Orange Pi Zero 3W qua
                  `/run/ce224/live_state.json`, `/run/ce224/chart.bin`, `ctrl.sock`
                  (`AF_UNIX SOCK_STREAM`), `db.sock` và `hmi.sock` (`SOCK_DGRAM`).
               2. `SimulatedIpcGateway` : Mô phỏng sống động phần cứng ESP32/Bơm/LCD
                  khi chạy kiểm thử Postman trên Windows hoặc khi bật `--mock-ipc`,
                  giữ nguyên 100% bất biến an toàn (`SET_MOTOR` luôn ép `auto_mode=0`).
               3. `IpcGatewayFactory`   : Khởi tạo đúng lớp thực thi theo cấu hình & OS.

LỢI ÍCH KIẾN TRÚC OOP:
  - Tầng Controller chỉ làm việc với kiểu trừu tượng `BaseIpcGateway` (Đa hình —
    Polymorphism), hoàn toàn không có nhánh `if Windows / if Linux` rải rác trong route!
================================================================================
"""

from __future__ import annotations

from abc import ABC, abstractmethod
import datetime
import json
import os
import socket
import threading
import time
from typing import Any

from config import MvcConfig
from models.chart_blob_model import ChartBlobData, ChartBlobDecoder


# ==============================================================================
# HẰNG SỐ ÁNH XẠ TRẠNG THÁI BIỂU CẢM, MÃ LỖI & BITMASK (KHỚP 1:1 VỚI CODE C)
# ==============================================================================
FACE_META: dict[int, tuple[str, str]] = {
    0: ("SAD", "Khát nước (<30%)"),
    1: ("NORMAL", "Bình thường"),
    2: ("HAPPY", "Đủ nước (>60%)"),
    3: ("HOT", "Nóng (>35°C)"),
    4: ("FAULT", "Cảnh báo / Lỗi"),
}

FAULT_META: dict[int, str] = {
    0: "Bình thường",
    1: "Lỗi giá trị NaN / Inf",
    2: "Nhiệt độ ngoài dải [-10..80°C]",
    3: "Độ ẩm không khí ngoài dải [0..100%]",
    4: "Độ ẩm đất ngoài dải [0..100%]",
    5: "Nghi tuột dây / chập cảm biến đất",
    6: "Mất kết nối ESP32 (>15 giây)",
}

FLAG_SENSOR_VALID = 1 << 0
FLAG_SENSOR_FAULT = 1 << 1
FLAG_ESP_CONNECTED = 1 << 2
FLAG_CLOCK_VALID = 1 << 3

VALID_HMI_BUTTONS = frozenset({"UP", "DOWN", "OK", "ESC"})
CHART_TYPE_MAP = {"temperature": 0, "air_humidity": 1, "soil_humidity": 2}


def compute_face_state(temp: float, soil: float) -> int:
    """Tính mã biểu cảm (0..3) giống hệt logic `tcp/sensor_diag.c` & `Database_manager.py`."""
    if temp > 35.0:
        return 3  # HOT
    if soil < 30.0:
        return 0  # SAD
    if soil > 60.0:
        return 2  # HAPPY
    return 1      # NORMAL


def build_offline_live_state(
    face_label: str, fault_label: str, status: str, server_time: str
) -> dict[str, Any]:
    """Dựng bản ghi trạng thái fail-safe khi không đọc được `live_state.json`."""
    return {
        "available": False,
        "stale": True,
        "waiting_first": False,
        "esp_connected": False,
        "sensor_valid": False,
        "sensor_fault": True,
        "clock_valid": False,
        "temperature": None,
        "air_humidity": None,
        "soil_humidity": None,
        "face_state": 4,
        "face_key": "FAULT",
        "face_label": face_label,
        "motor_state": 0,
        "auto_mode": 0,
        "sensor_flags": 0,
        "fault_code": 6,
        "fault_label": fault_label,
        "esp_rx_count": 0,
        "age_sec": None,
        "timestamp": "",
        "status": status,
        "server_time": server_time,
    }


# ==============================================================================
# LỚP TRỪU TƯỢNG GỐC CHO TẦNG GIAO TIẾP IPC (STRATEGY / ADAPTER INTERFACE)
# ==============================================================================
class BaseIpcGateway(ABC):
    """Giao diện trừu tượng thống nhất cho mọi bộ điều phối giao tiếp phần cứng CE224."""

    @property
    @abstractmethod
    def mode_name(self) -> str:
        """Tên chế độ vận hành hiện tại (`'unix'` trên Orange Pi hoặc `'mock'` mô phỏng)."""
        raise NotImplementedError

    @abstractmethod
    def read_live_state(self) -> dict[str, Any]:
        """Đọc telemetry thời gian thực ~2s kèm phát hiện mất kết nối ESP32 (>15s)."""
        raise NotImplementedError

    @abstractmethod
    def ping_ctrl(self, timeout_sec: float = 0.8) -> tuple[bool, float]:
        """Kiểm tra sống kênh điều khiển `ctrl.sock` và trả về `(ctrl_ok, latency_ms)`."""
        raise NotImplementedError

    @abstractmethod
    def send_ctrl_cmd(
        self, cmd_obj: dict[str, Any], timeout_sec: float | None = None
    ) -> tuple[bool, dict[str, Any] | str, float]:
        """Gửi lệnh điều khiển trực tiếp (`SET_MODE`, `SET_MOTOR`, `PING`) và nhận JSON ACK."""
        raise NotImplementedError

    @abstractmethod
    def send_hmi_button(self, button: str) -> tuple[bool, str]:
        """Bơm phím ảo 4 nút (`UP`/`DOWN`/`OK`/`ESC`) tới màn hình LCD vật lý."""
        raise NotImplementedError

    @abstractmethod
    def send_db_chart_sync(
        self, metric: str, range_mode: str, value: str, timeout_sec: float = 2.0
    ) -> tuple[bool, dict[str, Any] | str, float]:
        """Gửi yêu cầu `CHART_REQ` tới `Database_manager.py` để tái tạo `chart.bin`."""
        raise NotImplementedError

    @abstractmethod
    def read_chart_blob(self) -> ChartBlobData:
        """Đọc và giải mã tệp biểu đồ nhị phân 600 byte (`chart.bin` + CRC32)."""
        raise NotImplementedError


# ==============================================================================
# THỰC THI 1: CẦU NỐI UNIX DOMAIN SOCKET THẬT TRÊN ORANGE PI ZERO 3W (LINUX)
# ==============================================================================
class LinuxUnixIpcGateway(BaseIpcGateway):
    """
    Cầu nối IPC thực tế trên Orange Pi Zero 3W — bảo toàn 100% logic của `web_flask/ipc_bridge.py`:
      - Đọc nguyên tử `/run/ce224/live_state.json` (Zero Flash Wear) + phát hiện `stale > 15s`
        bằng đồng hồ đơn điệu `time.monotonic_ns()` miễn nhiễm bước nhảy NTP.
      - Gửi lệnh `SET_MODE` / `SET_MOTOR` / `PING` qua `AF_UNIX SOCK_STREAM` (`/run/ce224/ctrl.sock`).
      - Bơm phím ảo LCD qua `AF_UNIX SOCK_DGRAM` (`/run/ce224/hmi.sock`).
      - Đồng bộ biểu đồ LCD qua `/run/ce224/db.sock` và giải mã `/run/ce224/chart.bin`.
    """

    def __init__(self, cfg: MvcConfig):
        self._cfg = cfg

    @property
    def mode_name(self) -> str:
        return "unix"

    def read_live_state(self) -> dict[str, Any]:
        server_time = datetime.datetime.now().strftime("%Y-%m-%dT%H:%M:%S")
        path = self._cfg.live_json_path
        if not path or not os.path.exists(path):
            return build_offline_live_state(
                "Chưa có dữ liệu từ ce224-tcp",
                "Không tìm thấy /run/ce224/live_state.json",
                "TCP_GATEWAY_OFFLINE",
                server_time,
            )

        try:
            with open(path, "r", encoding="utf-8") as fh:
                raw = json.load(fh)
        except (OSError, ValueError):
            return build_offline_live_state(
                "Lỗi đọc live_state.json",
                "Không thể giải mã JSON trạng thái",
                "READ_ERROR",
                server_time,
            )

        rx_count = int(raw.get("esp_rx_count", 0))
        flags = int(raw.get("sensor_flags", 0))
        fault_code = int(raw.get("fault_code", 0))
        esp_connected = bool(raw.get("esp_connected", (flags & FLAG_ESP_CONNECTED) != 0))
        sensor_valid = bool(raw.get("sensor_valid", (flags & FLAG_SENSOR_VALID) != 0))
        sensor_fault = (flags & FLAG_SENSOR_FAULT) != 0 or fault_code != 0
        clock_valid = (flags & FLAG_CLOCK_VALID) != 0
        waiting_first = rx_count == 0

        # Dùng CLOCK_MONOTONIC để chống nhảy giờ NTP khi tính tuổi gói tin ESP32
        now_mono_ms = time.monotonic_ns() // 1_000_000
        sensor_mono_ms = int(raw.get("sensor_mono_ms", 0))
        now_epoch_ms = int(time.time() * 1000)
        sensor_epoch_ms = int(raw.get("sensor_epoch_ms", 0))

        age_sec: float | None = None
        if sensor_epoch_ms > 0 and now_epoch_ms >= sensor_epoch_ms:
            age_sec = round((now_epoch_ms - sensor_epoch_ms) / 1000.0, 1)
        elif sensor_mono_ms > 0 and now_mono_ms >= sensor_mono_ms:
            age_sec = round((now_mono_ms - sensor_mono_ms) / 1000.0, 1)

        mono_stale = (
            rx_count > 0
            and sensor_mono_ms > 0
            and now_mono_ms >= sensor_mono_ms
            and (now_mono_ms - sensor_mono_ms) > self._cfg.esp_stale_ms
        )
        stale = (not waiting_first) and ((not esp_connected) or mono_stale)

        face_state = int(raw.get("face_state", 1))
        if stale:
            face_state = 4
            fault_code = 6 if fault_code == 0 else fault_code
            esp_connected = False
        face_key, default_face_label = FACE_META.get(face_state, ("NORMAL", "Bình thường"))

        if stale:
            face_label = "Mất kết nối ESP32"
        elif waiting_first:
            face_label = "Đang chờ gói đầu tiên từ ESP32..."
        elif sensor_fault and raw.get("status"):
            face_label = str(raw["status"])
        else:
            face_label = default_face_label

        return {
            "available": True,
            "stale": stale,
            "waiting_first": waiting_first,
            "esp_connected": esp_connected,
            "sensor_valid": sensor_valid,
            "sensor_fault": sensor_fault or stale,
            "clock_valid": clock_valid,
            "temperature": round(float(raw.get("temperature", 0.0)), 2),
            "air_humidity": round(float(raw.get("air_humidity", 0.0)), 2),
            "soil_humidity": round(float(raw.get("soil_humidity", 0.0)), 2),
            "face_state": face_state,
            "face_key": face_key,
            "face_label": face_label,
            "motor_state": 1 if int(raw.get("motor_state", 0)) else 0,
            "auto_mode": 1 if int(raw.get("auto_mode", 0)) else 0,
            "sensor_flags": flags,
            "fault_code": fault_code,
            "fault_label": FAULT_META.get(fault_code, str(raw.get("status", "Lỗi cảm biến"))),
            "esp_rx_count": rx_count,
            "age_sec": age_sec,
            "timestamp": str(raw.get("timestamp", "")),
            "status": str(raw.get("status", "")),
            "server_time": server_time,
            "ipc_mode": self.mode_name,
        }

    @staticmethod
    def _unix_stream_rpc(
        sock_path: str, payload: bytes, timeout_sec: float = 1.5
    ) -> tuple[bool, dict[str, Any] | str, float]:
        """RPC qua `AF_UNIX SOCK_STREAM` có giới hạn nhận 4 KiB và đóng FD tức thì."""
        if not hasattr(socket, "AF_UNIX"):
            return False, "AF_UNIX sockets are not supported on this OS", 0.0
        t0 = time.perf_counter()
        try:
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
                sock.settimeout(timeout_sec)
                sock.connect(sock_path)
                sock.sendall(payload)
                chunks: list[bytes] = []
                while True:
                    chunk = sock.recv(1024)
                    if not chunk:
                        break
                    chunks.append(chunk)
                    if b"\n" in chunk or sum(len(c) for c in chunks) >= 4096:
                        break
            elapsed_ms = round((time.perf_counter() - t0) * 1000.0, 2)
            raw_text = b"".join(chunks).decode("utf-8", errors="replace").strip()
            if not raw_text:
                return False, "Empty response from IPC service", elapsed_ms
            parsed = json.loads(raw_text.splitlines()[0])
            if parsed.get("status") != "ok":
                return False, str(parsed.get("msg", "IPC command rejected")), elapsed_ms
            return True, parsed, elapsed_ms
        except (OSError, ValueError, json.JSONDecodeError) as exc:
            elapsed_ms = round((time.perf_counter() - t0) * 1000.0, 2)
            return False, str(exc), elapsed_ms

    def send_ctrl_cmd(
        self, cmd_obj: dict[str, Any], timeout_sec: float | None = None
    ) -> tuple[bool, dict[str, Any] | str, float]:
        line = (json.dumps(cmd_obj, separators=(",", ":")) + "\n").encode("utf-8")
        return self._unix_stream_rpc(
            self._cfg.ctrl_sock_path,
            line,
            timeout_sec=timeout_sec if timeout_sec is not None else self._cfg.ctrl_timeout_sec,
        )

    def ping_ctrl(self, timeout_sec: float = 0.8) -> tuple[bool, float]:
        ok, _resp, ms = self.send_ctrl_cmd({"cmd": "PING"}, timeout_sec=timeout_sec)
        return ok, ms

    def send_hmi_button(self, button: str) -> tuple[bool, str]:
        btn = button.strip().upper()
        if btn not in VALID_HMI_BUTTONS:
            return False, f"Invalid button: {button}"
        if not hasattr(socket, "AF_UNIX"):
            return False, "AF_UNIX sockets are not supported on this OS"
        if not os.path.exists(self._cfg.hmi_sock_path):
            return False, "ce224-hmi socket is not active"
        try:
            with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as sock:
                sock.settimeout(0.5)
                sock.sendto(f"BTN {btn}".encode("ascii"), self._cfg.hmi_sock_path)
            return True, f"BTN {btn}"
        except OSError as exc:
            return False, str(exc)

    def send_db_chart_sync(
        self, metric: str, range_mode: str, value: str, timeout_sec: float = 2.0
    ) -> tuple[bool, dict[str, Any] | str, float]:
        chart_type = CHART_TYPE_MAP.get(metric)
        if chart_type is None:
            return False, "Metric must be temperature, air_humidity, or soil_humidity", 0.0
        rm = range_mode.strip().upper()
        if rm not in ("TIME", "DAYS"):
            return False, "range_mode must be TIME or DAYS", 0.0
        line = f"CHART_REQ {chart_type} {rm} {value.strip()}\n".encode("ascii")
        return self._unix_stream_rpc(self._cfg.db_sock_path, line, timeout_sec=timeout_sec)

    def read_chart_blob(self) -> ChartBlobData:
        return ChartBlobDecoder.decode_file(self._cfg.chart_bin_path)


# ==============================================================================
# THỰC THI 2: BỘ MÔ PHỎNG IPC CHO WINDOWS / DEMO POSTMAN (KHÔNG CẦN PHẦN CỨNG)
# ==============================================================================
class SimulatedIpcGateway(BaseIpcGateway):
    """
    Cầu nối IPC mô phỏng nội bộ (thread-safe) dành cho phát triển và demo Postman
    trên Windows khi không cắm bo mạch Orange Pi / ESP32 vật lý.

    Hành vi trung thực với phần cứng thật:
      - Giữ trạng thái sống của `temperature`, `air_humidity`, `soil_humidity`,
        `auto_mode`, `motor_state`, bộ đếm gói `esp_rx_count` và bộ đệm `chart.bin`
        đúng chuẩn nhị phân 600 byte + IEEE 802.3 CRC32.
      - Đọc điểm đo mới nhất từ `SensorDatabaseRepository` (nếu có) để đồng bộ
        chính xác với bảng `sensor_readings` trong SQLite.
      - Thực thi đầy đủ bất biến an toàn: `SET_MOTOR` luôn ép `auto_mode = 0`.
    """

    def __init__(self, cfg: MvcConfig, sensor_repo: Any = None):
        self._cfg = cfg
        self._sensor_repo = sensor_repo
        self._lock = threading.Lock()
        self._auto_mode = 1
        self._motor_state = 0
        self._esp_connected = True
        self._temperature = 28.4
        self._air_humidity = 65.2
        self._soil_humidity = 46.8
        self._rx_count = 128
        self._chart_seq = 1
        self._last_chart_bytes: bytes = b""
        self.received_commands: list[dict[str, Any]] = []
        self.received_buttons: list[str] = []
        self._refresh_initial_chart_blob()

    @property
    def mode_name(self) -> str:
        return "mock"

    def _refresh_initial_chart_blob(self) -> None:
        """Khởi tạo sẵn khối nhị phân 600B `chart.bin` trong RAM từ dữ liệu SQLite (nếu có)."""
        values = [42.0, 44.5, 46.0, 48.2, 45.1, 41.8, 38.4, 35.0, 49.5, 55.2, 51.0, 46.8]
        ticks = ["00:00", "04:00", "08:00", "12:00", "16:00", "20:00"]
        label = f"Mô phỏng ({datetime.datetime.now().strftime('%d/%m')})"
        if self._sensor_repo is not None:
            try:
                chart = self._sensor_repo.get_charts(
                    metric="soil_humidity", range_mode="DAYS", days=1, max_points=60
                )
                if chart.get("values"):
                    values = [float(v) for v in chart["values"]]
                    ts_list = chart.get("timestamps", [])
                    ticks = self._build_six_ticks(ts_list)
                    label = str(chart.get("rangeLabel", label))[:31]
            except (FileNotFoundError, ValueError):
                pass
        self._last_chart_bytes = ChartBlobDecoder.pack(
            chart_seq=self._chart_seq,
            chart_type=CHART_TYPE_MAP["soil_humidity"],
            chart_status=2,
            chart_date=label,
            values=values,
            x_ticks=ticks,
        )

    @staticmethod
    def _build_six_ticks(timestamps: list[str]) -> list[str]:
        """Rút trích 6 mốc nhãn trục X ngắn gọn (`HH:MM`) giống `Database_manager.py`."""
        if not timestamps:
            return ["", "", "", "", "", ""]
        n = len(timestamps)
        out: list[str] = []
        for idx in range(6):
            pos = min(n - 1, int(round(idx * (n - 1) / 5.0)))
            ts = timestamps[pos]
            out.append(ts[11:16] if len(ts) >= 16 else ts[:7])
        return out

    def read_live_state(self) -> dict[str, Any]:
        now = datetime.datetime.now()
        now_iso = now.strftime("%Y-%m-%dT%H:%M:%S")
        with self._lock:
            self._rx_count += 1
            # Nếu bơm đang bật ở chế độ mô phỏng -> độ ẩm đất tăng nhẹ phản hồi trực quan khi test Postman
            if self._motor_state == 1:
                self._soil_humidity = min(85.0, round(self._soil_humidity + 1.2, 2))
            face_state = compute_face_state(self._temperature, self._soil_humidity)
            face_key, face_label = FACE_META.get(face_state, ("NORMAL", "Bình thường"))
            flags = FLAG_SENSOR_VALID | FLAG_CLOCK_VALID | (FLAG_ESP_CONNECTED if self._esp_connected else 0)
            return {
                "available": True,
                "stale": not self._esp_connected,
                "waiting_first": False,
                "esp_connected": self._esp_connected,
                "sensor_valid": True,
                "sensor_fault": not self._esp_connected,
                "clock_valid": True,
                "temperature": self._temperature,
                "air_humidity": self._air_humidity,
                "soil_humidity": self._soil_humidity,
                "face_state": 4 if not self._esp_connected else face_state,
                "face_key": "FAULT" if not self._esp_connected else face_key,
                "face_label": "Mất kết nối ESP32" if not self._esp_connected else face_label,
                "motor_state": self._motor_state,
                "auto_mode": self._auto_mode,
                "sensor_flags": flags,
                "fault_code": 6 if not self._esp_connected else 0,
                "fault_label": FAULT_META[6 if not self._esp_connected else 0],
                "esp_rx_count": self._rx_count,
                "age_sec": 0.4,
                "timestamp": now_iso,
                "status": "OK_SIMULATED",
                "server_time": now_iso,
                "ipc_mode": self.mode_name,
            }

    def ping_ctrl(self, timeout_sec: float = 0.8) -> tuple[bool, float]:
        ok, _resp, ms = self.send_ctrl_cmd({"cmd": "PING"}, timeout_sec=timeout_sec)
        return ok, ms

    def send_ctrl_cmd(
        self, cmd_obj: dict[str, Any], timeout_sec: float | None = None
    ) -> tuple[bool, dict[str, Any] | str, float]:
        t0 = time.perf_counter()
        cmd = str(cmd_obj.get("cmd", "")).upper()
        with self._lock:
            self.received_commands.append(dict(cmd_obj))
            if cmd == "PING":
                resp = {"status": "ok", "msg": "PONG", "ipc_mode": self.mode_name}
            elif cmd == "SET_MODE":
                self._auto_mode = 1 if int(cmd_obj.get("auto_mode", 0)) else 0
                resp = {
                    "status": "ok",
                    "cmd": "SET_MODE",
                    "auto_mode": self._auto_mode,
                    "motor_state": self._motor_state,
                    "esp_connected": self._esp_connected,
                }
            elif cmd == "SET_MOTOR":
                # Bất biến an toàn khớp server_tcp.c: SET_MOTOR áp dụng cả auto_mode truyền kèm
                self._auto_mode = 1 if int(cmd_obj.get("auto_mode", 0)) else 0
                self._motor_state = 1 if int(cmd_obj.get("motor_state", 0)) else 0
                resp = {
                    "status": "ok",
                    "cmd": "SET_MOTOR",
                    "auto_mode": self._auto_mode,
                    "motor_state": self._motor_state,
                    "esp_connected": self._esp_connected,
                }
            else:
                elapsed_ms = round((time.perf_counter() - t0) * 1000.0, 2)
                return False, f"Unknown ctrl command: {cmd}", elapsed_ms
        elapsed_ms = round((time.perf_counter() - t0) * 1000.0, 2)
        return True, resp, elapsed_ms

    def send_hmi_button(self, button: str) -> tuple[bool, str]:
        btn = button.strip().upper()
        if btn not in VALID_HMI_BUTTONS:
            return False, f"Invalid button: {button}"
        with self._lock:
            self.received_buttons.append(f"BTN {btn}")
        return True, f"BTN {btn}"

    def send_db_chart_sync(
        self, metric: str, range_mode: str, value: str, timeout_sec: float = 2.0
    ) -> tuple[bool, dict[str, Any] | str, float]:
        t0 = time.perf_counter()
        chart_type = CHART_TYPE_MAP.get(metric)
        if chart_type is None:
            return False, "Metric must be temperature, air_humidity, or soil_humidity", 0.0
        rm = range_mode.strip().upper()
        if rm not in ("TIME", "DAYS"):
            return False, "range_mode must be TIME or DAYS", 0.0

        values: list[float] = []
        ticks = ["00:00", "04:00", "08:00", "12:00", "16:00", "20:00"]
        label = f"{metric} ({rm} {value})"[:31]
        if self._sensor_repo is not None:
            try:
                days_val = int(value) if rm == "DAYS" and value.isdigit() else 1
                start_t = value if rm == "TIME" else "00:00:00"
                chart = self._sensor_repo.get_charts(
                    metric=metric,
                    range_mode=rm,
                    start_time=start_t,
                    days=days_val,
                    max_points=120,
                )
                values = [float(v) for v in chart.get("values", [])]
                ticks = self._build_six_ticks(chart.get("timestamps", []))
                label = str(chart.get("rangeLabel", label))[:31]
            except (FileNotFoundError, ValueError):
                pass
        if not values:
            values = [26.0, 27.1, 28.4, 29.0, 27.8, 26.9]

        with self._lock:
            self._chart_seq += 1
            self._last_chart_bytes = ChartBlobDecoder.pack(
                chart_seq=self._chart_seq,
                chart_type=chart_type,
                chart_status=2,
                chart_date=label,
                values=values,
                x_ticks=ticks,
            )
            seq = self._chart_seq

        elapsed_ms = round((time.perf_counter() - t0) * 1000.0, 2)
        return (
            True,
            {
                "status": "ok",
                "chart_seq": seq,
                "chart_type": chart_type,
                "metric": metric,
                "range_mode": rm,
                "value": value.strip(),
                "count": len(values),
                "ipc_mode": self.mode_name,
            },
            elapsed_ms,
        )

    def read_chart_blob(self) -> ChartBlobData:
        with self._lock:
            raw = self._last_chart_bytes
        return ChartBlobDecoder.decode_bytes(raw)


# ==============================================================================
# FACTORY METHOD: CHỌN ĐÚNG GATEWAY IPC THEO CẤU HÌNH & NỀN TẢNG HỆ ĐIỀU HÀNH
# ==============================================================================
class IpcGatewayFactory:
    """Mẫu thiết kế Factory Method tạo đối tượng `BaseIpcGateway` phù hợp với môi trường."""

    @staticmethod
    def create(cfg: MvcConfig, sensor_repo: Any = None) -> BaseIpcGateway:
        resolved_mode = cfg.resolve_ipc_mode()
        if resolved_mode == "unix":
            return LinuxUnixIpcGateway(cfg)
        return SimulatedIpcGateway(cfg, sensor_repo=sensor_repo)
