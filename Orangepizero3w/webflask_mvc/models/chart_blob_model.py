"""
================================================================================
FILE:        webflask_mvc/models/chart_blob_model.py
MODULE:      Giải mã & Đóng gói tệp biểu đồ nhị phân 600 byte (`/run/ce224/chart.bin`)
VAI TRÒ:     Đọc trực tiếp khối dữ liệu biểu đồ mà `Database_manager.py` đã tổng hợp
             cho màn hình LCD LVGL (`ce224_hmi`), kiểm tra toàn vẹn Magic `"CHRT"`
             và mã kiểm tra IEEE 802.3 CRC32, chuyển thành thực thể OOP `ChartBlobData`
             để cung cấp cho cả JSON API (`/api/hmi/chart-bin`) lẫn API vẽ ảnh biểu
             đồ (`/api/charts/image?source=chart_bin`).

HỢP ĐỒNG ABI NHỊ PHÂN 600 BYTE (KHỚP 100% `hmi_lvgl/inc/ce224_ipc.h`):
  - Offset   0..23  (24 B): `<6I`   = magic, version, chart_seq, chart_type, chart_status, chart_count
  - Offset  24..31  ( 8 B): `<2f`   = chart_min (float32), chart_max (float32)
  - Offset  32..63  (32 B): `32s`   = chart_date (UTF-8 tối đa 31 byte + NUL)
  - Offset  64..543 (480B): `120f`  = chart_values[120] (mảng 120 điểm đo float32)
  - Offset 544..591 (48 B): `48s`   = chart_x_ticks[6][8] (6 nhãn trục X x 8 byte)
  - Offset 592..599 ( 8 B): `<2I`   = crc32 (IEEE 802.3 của byte 0..591), reserved (0)
  => Tổng cộng đúng 600 bytes (Little-Endian, không padding ngầm).
================================================================================
"""

from __future__ import annotations

import os
import struct
from typing import Any
import zlib

from models.base_model import BaseEntity


# Hằng số giao thức ABI khớp nhị phân 1:1 với Database_manager.py và ce224_ipc.h
CHART_MAGIC = 0x43485254          # ASCII "CHRT"
CHART_VERSION = 2                 # Phiên bản cấu trúc v2 có CRC32
MAX_CHART_POINTS = 120            # Tối đa 120 mẫu trên màn hình LCD 320x240
CHART_X_TICKS = 6                 # Đúng 6 mốc nhãn dọc trục X
CHART_TICK_LEN = 8                # Mỗi nhãn dài 8 byte (7 ký tự + NUL)

# Cấu trúc struct.Struct biên dịch sẵn (tối ưu tốc độ unpack/pack)
CHART_PREFIX_STRUCT = struct.Struct("<6I 2f 32s 120f 48s")
CHART_TRAILER_STRUCT = struct.Struct("<2I")
CHART_TOTAL_SIZE = CHART_PREFIX_STRUCT.size + CHART_TRAILER_STRUCT.size
assert CHART_TOTAL_SIZE == 600, f"Chart blob ABI mismatch: {CHART_TOTAL_SIZE}"

# Ánh xạ mã nguyên chart_type -> (tên metric, nhãn tiếng Việt, đơn vị)
CHART_TYPE_META: dict[int, tuple[str, str, str]] = {
    0: ("temperature", "Nhiệt độ", "°C"),
    1: ("air_humidity", "Độ ẩm không khí", "%"),
    2: ("soil_humidity", "Độ ẩm đất", "%"),
}

# Ánh xạ mã trạng thái chart_status -> tên trạng thái
CHART_STATUS_META: dict[int, str] = {
    0: "IDLE",
    1: "LOADING",
    2: "READY",
    3: "ERROR",
}


class ChartBlobData(BaseEntity):
    """
    Thực thể OOP biểu diễn nội dung đã giải mã và kiểm chứng CRC32 từ `chart.bin`.

    Cung cấp cả phương thức `to_dict()` (cho JSON View) và bộ dữ liệu chuẩn hóa
    để `ChartSvgView` vẽ trực tiếp biểu đồ ảnh giống hệt biểu đồ trên LCD.
    """

    def __init__(
        self,
        *,
        chart_seq: int,
        chart_type: int,
        chart_status: int,
        chart_count: int,
        chart_min: float,
        chart_max: float,
        chart_date: str,
        values: list[float],
        x_ticks: list[str],
        crc32: int,
        crc_valid: bool = True,
    ):
        self.chart_seq = int(chart_seq)
        self.chart_type = int(chart_type)
        self.chart_status = int(chart_status)
        self.chart_count = int(chart_count)
        self.chart_min = round(float(chart_min), 2)
        self.chart_max = round(float(chart_max), 2)
        self.chart_date = chart_date
        self.values = [round(float(v), 2) for v in values]
        self.x_ticks = list(x_ticks)
        self.crc32 = int(crc32)
        self.crc_valid = bool(crc_valid)

    @property
    def metric_info(self) -> tuple[str, str, str]:
        """Trả về bộ `(metric_key, nhãn_tiếng_Việt, đơn_vị)` tương ứng `chart_type`."""
        return CHART_TYPE_META.get(self.chart_type, ("soil_humidity", "Độ ẩm đất", "%"))

    def to_dict(self) -> dict[str, Any]:
        """Tuần tự hóa thực thể biểu đồ nhị phân sang JSON thân thiện với Postman/client."""
        metric, label, unit = self.metric_info
        avg_val = round(sum(self.values) / len(self.values), 2) if self.values else None
        last_val = self.values[-1] if self.values else None
        return {
            "source": "chart_bin",
            "abi_bytes": CHART_TOTAL_SIZE,
            "chart_seq": self.chart_seq,
            "chart_type": self.chart_type,
            "metric": metric,
            "label": label,
            "unit": unit,
            "chart_status": CHART_STATUS_META.get(self.chart_status, "UNKNOWN"),
            "count": self.chart_count,
            "rangeLabel": self.chart_date,
            "values": self.values,
            "x_ticks": self.x_ticks,
            "stats": {
                "min": self.chart_min if self.values else None,
                "max": self.chart_max if self.values else None,
                "avg": avg_val,
                "last": last_val,
            },
            "crc32": f"0x{self.crc32:08X}",
            "crc_valid": self.crc_valid,
        }


class ChartBlobDecoder:
    """
    Lớp tiện ích OOP đóng gói và giải mã tệp nhị phân 600 byte `/run/ce224/chart.bin`.

    Kiểm tra đầy đủ 4 điều kiện an toàn khi giải mã:
      1. Đúng kích thước 600 byte.
      2. Khớp chữ ký đầu tệp `magic == 0x43485254` ("CHRT") và `version == 2`.
      3. Khớp checksum `zlib.crc32(prefix) & 0xFFFFFFFF == crc32` (chống đọc dữ liệu hỏng).
      4. Kẹp chỉ số `chart_count` an toàn trong `[0..120]`.
    """

    @staticmethod
    def pack(
        *,
        chart_seq: int,
        chart_type: int,
        chart_status: int,
        chart_date: str,
        values: list[float],
        x_ticks: list[str],
    ) -> bytes:
        """Đóng gói dữ liệu biểu đồ thành khối 600 byte + CRC32 khớp `Database_manager.py`."""
        valid_vals = [float(v) for v in values[:MAX_CHART_POINTS]]
        count = len(valid_vals)
        chart_min = min(valid_vals) if valid_vals else 0.0
        chart_max = max(valid_vals) if valid_vals else 0.0

        padded_vals = valid_vals + [0.0] * (MAX_CHART_POINTS - count)
        date_bytes = chart_date.encode("utf-8")[:31].ljust(32, b"\x00")
        ticks_padded = (list(x_ticks[:CHART_X_TICKS]) + [""] * CHART_X_TICKS)[:CHART_X_TICKS]
        ticks_bytes = b"".join(
            str(t).encode("ascii", errors="ignore")[:7].ljust(CHART_TICK_LEN, b"\x00")
            for t in ticks_padded
        )
        prefix = CHART_PREFIX_STRUCT.pack(
            CHART_MAGIC,
            CHART_VERSION,
            int(chart_seq),
            int(chart_type),
            int(chart_status),
            int(count),
            float(chart_min),
            float(chart_max),
            date_bytes,
            *padded_vals,
            ticks_bytes,
        )
        crc = zlib.crc32(prefix) & 0xFFFFFFFF
        return prefix + CHART_TRAILER_STRUCT.pack(crc, 0)

    @staticmethod
    def decode_bytes(raw: bytes) -> ChartBlobData:
        """Giải mã khối 600 byte và ném `ValueError` nếu sai kích thước, sai Magic hoặc sai CRC32."""
        if len(raw) != CHART_TOTAL_SIZE:
            raise ValueError(f"Tệp chart.bin sai kích thước ({len(raw)} != {CHART_TOTAL_SIZE} bytes).")
        prefix = raw[: CHART_PREFIX_STRUCT.size]
        trailer = raw[CHART_PREFIX_STRUCT.size :]

        crc_stored, _reserved = CHART_TRAILER_STRUCT.unpack(trailer)
        crc_computed = zlib.crc32(prefix) & 0xFFFFFFFF
        if crc_stored != crc_computed:
            raise ValueError(
                f"Lỗi toàn vẹn CRC32 của chart.bin (lưu=0x{crc_stored:08X}, tính=0x{crc_computed:08X})."
            )

        unpacked = CHART_PREFIX_STRUCT.unpack(prefix)
        magic, version, seq, ctype, cstatus, count, cmin, cmax, date_raw = unpacked[:9]
        if magic != CHART_MAGIC or version != CHART_VERSION:
            raise ValueError(f"Sai chữ ký/phiên bản ABI chart.bin (magic=0x{magic:08X}, ver={version}).")

        clamped_count = max(0, min(MAX_CHART_POINTS, int(count)))
        all_vals = list(unpacked[9 : 9 + MAX_CHART_POINTS])
        ticks_raw = unpacked[9 + MAX_CHART_POINTS]
        x_ticks = [
            ticks_raw[i * CHART_TICK_LEN : (i + 1) * CHART_TICK_LEN]
            .split(b"\x00", 1)[0]
            .decode("ascii", errors="ignore")
            for i in range(CHART_X_TICKS)
        ]
        chart_date = date_raw.split(b"\x00", 1)[0].decode("utf-8", errors="replace")

        return ChartBlobData(
            chart_seq=seq,
            chart_type=ctype,
            chart_status=cstatus,
            chart_count=clamped_count,
            chart_min=cmin,
            chart_max=cmax,
            chart_date=chart_date,
            values=all_vals[:clamped_count],
            x_ticks=x_ticks,
            crc32=crc_stored,
            crc_valid=True,
        )

    @classmethod
    def decode_file(cls, path: str) -> ChartBlobData:
        """Đọc tệp `/run/ce224/chart.bin` từ đĩa/tmpfs và giải mã sang `ChartBlobData`."""
        if not path or not os.path.exists(path):
            raise FileNotFoundError(f"Không tìm thấy tệp biểu đồ nhị phân: {path}")
        with open(path, "rb") as fh:
            raw = fh.read()
        return cls.decode_bytes(raw)
