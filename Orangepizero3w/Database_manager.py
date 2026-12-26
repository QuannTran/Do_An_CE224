#!/usr/bin/env python3
"""
================================================================================
FILE:        Database_manager.py
SERVICE:     ce224-db.service (systemd, chạy dưới User=ce224 không đặc quyền)
VAI TRÒ:     Dịch vụ Lưu trữ Lịch sử SQLite WAL & Truy vấn Biểu đồ nguyên tử
             cho hệ thống Tưới Cây Thông Minh CE224 v2 trên Orange Pi Zero 3W.

SƠ ĐỒ LUỒNG DỮ LIỆU (HISTORY & CHART PLANE):
  [ESP32] ─TCP─► [ce224_tcp_server (C11)]
                       │  (1) Ghi sensor_live / pump_event qua JSON line
                       ▼
           [/run/ce224/db.sock (AF_UNIX SOCK_STREAM, mode 0660, SO_PEERCRED)]
                       │                      ▲
                       ▼                      │ (3) Yêu cầu CHART_REQ từ HMI
             [Database_manager.py] ───────────┘
               │              │
   (2) Lưu lịch sử (WAL)      │ (4) Đóng gói 120 điểm (600B + CRC32)
       (throttle 5 phút       │     ghi .tmp -> atomic os.replace()
        + guard >= 2026)      ▼
               │      [/run/ce224/chart.bin (RAM tmpfs)]
               ▼              │ (5) Đánh thức HMI qua DGRAM (/run/ce224/hmi.sock)
  [/var/lib/ce224/sensor_data.db]    ──► [ce224_hmi (LVGL v9)]
               ▲
               └── (Đọc song song không khóa WAL) ── [web_flask/db_repo.py]

5 NGUYÊN TẮC KIẾN TRÚC CHUẨN CÔNG NGHIỆP (EMBEDDED LINUX PRODUCTION):
  1. ZERO-SHM-WRITE: KHÔNG ghi vào /dev/shm/ce224_shm (loại bỏ hoàn toàn
     Multi-Writer Seqlock race và lỗi ARM64 memory ordering từ Python). Vùng
     nhớ SHM chỉ do duy nhất ce224_tcp_server (C11 <stdatomic.h>) ghi.
  2. ZERO-2S-FLASH-WEAR: KHÔNG ghi trạng thái 2 giây (system_state) xuống đĩa
     Flash/SD (loại bỏ 43,200 lượt ghi WAL/ngày gây chết thẻ nhớ). Trạng thái
     tức thời nằm trên RAM tmpfs (/run/ce224/live_state.json).
     File SQLite (/var/lib/ce224/sensor_data.db) CHỈ ghi:
       - sensor_readings: tối đa 1 lần / 5 phút (--db-interval 300), kèm bộ
         lọc kiểm tra đồng hồ hợp lệ (year >= 2026) chống rác mốc 1970 khi
         mất NTP/RTC sau reboot.
       - watering_log   : chỉ khi máy bơm thực sự chuyển trạng thái ON <-> OFF.
  3. OFF-SAFETY-PATH: KHÔNG nằm trên đường tắt bơm khẩn cấp (đã bỏ hoàn toàn
     command_queue và TCP 127.0.0.1:9001). HMI & Web Flask điều khiển trực tiếp
     ce224_tcp_server qua /run/ce224/ctrl.sock (< 10 ms ACK).
  4. ATOMIC & AUTHENTICATED IPC: Giao tiếp tin cậy qua Unix Domain SOCK_STREAM
     (/run/ce224/db.sock, mode 0660, xác thực SO_PEERCRED của kernel) và xuất
     khối biểu đồ 120 điểm (600 B + IEEE 802.3 CRC32) bằng atomic rename trên
     RAM tmpfs (/run/ce224/chart.bin.tmp -> /run/ce224/chart.bin).
  5. SELF-HEALING LIFECYCLE: Tự động bảo trì DB mỗi 24 giờ (giữ 90 ngày +
     auto_vacuum=INCREMENTAL + wal_checkpoint(TRUNCATE)) chống đầy phân vùng
     Flash (ENOSPC) khi vận hành dài ngày 24/7.

QUAN HỆ VỚI CÁC FILE KHÁC TRONG DỰ ÁN:
  - tcp/server_tcp.c        : Client chính gửi JSON sensor_live & pump_event.
  - hmi_lvgl/inc/ce224_ipc.h: Định nghĩa struct C ce224_chart_blob_t (600 B)
                              khớp nhị phân 100% với CHART_PREFIX/TRAILER_STRUCT.
  - hmi_lvgl/src/ipc_client.c & ui/ui_screens.c:
                              Gửi CHART_REQ tới db.sock, nhận wakeup từ hmi.sock
                              và đọc chart.bin để vẽ đồ thị lv_chart.
  - web_flask/db_repo.py    : Mở song song sensor_data.db ở chế độ đọc WAL.
  - systemd/ce224-db.service: Unit systemd cấp NOTIFY_SOCKET & WatchdogSec.
  - test_ce224_hmi.py       : Bộ Unit Test & E2E kiểm chứng toàn bộ hợp đồng ABI.
================================================================================
"""

# ==============================================================================
# KHAI BÁO CÁC THƯ VIỆN CHUẨN PYTHON (ZERO THIRD-PARTY DEPENDENCIES)
# Không phụ thuộc gói pip bên ngoài để đảm bảo khởi động nhanh, ổn định trên
# hệ nhúng tối giản và giảm bề mặt tấn công chuỗi cung ứng.
# ==============================================================================
import argparse       # Phân tích tham số dòng lệnh (--db, --db-interval, --retention-days...)
import datetime       # Xử lý mốc thời gian ISO-8601, kiểm tra năm >= 2026, tính cutoff 90 ngày
import json           # Giải mã lệnh JSON đến từ tcp/hmi và mã hóa phản hồi JSON trả về
import math           # Dùng sin/cos sinh dữ liệu mẫu tuần hoàn 24 điểm khi chạy --seed
import os             # Thao tác file mức hệ điều hành (os.open, os.replace, chmod, umask, unlink)
import selectors      # Ghép kênh I/O bất đồng bộ (epoll trên Linux) phục vụ nhiều client đơn luồng
import signal         # Bắt tín hiệu SIGINT / SIGTERM để đóng socket & SQLite sạch sẽ
import socket         # Unix Domain Socket (SOCK_STREAM cho RPC, SOCK_DGRAM cho wakeup & systemd)
import sqlite3        # Engine CSDL nhúng SQLite hỗ trợ chế độ WAL concurrency
import struct         # Đóng gói/giải gói nhị phân chuẩn C Little-Endian cho chart.bin & SO_PEERCRED
import sys            # Trả mã thoát tiến trình qua sys.exit()
import time           # Đồng hồ đơn điệu time.monotonic() chống lỗi bước nhảy giờ NTP
import zlib           # Tính mã kiểm tra toàn vẹn IEEE 802.3 CRC32 khớp hàm C ce224_crc32()
from typing import Optional, Tuple  # Chú thích kiểu tĩnh (Type Hints) rõ ràng cho API

# ==============================================================================
# ĐƯỜNG DẪN TÀI NGUYÊN RUNTIME (TMPFS RAM) VÀ LƯU TRỮ BỀN VỮNG (FLASH)
# Các đường dẫn dưới /run/ce224 nằm hoàn toàn trên RAM tmpfs (không mòn Flash).
# ==============================================================================
RUNTIME_DIR = "/run/ce224"                        # Thư mục runtime chung cho socket và file tạm RAM
DB_SOCK_PATH = "/run/ce224/db.sock"               # Unix SOCK_STREAM lắng nghe yêu cầu từ TCP server & HMI
HMI_SOCK_PATH = "/run/ce224/hmi.sock"             # Unix SOCK_DGRAM của ce224_hmi để bắn tín hiệu đánh thức
CHART_BIN_PATH = "/run/ce224/chart.bin"           # File nhị phân biểu đồ 600B được cập nhật bằng atomic rename
DEFAULT_DB_PATH = "/var/lib/ce224/sensor_data.db" # File CSDL SQLite WAL lưu trữ dài hạn trên thẻ nhớ/eMMC

# ==============================================================================
# THAM SỐ ĐIỀU TIẾT GHI FLASH, VÒNG ĐỜI DỮ LIỆU VÀ BẢO VỆ ĐỒNG HỒ
# ==============================================================================
DEFAULT_DB_INTERVAL_SEC = 300.0   # 5 phút ghi sensor_readings 1 lần -> chỉ ~288 lượt/ngày (bảo vệ Flash)
DEFAULT_RETENTION_DAYS = 90       # Lưu lịch sử tối đa 90 ngày, dữ liệu cũ hơn bị xóa khi bảo trì ngày
MAINTENANCE_PERIOD_SEC = 86400.0  # Chu kỳ tự động dọn dữ liệu cũ & nén WAL mỗi 24 giờ (86,400 giây)
MIN_VALID_CLOCK_YEAR = 2026       # Chặn ghi SQLite nếu năm hệ thống < 2026 (lỗi mất pin RTC / chưa có NTP)

# ==============================================================================
# HẰNG SỐ GIAO THỨC NHỊ PHÂN BIỂU ĐỒ (KHỚP 100% hmi_lvgl/inc/ce224_ipc.h)
# ==============================================================================
CHART_MAGIC = 0x43485254          # Mã nhận diện 4 byte ASCII "CHRT" chống đọc nhầm file hỏng
CHART_VERSION = 2                 # Phiên bản cấu trúc ABI v2 (có trường CRC32 ở cuối)
MAX_CHART_POINTS = 120            # Số điểm lấy mẫu tối đa trả về cho widget lv_chart trên LCD 320x240
CHART_X_TICKS = 6                 # Số nhãn mốc thời gian chia đều dọc trục X biểu đồ
CHART_TICK_LEN = 8                # Độ dài cố định mỗi chuỗi nhãn trục X (7 ký tự ASCII + 1 byte NUL)

# Mã loại biểu đồ (khớp enum ce224_chart_type_t bên C)
CHART_TEMP = 0                    # 0 = Biểu đồ Nhiệt độ (°C) -> cột 'temperature'
CHART_AIR_HUM = 1                 # 1 = Biểu đồ Độ ẩm Không khí (%) -> cột 'air_humidity'
CHART_SOIL_HUM = 2                # 2 = Biểu đồ Độ ẩm Đất (%) -> cột 'soil_humidity'

# Mã trạng thái kết quả biểu đồ (khớp enum ce224_chart_status_t bên C)
CHART_STATUS_IDLE = 0             # 0 = Rảnh, chưa có yêu cầu nào
CHART_STATUS_LOADING = 1          # 1 = Đang truy vấn SQLite
CHART_STATUS_READY = 2            # 2 = Dữ liệu sẵn sàng, HMI được phép đọc vẽ lên màn hình
CHART_STATUS_ERROR = 3            # 3 = Không có bản ghi trong khoảng chọn hoặc lỗi truy vấn

# ==============================================================================
# ĐỊNH NGHĨA BỐ CỤC NHỊ PHÂN ABI 600 BYTES (KHỚP ce224_chart_blob_t BÊN C)
# ------------------------------------------------------------------------------
# Bản đồ offset Little-Endian ("<", không chèn padding ngầm):
#   Offset   0..23  (24 B): 6I  = magic, version, chart_seq, chart_type, chart_status, chart_count
#   Offset  24..31  ( 8 B): 2f  = chart_min (float32), chart_max (float32)
#   Offset  32..63  (32 B): 32s = chart_date (UTF-8 tối đa 31 byte + NUL)
#   Offset  64..543 (480B): 120f= chart_values[120] (mảng 120 số thực float32)
#   Offset 544..591 (48 B): 48s = chart_x_ticks[6][8] (6 nhãn x 8 byte đệm NUL)
#   Offset 592..599 ( 8 B): 2I  = crc32 (IEEE 802.3 của byte 0..591), reserved (0)
#   Tổng cộng: 592 + 8 = ĐÚNG 600 BYTES.
# ==============================================================================
CHART_PREFIX_STRUCT = struct.Struct("<6I 2f 32s 120f 48s")  # Phần dữ liệu chính cần tính CRC32 (592 bytes)
CHART_TRAILER_STRUCT = struct.Struct("<2I")                 # Phần đuôi chứa checksum (crc32, reserved = 8 bytes)
CHART_TOTAL_SIZE = CHART_PREFIX_STRUCT.size + CHART_TRAILER_STRUCT.size  # Tổng kích thước ABI bắt buộc = 600 bytes
# Kiểm chứng cứng ngay lúc nạp module để phát hiện tức thì nếu định dạng struct bị sai lệch
assert CHART_TOTAL_SIZE == 600, f"Chart blob ABI mismatch: {CHART_TOTAL_SIZE}"

# Cờ toàn cục điều khiển vòng lặp chính của daemon; bị đặt thành False khi nhận SIGINT/SIGTERM
g_running = True


# ==============================================================================
# HÀM THÔNG BÁO TRẠNG THÁI CHO SYSTEMD (SD_NOTIFY PROTOCOL)
# ==============================================================================
def sd_notify(msg: str) -> None:
    """
    Gửi thông điệp trạng thái dịch vụ (READY=1, WATCHDOG=1, STOPPING=1) tới systemd
    qua Unix Datagram Socket được truyền trong biến môi trường NOTIFY_SOCKET.

    Hoạt động an toàn (no-op) khi chạy thủ công trên terminal hoặc Windows (không có
    biến NOTIFY_SOCKET), không bao giờ ném ngoại lệ làm gián đoạn daemon.
    """
    # Lấy đường dẫn socket thông báo do systemd cấp phát cho tiến trình Type=notify
    sock_path = os.environ.get("NOTIFY_SOCKET")
    if not sock_path:
        # Không chạy dưới systemd -> bỏ qua âm thầm
        return
    if sock_path.startswith("@"):
        # Quy ước Linux Abstract Namespace Socket: thay tiền tố '@' thành byte NUL '\0'
        sock_path = "\0" + sock_path[1:]
    try:
        # Mở socket DGRAM tạm thời, gửi chuỗi ASCII thông báo rồi tự động đóng
        with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as s:
            s.sendto(msg.encode("ascii"), sock_path)
    except OSError:
        # Không để lỗi nhỏ của kênh notify đánh sập tiến trình lưu trữ chính
        pass


# ==============================================================================
# HÀM TÍNH TRẠNG THÁI BIỂU CẢM KHUÔN MẶT CÂY TRỒNG (KHỚP ce224_face_state_t)
# ==============================================================================
def compute_face_state(temp: float, soil: float) -> int:
    """
    Suy diễn mã trạng thái khuôn mặt (face_state) dựa trên nhiệt độ và độ ẩm đất
    khi client gửi bản ghi cảm biến mà không kèm sẵn face_state.

    Thứ tự ưu tiên cảnh báo (giống logic trong tcp/sensor_diag.c):
      1. Nhiệt độ > 35.0°C  -> 3 (FACE_HOT: cảnh báo quá nóng)
      2. Độ ẩm đất < 30.0%  -> 0 (FACE_SAD: cây khát nước)
      3. Độ ẩm đất > 60.0%  -> 2 (FACE_HAPPY: đủ nước, tươi tốt)
      4. Còn lại (30..60%)  -> 1 (FACE_NORMAL: bình thường)
    """
    if temp > 35.0:
        return 3  # FACE_HOT: ưu tiên cảnh báo sốc nhiệt cao nhất
    if soil < 30.0:
        return 0  # FACE_SAD: độ ẩm đất dưới ngưỡng khô 30%
    if soil > 60.0:
        return 2  # FACE_HAPPY: độ ẩm đất dồi dào trên 60%
    return 1      # FACE_NORMAL: điều kiện môi trường ổn định


# ==============================================================================
# HÀM CHUẨN HÓA CHUỖI GIỜ PHÚT GIÂY (HH:MM:SS) CHO TRUY VẤN BIỂU ĐỒ
# ==============================================================================
def _normalize_hms(raw: str) -> str:
    """
    Chuẩn hóa chuỗi thời gian đầu vào (vd: '8:5', '08:30:15', '99:70:00') về định
    dạng cố định 8 ký tự 'HH:MM:SS' hợp lệ để so sánh chuỗi ISO-8601 trong SQLite.
    """
    # Tách theo dấu ':' và cắt khoảng trắng thừa ở hai đầu từng phần tử
    parts = [p.strip() for p in raw.strip().split(":")]
    try:
        # Cho phép thiếu phút/giây (mặc định bằng 0 nếu người dùng chỉ gửi "08" hoặc "08:30")
        hh = int(parts[0]) if len(parts) >= 1 and parts[0] else 0
        mm = int(parts[1]) if len(parts) >= 2 and parts[1] else 0
        ss = int(parts[2]) if len(parts) >= 3 and parts[2] else 0
    except ValueError:
        # Nếu chuỗi không phải số hợp lệ -> rơi an toàn về đầu ngày 00:00:00
        return "00:00:00"
    # Kẹp chặt (clamp) biên vật lý: giờ [0..23], phút [0..59], giây [0..59]
    hh = max(0, min(23, hh))
    mm = max(0, min(59, mm))
    ss = max(0, min(59, ss))
    # Trả về chuỗi đệm số 0 đứng trước (zero-padded) để sắp xếp từ điển khớp thời gian thực
    return f"{hh:02d}:{mm:02d}:{ss:02d}"


# ==============================================================================
# HÀM ĐÓNG GÓI KHỐI NHỊ PHÂN BIỂU ĐỒ 600 BYTES + IEEE 802.3 CRC32
# ==============================================================================
def pack_chart_blob(
    chart_seq: int,
    chart_type: int,
    chart_status: int,
    chart_count: int,
    chart_min: float,
    chart_max: float,
    chart_date: str,
    values: list,
    ticks: list,
) -> bytes:
    """
    Đóng gói dữ liệu biểu đồ thành đúng 600 bytes khớp nhị phân 100% với struct C
    `ce224_chart_blob_t` trong `hmi_lvgl/inc/ce224_ipc.h`, kèm mã toàn vẹn IEEE 802.3 CRC32.

    Tham số:
      - chart_seq   : Số thứ tự tăng đơn điệu (uint32) giúp HMI phát hiện biểu đồ mới.
      - chart_type  : Loại đại lượng (0=TEMP, 1=AIR_HUM, 2=SOIL_HUM).
      - chart_status: Trạng thái (2=READY, 3=ERROR/rỗng).
      - chart_count : Số điểm dữ liệu thực sự hợp lệ (0..120).
      - chart_min/max: Giá trị nhỏ nhất / lớn nhất của dãy để HMI đặt thang trục Y.
      - chart_date  : Chuỗi UTF-8 mô tả mốc ngày/khoảng thời gian (tối đa 31 byte + NUL).
      - values      : Danh sách tối đa 120 giá trị float đã lấy mẫu đều.
      - ticks       : Danh sách 6 nhãn trục X (HH:MM hoặc DD/MM), mỗi nhãn 8 byte đệm NUL.
    """
    # Cắt tối đa 31 byte UTF-8 (chừa chắc chắn 1 byte NUL kết chuỗi cho C) và đệm '\x00' đủ 32 byte
    date_bytes = chart_date.encode("utf-8")[:31].ljust(32, b"\x00")
    # Ép kiểu float và cắt tối đa MAX_CHART_POINTS (120) phần tử
    vals = [float(v) for v in values[:MAX_CHART_POINTS]]
    if len(vals) < MAX_CHART_POINTS:
        # Đệm thêm 0.0 cho đủ mảng cố định float chart_values[120] bên C
        vals.extend([0.0] * (MAX_CHART_POINTS - len(vals)))

    # Chuẩn hóa danh sách nhãn trục X thành đúng CHART_X_TICKS (6) phần tử
    ticks_padded = (list(ticks[:CHART_X_TICKS]) + [""] * CHART_X_TICKS)[:CHART_X_TICKS]
    # Mỗi nhãn trục X được mã hóa ASCII tối đa 7 ký tự + đệm '\x00' đủ 8 byte -> tổng 6*8 = 48 bytes
    ticks_bytes = b"".join(
        str(t).encode("ascii", errors="ignore")[:7].ljust(CHART_TICK_LEN, b"\x00")
        for t in ticks_padded
    )

    # Đóng gói 592 bytes phần đầu (offset 0..591) theo định dạng Little-Endian "<6I 2f 32s 120f 48s"
    prefix = CHART_PREFIX_STRUCT.pack(
        CHART_MAGIC,                # Offset 0:  0x43485254 ("CHRT")
        CHART_VERSION,              # Offset 4:  Phiên bản ABI = 2
        int(chart_seq) & 0xFFFFFFFF,# Offset 8:  Ép về uint32 tránh tràn số khi chạy nhiều năm
        int(chart_type),            # Offset 12: Loại cảm biến (0/1/2)
        int(chart_status),          # Offset 16: READY (2) hoặc ERROR (3)
        int(chart_count),           # Offset 20: Số điểm hợp lệ thực tế (0..120)
        float(chart_min),           # Offset 24: Giá trị cực tiểu
        float(chart_max),           # Offset 28: Giá trị cực đại
        date_bytes,                 # Offset 32..63: Chuỗi mô tả ngày (32 bytes)
        *vals,                      # Offset 64..543: 120 số thực IEEE-754 float32 (480 bytes)
        ticks_bytes,                # Offset 544..591: 6 nhãn trục X liền kề (48 bytes)
    )
    # Tính IEEE 802.3 CRC32 trên toàn bộ 592 bytes đầu; '& 0xFFFFFFFF' đảm bảo unsigned 32-bit
    crc = zlib.crc32(prefix) & 0xFFFFFFFF
    # Ghép thêm 8 bytes phần đuôi (crc32, reserved=0) -> hoàn thiện đúng 600 bytes
    return prefix + CHART_TRAILER_STRUCT.pack(crc, 0)


# ==============================================================================
# HÀM GHI FILE NGUYÊN TỬ TRÊN RAM TMPFS (CHỐNG TORN READ TUYỆT ĐỐI)
# ==============================================================================
def write_chart_blob_atomic(path: str, blob: bytes) -> None:
    """
    Ghi khối dữ liệu 600 bytes xuống RAM tmpfs theo kỹ thuật Write-Temp-Then-Replace:
      1. Ghi đủ 600 bytes vào file tạm `<path>.tmp` với quyền chặt 0640.
      2. Đóng descriptor để đẩy dữ liệu ra bộ đệm trang (page cache).
      3. Gọi `os.replace(tmp_path, path)` (ánh xạ syscall rename(2) nguyên tử của POSIX).

    Đảm bảo tiến trình `ce224_hmi` khi open()/read() `/run/ce224/chart.bin` chỉ có thể
    thấy trọn vẹn bản cũ hoặc trọn vẹn bản mới — KHÔNG BAO GIỜ đọc trúng file ghi dở.
    """
    parent = os.path.dirname(path)
    if parent:
        # Tạo thư mục cha (vd /run/ce224) với quyền 0750 nếu chưa tồn tại
        os.makedirs(parent, mode=0o750, exist_ok=True)
    # Đường dẫn file tạm nằm CÙNG hệ thống tệp (tmpfs) để rename(2) diễn ra nguyên tử O(1)
    tmp_path = f"{path}.tmp"
    # Mở file tạm ở mức syscall với quyền 0640 (owner RW, group R, other none)
    fd = os.open(tmp_path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o640)
    try:
        # Ghi toàn bộ khối 600 bytes vào file tạm (kích thước < 1 page 4KB nên ghi trọn gói)
        os.write(fd, blob)
        if hasattr(os, "fchmod"):
            try:
                # Cưỡng bức lại quyền 0640 phòng trường hợp umask cắt mất bit đọc của nhóm ce224
                os.fchmod(fd, 0o640)
            except OSError:
                pass
    finally:
        # Luôn đóng file descriptor kể cả khi có ngoại lệ để tránh rò rỉ FD
        os.close(fd)
    # Hoán đổi con trỏ inode nguyên tử: /run/ce224/chart.bin.tmp -> /run/ce224/chart.bin
    os.replace(tmp_path, path)


# ==============================================================================
# HÀM XÁC THỰC DANH TÍNH TIẾN TRÌNH CLIENT QUA KERNEL (LINUX SO_PEERCRED)
# ==============================================================================
def check_peer_cred(conn: socket.socket) -> bool:
    """
    Kiểm tra quyền truy cập của tiến trình kết nối vào `/run/ce224/db.sock` bằng
    tùy chọn socket `SO_PEERCRED` do nhân Linux cung cấp (không thể giả mạo từ userspace).

    Chỉ chấp nhận kết nối từ:
      - `uid == 0` (root — phục vụ script quản trị / test E2E)
      - `uid == os.geteuid()` (cùng user không đặc quyền `ce224`)
      - `gid == os.getegid()` (cùng nhóm `ce224`, vd: ce224_tcp_server, ce224_hmi, web)
    Trên hệ điều hành không có SO_PEERCRED (như Windows khi chạy Unit Test) trả về True.
    """
    if not hasattr(socket, "SO_PEERCRED"):
        # Môi trường host không phải Linux (vd Windows CI) -> bỏ qua kiểm tra kernel cred
        return True
    try:
        # Đọc cấu trúc C `struct ucred { pid_t pid; uid_t uid; gid_t gid; }` (3 số int 32-bit)
        raw = conn.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, struct.calcsize("3i"))
        _pid, uid, gid = struct.unpack("3i", raw)
        # So khớp danh tính thực tế do kernel xác nhận
        return uid == 0 or uid == os.geteuid() or gid == os.getegid()
    except OSError:
        # Từ chối kết nối theo nguyên tắc Fail-Closed nếu không đọc được chứng thực
        return False


# ==============================================================================
# LỚP CHÍNH: DatabaseManager — QUẢN LÝ SQLITE WAL, LỊCH SỬ & SERVER SOCKET IPC
# ==============================================================================
class DatabaseManager:
    """
    Lõi dịch vụ lịch sử CE224 v2 chạy đơn luồng theo mô hình sự kiện `selectors`:
      - Mở CSDL SQLite ở chế độ WAL + INCREMENTAL auto_vacuum cho phép Web Flask
        đọc song song mà không tranh chấp khóa ghi.
      - Nhận JSON / lệnh văn bản qua Unix SOCK_STREAM (`/run/ce224/db.sock`).
      - Ghi `sensor_readings` có điều tiết chu kỳ (mặc định 5 phút) kèm kiểm tra
        đồng hồ >= 2026; ghi `watering_log` đúng tại cạnh chuyển ON <-> OFF.
      - Truy vấn, lấy mẫu xuống tối đa 120 điểm, đóng gói 600B + CRC32 và xuất
        nguyên tử ra `/run/ce224/chart.bin`, sau đó bắn wakeup tới HMI.
    """

    def __init__(
        self,
        db_path: str,
        db_interval_sec: float = DEFAULT_DB_INTERVAL_SEC,
        retention_days: int = DEFAULT_RETENTION_DAYS,
        sock_path: str = DB_SOCK_PATH,
        hmi_sock_path: str = HMI_SOCK_PATH,
        chart_bin_path: str = CHART_BIN_PATH,
        allow_clock_bypass: bool = False,
        seed_if_empty: bool = False,
    ):
        """Khởi tạo kết nối SQLite WAL, cấu trúc bảng và khôi phục trạng thái throttle."""
        # Bảo đảm thư mục cha của file DB (vd /var/lib/ce224) đã tồn tại trước khi connect
        db_dir = os.path.dirname(db_path)
        if db_dir:
            os.makedirs(db_dir, exist_ok=True)

        # Lưu cấu hình đường dẫn & chính sách bảo vệ Flash
        self.db_path = db_path
        self.db_interval_sec = max(0.0, float(db_interval_sec))  # Không cho phép chu kỳ âm
        self.retention_days = max(1, int(retention_days))        # Giữ tối thiểu 1 ngày lịch sử
        self.sock_path = sock_path
        self.hmi_sock_path = hmi_sock_path
        self.chart_bin_path = chart_bin_path
        self.allow_clock_bypass = allow_clock_bypass  # Chỉ bật true trong môi trường kiểm thử đặc biệt

        # Mở kết nối SQLite tới file trên đĩa Flash (check_same_thread=False hỗ trợ gọi linh hoạt từ test)
        self.conn = sqlite3.connect(db_path, check_same_thread=False)
        # Bật Write-Ahead Logging: cho phép nhiều reader (Web Flask) đọc đồng thời không bị chặn bởi writer
        self.conn.execute("PRAGMA journal_mode=WAL;")
        # synchronous=NORMAL: an toàn với WAL khi mất điện/crash tiến trình nhưng giảm mạnh fsync trên thẻ SD
        self.conn.execute("PRAGMA synchronous=NORMAL;")
        # Chờ tối đa 5000 ms nếu DB đang bận checkpoint thay vì ném lỗi SQLITE_BUSY ngay lập tức
        self.conn.execute("PRAGMA busy_timeout=5000;")
        # Cho phép thu hồi từng cụm trang trống (incremental_vacuum) mà không phải viết lại toàn bộ file DB
        self.conn.execute("PRAGMA auto_vacuum=INCREMENTAL;")
        # Khởi tạo lược đồ bảng tối giản (chỉ 2 bảng lịch sử) và chạy di trú cột nếu nâng cấp từ DB cũ
        self._init_schema()
        if seed_if_empty:
            # Tùy chọn --seed: tạo 24 điểm hình sin mẫu trong ngày hôm nay khi DB mới tinh (phục vụ demo)
            self._seed_if_empty()

        # Khởi tạo các biến trạng thái runtime trên RAM
        self.chart_seq = 0                                # Bộ đếm tăng đơn điệu mỗi khi xuất chart.bin mới
        self.last_db_insert_mono = 0.0                    # Mốc monotonic lần INSERT sensor_readings gần nhất
        self.last_maintenance_mono = time.monotonic()     # Mốc monotonic bắt đầu đếm chu kỳ bảo trì 24 giờ
        self.last_motor_state = self._load_last_motor_state()  # Khôi phục trạng thái bơm dang dở từ watering_log
        self.last_soil_humidity = 45.0                    # Giá trị độ ẩm đất dự phòng cho pump_event nếu thiếu field

        # Khởi tạo đồng hồ throttle dựa vào độ tuổi dòng sensor mới nhất trong DB
        # (Tránh kịch bản dịch vụ restart liên tục làm ghi tràn Flash trong vòng chưa đầy 5 phút)
        row = self.conn.execute(
            "SELECT timestamp, soil_humidity FROM sensor_readings ORDER BY id DESC LIMIT 1"
        ).fetchone()
        if row:
            # Cập nhật lại độ ẩm đất gần nhất biết được từ lịch sử
            self.last_soil_humidity = float(row[1])
            try:
                # Chuyển chuỗi ISO-8601 về datetime để tính tuổi bản ghi cuối so với hiện tại
                latest_dt = datetime.datetime.fromisoformat(str(row[0]).replace(" ", "T")[:19])
                age_s = (datetime.datetime.now() - latest_dt).total_seconds()
                if 0.0 <= age_s < self.db_interval_sec:
                    # Bản ghi cuối còn mới hơn db_interval_sec -> nạp mốc throttle để không ghi trùng ngay
                    self.last_db_insert_mono = time.monotonic()
            except ValueError:
                pass

        # Tài nguyên socket & bộ chọn sự kiện I/O (được cấp phát khi gọi run())
        self.notify_sock: Optional[socket.socket] = None     # Socket DGRAM gửi wakeup sang ce224_hmi
        self.server_sock: Optional[socket.socket] = None     # Socket STREAM lắng nghe tại /run/ce224/db.sock
        self.sel: Optional[selectors.BaseSelector] = None    # Đối tượng epoll/select quản lý đa kết nối
        self._client_bufs: dict = {}                         # Bộ đệm đọc từng phần (line framing) theo từng socket client

    def _init_schema(self) -> None:
        """
        Tạo lược đồ CSDL tối giản chỉ gồm 2 bảng lịch sử cần lưu dài hạn trên Flash:
          1. `sensor_readings`: chuỗi thời gian cảm biến (nhiệt độ, ẩm KK, ẩm đất, face_state)
             + chỉ mục B-Tree `idx_timestamp` tăng tốc truy vấn biểu đồ theo khoảng thời gian.
          2. `watering_log`: nhật ký từng phiên bơm nước (start_time -> end_time, chế độ, nguồn lệnh,
             độ ẩm kích hoạt) + chỉ mục `idx_watering_start` tăng tốc xóa dữ liệu cũ 90 ngày.
        Lưu ý: Cố ý KHÔNG tạo `system_state` hay `command_queue` để loại bỏ hoàn toàn ghi Flash mỗi 2s.
        """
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
        # Di trú nhẹ tương thích ngược: nếu mở file DB cũ từ v1 chưa có cột 'source' thì tự bổ sung
        cols = [r[1] for r in self.conn.execute("PRAGMA table_info(watering_log)").fetchall()]
        if "source" not in cols:
            self.conn.execute("ALTER TABLE watering_log ADD COLUMN source TEXT NOT NULL DEFAULT 'HMI'")
        # Chốt giao dịch tạo bảng & chỉ mục xuống SQLite WAL
        self.conn.commit()

    def _load_last_motor_state(self) -> int:
        """
        Khôi phục trạng thái máy bơm trước lần khởi động lại gần nhất từ bảng `watering_log`.
        Nếu bản ghi mới nhất vẫn còn `end_time IS NULL` nghĩa là phiên tưới trước đang mở (bơm = 1),
        giúp sự kiện tắt bơm kế tiếp cập nhật đúng `end_time` thay vì bỏ sót.
        """
        row = self.conn.execute(
            "SELECT end_time FROM watering_log ORDER BY id DESC LIMIT 1"
        ).fetchone()
        if row and row[0] is None:
            # Phiên tưới gần nhất chưa đóng -> đánh dấu trạng thái hiện tại là ON (1)
            return 1
        # Không có phiên nào đang mở -> trạng thái ban đầu là OFF (0)
        return 0

    def _seed_if_empty(self) -> None:
        """
        Nạp 24 điểm dữ liệu cảm biến mô phỏng dạng sóng sin/cos trải đều từ 00:00 hôm nay
        tới thời điểm hiện tại nếu bảng `sensor_readings` đang hoàn toàn rỗng (chế độ --seed).
        """
        cur = self.conn.execute("SELECT COUNT(*) FROM sensor_readings")
        if cur.fetchone()[0] > 0:
            # DB đã có dữ liệu thật -> tuyệt đối không ghi đè hay chèn dữ liệu giả
            return
        now = datetime.datetime.now()
        # Mốc 00:00:00 đầu ngày hôm nay
        start = now.replace(hour=0, minute=0, second=0, microsecond=0)
        # Tổng số phút đã trôi qua trong ngày (tối thiểu 1 phút để tránh chia 0 lúc 00:00)
        span_min = max(1, (now - start).seconds // 60)
        rows = []
        for i in range(24):
            # Phân bố đều 24 mốc thời gian trong khoảng [00:00 .. hiện tại]
            t = start + datetime.timedelta(minutes=int((i * span_min) / 23))
            phase = i * (2.0 * math.pi / 24.0)
            # Sinh đường cong vật lý tự nhiên: nhiệt độ tăng trưa (~22..31°C), ẩm KK ngược pha nhiệt độ
            temp = round(26.5 + 4.5 * math.sin(phase - 1.2), 1)
            air = round(68.0 - 8.0 * math.sin(phase - 1.2), 1)
            # Độ ẩm đất giảm dần theo thời gian do bay hơi, dao động nhẹ quanh 30..48%
            soil = round(45.0 - 0.6 * i + 3.0 * math.cos(phase), 1)
            face = compute_face_state(temp, soil)
            rows.append((t.strftime("%Y-%m-%dT%H:%M:%S"), temp, air, soil, face))
        # Chèn trọn 24 dòng trong 1 transaction duy nhất (tối ưu số lần fsync WAL)
        self.conn.executemany(
            "INSERT INTO sensor_readings (timestamp, temperature, air_humidity, soil_humidity, face_state) "
            "VALUES (?, ?, ?, ?, ?)",
            rows,
        )
        self.conn.commit()

    def is_clock_valid(self, ts_iso: str) -> bool:
        """
        Bộ bảo vệ tính hợp lệ đồng hồ (Clock Sanity Guard):
        Chặn ghi bản ghi vào SQLite nếu mốc thời gian có năm < 2026 (dấu hiệu đặc trưng
        của Orange Pi mất nguồn RTC DS3231 và chưa kịp đồng bộ NTP -> nhảy về 1970-01-01),
        tránh làm nhiễm bẩn trục thời gian biểu đồ và khiến cơ chế retention xóa nhầm.
        """
        if self.allow_clock_bypass:
            return True
        try:
            # Hỗ trợ cả dấu cách lẫn ký tự 'T' giữa ngày và giờ (chỉ lấy 19 ký tự YYYY-MM-DDTHH:MM:SS)
            dt = datetime.datetime.fromisoformat(ts_iso.replace(" ", "T")[:19])
            return dt.year >= MIN_VALID_CLOCK_YEAR
        except ValueError:
            # Chuỗi thời gian hỏng định dạng -> từ chối ghi
            return False

    def notify_hmi(self, msg: str) -> None:
        """
        Bắn gói tin đánh thức siêu nhẹ (non-blocking AF_UNIX SOCK_DGRAM) tới `/run/ce224/hmi.sock`
        (vd: 'CHART_READY 5' hoặc 'CHART_ERR 5') để `ce224_hmi` chuyển màn hình ngay lập tức
        mà không phải chờ tới chu kỳ polling dự phòng 250 ms.
        """
        if not self.notify_sock or not self.hmi_sock_path or not os.path.exists(self.hmi_sock_path):
            # Nếu HMI chưa khởi chạy hoặc đang chạy unit test không có socket HMI -> bỏ qua êm ái
            return
        try:
            self.notify_sock.sendto(msg.encode("ascii"), self.hmi_sock_path)
        except OSError:
            # Nếu hàng đợi DGRAM đầy hoặc HMI vừa đóng socket -> không ảnh hưởng tiến trình DB
            pass

    def record_pump_transition(
        self,
        new_motor: int,
        auto_mode: int,
        soil_humidity: float,
        source: str,
        ts: str,
    ) -> bool:
        """
        Ghi nhật ký bật/tắt máy bơm theo cơ chế bắt cạnh (edge-triggered):
        CHỈ thực hiện thao tác ghi xuống SQLite `watering_log` khi trạng thái bơm thực sự
        đổi chiều (0 -> 1 hoặc 1 -> 0). Nếu nhận lặp cùng trạng thái -> trả False, không chạm Flash.
        """
        # Chuẩn hóa trạng thái bơm mới về nhị phân nghiêm ngặt 0 hoặc 1
        m_i = 1 if int(new_motor) else 0
        prev_m = self.last_motor_state
        if m_i == prev_m:
            # Không có sự chuyển trạng thái -> bỏ qua để tránh tạo dòng trùng & giảm ghi Flash
            return False

        # Cập nhật trạng thái bơm ghi nhớ trong RAM ngay khi xác nhận chuyển đổi hợp lệ
        self.last_motor_state = m_i
        mode_str = "AUTO" if int(auto_mode) else "MANUAL"
        # Chuẩn hóa nguồn phát lệnh (vd: HMI, WEB, TCP, ESP32), cắt tối đa 16 ký tự
        src_str = (source or "HMI").upper()[:16]

        if m_i == 1:
            # Cạnh lên (OFF -> ON): mở một phiên tưới mới (end_time để NULL cho tới khi tắt bơm)
            self.conn.execute(
                "INSERT INTO watering_log (start_time, mode, source, trigger_humidity) "
                "VALUES (?, ?, ?, ?)",
                (ts, mode_str, src_str, float(soil_humidity)),
            )
        else:
            # Cạnh xuống (ON -> OFF): chốt mốc end_time cho phiên tưới gần nhất vẫn đang mở
            self.conn.execute(
                "UPDATE watering_log SET end_time = ? "
                "WHERE id = (SELECT id FROM watering_log WHERE end_time IS NULL ORDER BY id DESC LIMIT 1)",
                (ts,),
            )
        # Lưu giao dịch sự kiện tưới xuống WAL ngay vì tần suất bật/tắt bơm rất thấp nhưng quan trọng
        self.conn.commit()
        return True

    def handle_sensor_live(
        self,
        temp: float,
        air: float,
        soil: float,
        face_state: Optional[int] = None,
        motor_state: Optional[int] = None,
        auto_mode: int = 0,
        pump_changed: bool = False,
        persist: Optional[bool] = None,
        timestamp_str: Optional[str] = None,
        source: str = "TCP",
    ) -> Tuple[int, bool, bool]:
        """
        Xử lý gói telemetry thời gian thực từ `ce224_tcp_server` (gửi mỗi ~2 giây)
        nhưng chỉ ghi xuống `sensor_readings` theo chu kỳ điều tiết 5 phút (bảo vệ Flash tối đa).

        Chính sách ghi:
          1. Nếu phát hiện bơm đổi trạng thái -> ghi ngay `watering_log` qua record_pump_transition().
          2. Quyết định INSERT `sensor_readings`:
             - `persist=True`  -> ép ghi (dùng cho lệnh chèn thủ công SENSOR_INSERT).
             - `persist=False` -> cấm ghi (chỉ cập nhật bộ nhớ đệm & watering_log).
             - `persist=None`  -> áp bộ lọc throttle `time.monotonic() - last >= db_interval_sec`.
          3. Trước khi INSERT, bắt buộc vượt qua `is_clock_valid(ts)` (năm >= 2026).

        Trả về bộ 3: `(face_state, db_inserted, pump_logged)`.
        """
        # Lấy mốc thời gian từ client hoặc tự tạo theo đồng hồ cục bộ chuẩn ISO-8601
        ts = timestamp_str or datetime.datetime.now().strftime("%Y-%m-%dT%H:%M:%S")
        # Ưu tiên dùng face_state đã tính từ tcp/sensor_diag.c, nếu thiếu thì tự tính bằng compute_face_state()
        face = int(face_state) if face_state is not None else compute_face_state(temp, soil)
        # Ghi nhớ độ ẩm đất mới nhất để điền trigger_humidity nếu sau đó nhận pump_event không kèm soil
        self.last_soil_humidity = float(soil)

        # Kiểm tra & ghi nhận cạnh chuyển trạng thái máy bơm (độc lập với chu kỳ throttle 5 phút)
        pump_logged = False
        if motor_state is not None and (pump_changed or int(motor_state) != self.last_motor_state):
            pump_logged = self.record_pump_transition(
                int(motor_state), int(auto_mode), soil, source, ts
            )

        # Dùng time.monotonic() (không bị ảnh hưởng bởi NTP) để đếm chính xác khoảng cách 5 phút
        now_mono = time.monotonic()
        if persist is True:
            should_insert = True
        elif persist is False:
            should_insert = False
        else:
            # Ghi ngay gói đầu tiên sau khi khởi động (last_db_insert_mono <= 0) hoặc khi đã đủ >= 300s
            should_insert = (self.last_db_insert_mono <= 0.0) or (
                (now_mono - self.last_db_insert_mono) >= self.db_interval_sec
            )

        db_inserted = False
        if should_insert:
            # Kiểm tra lớp bảo vệ đồng hồ hệ thống (>= năm 2026) trước khi chạm vào SQLite trên Flash
            if self.is_clock_valid(ts):
                self.conn.execute(
                    "INSERT INTO sensor_readings (timestamp, temperature, air_humidity, soil_humidity, face_state) "
                    "VALUES (?, ?, ?, ?, ?)",
                    (ts, float(temp), float(air), float(soil), face),
                )
                self.conn.commit()
                # Chỉ cập nhật mốc throttle sau khi INSERT + commit thành công
                self.last_db_insert_mono = now_mono
                db_inserted = True
            else:
                # Ghi log cảnh báo ra journald (flush=True) và bỏ qua INSERT khi đồng hồ chưa có NTP/RTC
                print(f"[DB] Bỏ qua INSERT sensor_readings vì đồng hồ chưa đồng bộ NTP/RTC ({ts})", flush=True)

        return face, db_inserted, pump_logged

    def run_maintenance(self) -> dict:
        """
        Tác vụ bảo trì định kỳ mỗi 24 giờ (chống đầy thẻ nhớ / ENOSPC khi chạy nhiều năm):
          1. Xóa các bản ghi `sensor_readings` và `watering_log` cũ hơn `retention_days` (mặc định 90 ngày).
          2. Chạy `PRAGMA incremental_vacuum(64)` trả lại tối đa 64 trang trống cho OS mà không khóa DB lâu.
          3. Chạy `PRAGMA wal_checkpoint(TRUNCATE)` gộp file `-wal` về file `.db` chính và cắt kích thước `-wal` về 0.
        """
        # Tính mốc cắt thời gian theo chuẩn ISO-8601 (so sánh chuỗi trực tiếp tận dụng chỉ mục B-Tree)
        cutoff = (datetime.datetime.now() - datetime.timedelta(days=self.retention_days)).strftime(
            "%Y-%m-%dT%H:%M:%S"
        )
        # Xóa dữ liệu cảm biến quá hạn lưu trữ 90 ngày
        cur1 = self.conn.execute("DELETE FROM sensor_readings WHERE timestamp < ?", (cutoff,))
        # Xóa lịch sử phiên tưới quá hạn lưu trữ 90 ngày
        cur2 = self.conn.execute("DELETE FROM watering_log WHERE start_time < ?", (cutoff,))
        self.conn.commit()
        # Thu hồi dần các page trống về hệ điều hành (tương thích với PRAGMA auto_vacuum=INCREMENTAL)
        self.conn.execute("PRAGMA incremental_vacuum(64);")
        # Hợp nhất toàn bộ khung WAL vào file DB chính và cắt ngắn file sensor_data.db-wal về 0 byte
        self.conn.execute("PRAGMA wal_checkpoint(TRUNCATE);")
        # Đặt lại mốc thời gian đơn điệu cho chu kỳ bảo trì 24 giờ tiếp theo
        self.last_maintenance_mono = time.monotonic()
        return {
            "pruned_readings": int(cur1.rowcount or 0),
            "pruned_watering": int(cur2.rowcount or 0),
            "cutoff": cutoff,
        }

    def handle_chart_req(self, chart_type: int, range_mode: str, value: str = "") -> dict:
        """
        Truy vấn dữ liệu chuỗi thời gian từ `sensor_readings`, lấy mẫu giảm điểm về tối đa
        120 điểm, dựng 6 nhãn trục X, đóng gói nhị phân 600B + CRC32, ghi nguyên tử ra
        `/run/ce224/chart.bin` và đánh thức `ce224_hmi`.

        Hỗ trợ 4 chế độ khung thời gian (`range_mode`):
          - `TIME` : Từ mốc `HH:MM:SS` hôm nay -> thời điểm hiện tại (nhãn X dạng HH:MM).
          - `DAYS` : Từ `00:00:00` của `N` ngày trước (1..30) -> hiện tại (nhãn X dạng DD/MM).
          - `TODAY`: Toàn bộ ngày hôm nay từ `00:00:00` -> hiện tại (nhãn X dạng HH:MM).
          - Khác   : Xem theo một ngày cụ thể `YYYY-MM-DD` (dùng toán tử LIKE tiền tố).
        """
        # Ánh xạ whitelisting chống SQL Injection khi nội suy tên cột vào câu SELECT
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

        # Cờ quyết định định dạng nhãn trục X: nhiều ngày dùng DD/MM, trong ngày dùng HH:MM
        is_multi_day = False
        if rmode == "TIME":
            # Chuẩn hóa mốc giờ nhập từ UI TIME_PICK về HH:MM:SS an toàn
            hms = _normalize_hms(value or "00:00:00")
            start_iso = f"{today_iso}T{hms}"
            chart_date = f"{today_date.strftime('%d/%m')} {hms[:5]}-Nay"
            # Truy vấn khoảng [start_iso .. now_iso] sử dụng chỉ mục idx_timestamp, sắp tăng dần
            rows = self.conn.execute(
                f"SELECT timestamp, {col} FROM sensor_readings "
                "WHERE timestamp >= ? AND timestamp <= ? ORDER BY timestamp ASC, id ASC",
                (start_iso, now_iso),
            ).fetchall()
        elif rmode == "DAYS":
            # Chế độ nhiều ngày: ép hiển thị trục X dạng ngày/tháng (DD/MM)
            is_multi_day = True
            try:
                n_days = int(value)
            except (TypeError, ValueError):
                n_days = 1
            # Kẹp cứng phạm vi số ngày hợp lệ [1..30] khớp với UI DAYS_PICK
            n_days = max(1, min(30, n_days))
            start_day_dt = today_date - datetime.timedelta(days=n_days)
            start_iso = f"{start_day_dt.isoformat()}T00:00:00"
            chart_date = f"{n_days}ng ({start_day_dt.strftime('%d/%m')})"
            rows = self.conn.execute(
                f"SELECT timestamp, {col} FROM sensor_readings "
                "WHERE timestamp >= ? AND timestamp <= ? ORDER BY timestamp ASC, id ASC",
                (start_iso, now_iso),
            ).fetchall()
        elif rmode == "TODAY" or not rmode:
            # Mặc định: lấy dữ liệu từ 00:00:00 hôm nay cho tới hiện tại
            start_iso = f"{today_iso}T00:00:00"
            chart_date = f"{today_date.strftime('%d/%m')} 00:00-Nay"
            rows = self.conn.execute(
                f"SELECT timestamp, {col} FROM sensor_readings "
                "WHERE timestamp >= ? AND timestamp <= ? ORDER BY timestamp ASC, id ASC",
                (start_iso, now_iso),
            ).fetchall()
        else:
            # Nhánh tương thích cũ: lọc theo tiền tố ngày cụ thể (vd "2026-05-01")
            date_iso = value if value else rmode
            chart_date = date_iso[:31]
            rows = self.conn.execute(
                f"SELECT timestamp, {col} FROM sensor_readings "
                "WHERE timestamp LIKE ? ORDER BY timestamp ASC, id ASC",
                (f"{date_iso}%",),
            ).fetchall()

        # Tăng số thứ tự biểu đồ lên 1 cho mọi yêu cầu (cả thành công lẫn rỗng) để HMI nhận biết phản hồi mới
        self.chart_seq += 1

        if not rows:
            # Không có bản ghi nào trong khung chọn -> đóng gói blob trạng thái CHART_STATUS_ERROR (3)
            blob = pack_chart_blob(
                chart_seq=self.chart_seq,
                chart_type=chart_type,
                chart_status=CHART_STATUS_ERROR,
                chart_count=0,
                chart_min=0.0,
                chart_max=0.0,
                chart_date=chart_date,
                values=[],
                ticks=["--:--"] * CHART_X_TICKS,
            )
            # Vẫn ghi nguyên tử xuống chart.bin để cơ chế polling dự phòng trên HMI phát hiện chart_seq đổi
            write_chart_blob_atomic(self.chart_bin_path, blob)
            # Bắn thông báo DGRAM đánh thức HMI hiển thị "Không có dữ liệu!"
            self.notify_hmi(f"CHART_ERR {self.chart_seq}")
            return {
                "status": "empty",
                "chart_seq": self.chart_seq,
                "chart_status": CHART_STATUS_ERROR,
                "count": 0,
            }

        # Hạ mẫu đều (Uniform Downsampling) khi số dòng vượt quá 120 điểm (vd xem 30 ngày ~ 8,640 dòng):
        # Công thức round(i * (N-1) / (120-1)) giữ nguyên chính xác điểm ĐẦU (i=0) và điểm CUỐI (i=119)
        if len(rows) > MAX_CHART_POINTS:
            rows = [
                rows[round(i * (len(rows) - 1) / (MAX_CHART_POINTS - 1))]
                for i in range(MAX_CHART_POINTS)
            ]

        # Trích xuất mảng giá trị số thực để nạp vào float chart_values[120]
        values = [float(r[1]) for r in rows]
        # Tạo đúng 6 nhãn mốc thời gian phân bố đều dọc trục X (từ điểm 0 tới điểm cuối len(rows)-1)
        ticks = []
        for k in range(CHART_X_TICKS):
            idx = round((k * (len(rows) - 1)) / max(1, CHART_X_TICKS - 1))
            ts = str(rows[idx][0])
            if is_multi_day and len(ts) >= 10:
                # Cắt từ "YYYY-MM-DDTHH:MM:SS" -> "DD/MM" cho chế độ nhiều ngày
                ticks.append(f"{ts[8:10]}/{ts[5:7]}")
            else:
                # Cắt từ "YYYY-MM-DDTHH:MM:SS" -> "HH:MM" cho chế độ trong ngày
                ticks.append(ts[11:16] if len(ts) >= 16 else ts[:5])

        # Đóng gói trọn gói 600 bytes kèm thống kê min/max và mã toàn vẹn IEEE CRC32
        blob = pack_chart_blob(
            chart_seq=self.chart_seq,
            chart_type=chart_type,
            chart_status=CHART_STATUS_READY,
            chart_count=len(values),
            chart_min=min(values),
            chart_max=max(values),
            chart_date=chart_date,
            values=values,
            ticks=ticks,
        )
        # Ghi nguyên tử xuống /run/ce224/chart.bin trước khi báo HMI (đảm bảo khi HMI thức dậy file đã sẵn sàng)
        write_chart_blob_atomic(self.chart_bin_path, blob)
        # Gửi gói wakeup DGRAM tới ce224_hmi để mở ngay màn hình UI_STATE_CHART_VIEW
        self.notify_hmi(f"CHART_READY {self.chart_seq}")
        return {
            "status": "ok",
            "chart_seq": self.chart_seq,
            "chart_status": CHART_STATUS_READY,
            "count": len(values),
            "min": min(values),
            "max": max(values),
            "last": values[-1],
        }

    def process_message(self, raw_line: str) -> dict:
        """
        Bộ phân tuyến thông điệp (Protocol Dispatcher) cho từng dòng nhận trên `/run/ce224/db.sock`.
        Hỗ trợ song song 2 giao thức giúp tương thích cả client C tốc độ cao lẫn JSON linh hoạt:
          1. Giao thức JSON-Line (bắt đầu bằng '{'): dùng bởi `ce224_tcp_server` & script test.
          2. Giao thức Text gọn nhẹ:
               - `CHART_REQ <type> [TODAY | TIME HH:MM:SS | DAYS N | YYYY-MM-DD]` (từ `ipc_client.c`)
               - `SENSOR_INSERT <temp> <air> <soil> [timestamp]` (chèn cưỡng bức cho test/CLI)
               - `PING` (kiểm tra sống còn của dịch vụ)
        """
        raw = raw_line.strip()
        if not raw:
            # Bỏ qua dòng trắng / ký tự xuống dòng thừa
            return {"status": "ignored"}

        # Nhánh 1: Thông điệp định dạng JSON Object
        if raw.startswith("{"):
            try:
                obj = json.loads(raw)
            except ValueError as exc:
                return {"status": "error", "msg": str(exc)}
            if not isinstance(obj, dict):
                return {"status": "error", "msg": "JSON root must be object"}
            return self._process_json(obj)

        # Nhánh 2: Thông điệp lệnh văn bản phân tách bằng dấu cách
        parts = raw.split()
        cmd = parts[0].upper()
        if cmd == "CHART_REQ" and len(parts) >= 2:
            # Phân tích cú pháp rút gọn lẫn cú pháp đầy đủ từ ipc_client.c
            ctype = int(parts[1])
            if len(parts) >= 4:
                # Dạng đầy đủ: CHART_REQ <type> <TIME|DAYS|DATE> <value>
                return self.handle_chart_req(ctype, parts[2], parts[3])
            if len(parts) == 3:
                # Dạng 3 tham số: tự suy luận chế độ dựa trên hình thái đối số thứ 3
                arg = parts[2].upper()
                if arg == "TODAY":
                    return self.handle_chart_req(ctype, "TODAY", "")
                if ":" in parts[2]:
                    return self.handle_chart_req(ctype, "TIME", parts[2])
                if parts[2].isdigit():
                    return self.handle_chart_req(ctype, "DAYS", parts[2])
                return self.handle_chart_req(ctype, "DATE", parts[2])
            # Dạng tối giản `CHART_REQ <type>`: mặc định xem ngày hôm nay
            return self.handle_chart_req(ctype, "TODAY", "")
        if cmd == "SENSOR_INSERT" and len(parts) >= 4:
            # Chèn trực tiếp 1 bản ghi cảm biến (persist=True bỏ qua bộ đếm throttle 5 phút)
            ts = parts[4] if len(parts) >= 5 else None
            face, inserted, _ = self.handle_sensor_live(
                float(parts[1]), float(parts[2]), float(parts[3]),
                persist=True, timestamp_str=ts, source="MANUAL_INSERT",
            )
            return {"status": "ok", "db_inserted": inserted, "face_state": face}
        if cmd == "PING":
            return {"status": "ok", "msg": "PONG"}
        return {"status": "error", "msg": f"Unknown command: {cmd}"}

    def _process_json(self, obj: dict) -> dict:
        """
        Xử lý các bản tin JSON RPC từ `ce224_tcp_server` và công cụ quản trị:
          - `sensor_live` / `sensor` / `insert`: lưu telemetry (có throttle 5p trừ `insert`) & bắt cạnh bơm.
          - `pump_event` : ghi nhận sự kiện bật/tắt bơm phát sinh từ lệnh điều khiển HMI/Web.
          - `mode_event` : xác nhận sự kiện chuyển chế độ (không gây ghi Flash vô ích).
          - `chart`      : kích hoạt truy vấn biểu đồ và xuất `/run/ce224/chart.bin`.
          - `maintenance`: cho phép kích hoạt dọn DB 90 ngày + checkpoint WAL theo yêu cầu.
          - `ping`       : health-check trả về `PONG`.
        """
        # Chấp nhận cả khóa 'action' lẫn 'cmd' để tương thích nhiều client khác nhau
        action = str(obj.get("action", obj.get("cmd", ""))).lower().strip()
        source = str(obj.get("source", "TCP")).upper()

        if action in ("sensor_live", "sensor", "insert"):
            # Hỗ trợ cấu trúc JSON phẳng lẫn JSON lồng trong khóa "sensors" / "data"
            d = obj.get("sensors", obj.get("data", obj))
            temp = float(d.get("temperature", d.get("temp")))
            air = float(d.get("air_humidity", d.get("humidity", d.get("hum"))))
            soil = float(d.get("soil_humidity", d.get("soil_moisture", d.get("soil"))))
            face_in = obj.get("face_state")
            motor = obj.get("motor_state", d.get("motor_state"))
            auto = int(obj.get("auto_mode", d.get("auto_mode", 0)) or 0)
            pump_changed = bool(obj.get("pump_changed", False))
            # Hành động 'insert' luôn ép ghi DB; 'sensor_live' tôn trọng throttle 5 phút
            persist = True if action == "insert" else obj.get("persist")
            ts = obj.get("timestamp") or d.get("timestamp")
            face, inserted, pump_logged = self.handle_sensor_live(
                temp=temp,
                air=air,
                soil=soil,
                face_state=int(face_in) if face_in is not None else None,
                motor_state=int(motor) if motor is not None else None,
                auto_mode=auto,
                pump_changed=pump_changed,
                persist=persist,
                timestamp_str=ts,
                source=source,
            )
            return {
                "status": "ok",
                "db_inserted": inserted,
                "pump_logged": pump_logged,
                "face_state": face,
            }

        if action == "pump_event":
            # Sự kiện điều khiển bơm trực tiếp từ TCP server (HMI/Web gửi tới ctrl.sock -> báo sang db.sock)
            ts = obj.get("timestamp") or datetime.datetime.now().strftime("%Y-%m-%dT%H:%M:%S")
            motor = int(obj.get("motor_state", obj.get("state", 0)))
            auto = int(obj.get("auto_mode", 0))
            # Dùng độ ẩm đất gần nhất được cache trong RAM nếu gói pump_event không đính kèm
            soil = float(obj.get("soil_humidity", self.last_soil_humidity))
            logged = self.record_pump_transition(motor, auto, soil, source, ts)
            return {"status": "ok", "pump_logged": logged}

        if action == "mode_event":
            # Chỉ lưu dấu mốc chuyển chế độ nếu bơm đang chạy hoặc trả OK (không ghi Flash vô ích)
            return {"status": "ok"}

        if action == "chart":
            # Yêu cầu dựng biểu đồ qua JSON RPC (thay thế tương đương cho lệnh text CHART_REQ)
            ctype = int(obj.get("type", 0))
            rmode = str(obj.get("range_mode", "TODAY"))
            val = str(obj.get("value", obj.get("date", "")))
            return self.handle_chart_req(ctype, rmode, val)

        if action == "maintenance":
            # Cho phép công cụ vận hành/test kích hoạt ngay tác vụ dọn 90 ngày + WAL checkpoint
            return {"status": "ok", **self.run_maintenance()}

        if action == "ping":
            return {"status": "ok", "msg": "PONG"}

        return {"status": "error", "msg": f"Unknown action: {action}"}

    def _setup_sockets(self) -> None:
        """
        Khởi tạo 2 Unix Domain Socket và đăng ký socket lắng nghe vào `selectors`:
          - `notify_sock` (AF_UNIX SOCK_DGRAM, non-blocking): gửi gói wakeup tới HMI.
          - `server_sock` (AF_UNIX SOCK_STREAM, non-blocking, mode 0660, backlog 16):
            tiếp nhận kết nối từ `ce224_tcp_server` và `ce224_hmi`.
        """
        sock_dir = os.path.dirname(self.sock_path)
        if sock_dir:
            # Bảo đảm thư mục /run/ce224 tồn tại với quyền rwxr-x--- (0750)
            os.makedirs(sock_dir, mode=0o750, exist_ok=True)
        if os.path.exists(self.sock_path):
            # Xóa file socket cũ còn sót sau lần dừng đột ngột để tránh lỗi EADDRINUSE khi bind()
            os.unlink(self.sock_path)

        # Tạo socket datagram không khóa dùng cho notify_hmi()
        self.notify_sock = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
        self.notify_sock.setblocking(False)

        # Tạo socket stream lắng nghe tại /run/ce224/db.sock
        self.server_sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.server_sock.bind(self.sock_path)
        # Đặt quyền 0660 (owner & group ce224 đọc/ghi, chặn hoàn toàn user lạ trên hệ thống)
        os.chmod(self.sock_path, 0o660)
        # Hàng đợi tối đa 16 kết nối đồng thời chờ accept()
        self.server_sock.listen(16)
        self.server_sock.setblocking(False)

        # Chọn cơ chế ghép kênh I/O tối ưu nhất của OS (epoll trên Linux ARM64)
        self.sel = selectors.DefaultSelector()
        # Đăng ký sự kiện đọc cho server_sock kèm nhãn data="ACCEPT" để phân biệt với client
        self.sel.register(self.server_sock, selectors.EVENT_READ, data="ACCEPT")

    def _accept_client(self) -> None:
        """Chấp nhận kết nối mới tới `db.sock`, xác thực `SO_PEERCRED` rồi đưa vào vòng lặp selectors."""
        assert self.server_sock is not None and self.sel is not None
        try:
            conn, _ = self.server_sock.accept()
        except OSError:
            # Kết nối bị hủy giữa chừng hoặc EAGAIN trên socket non-blocking
            return
        # Lớp bảo mật tầng kernel: kiểm tra UID/GID của tiến trình gọi trước khi cấp bộ đệm
        if not check_peer_cred(conn):
            conn.close()
            return
        # Đặt kết nối client sang non-blocking để một client chậm không thể làm treo toàn bộ daemon
        conn.setblocking(False)
        # Cấp bộ đệm byte rỗng phục vụ lắp ghép khung dòng (newline framing) cho riêng client này
        self._client_bufs[conn] = b""
        # Đăng ký theo dõi sự kiện có dữ liệu đến (EVENT_READ) trên kết nối client
        self.sel.register(conn, selectors.EVENT_READ, data="CLIENT")

    def _close_client(self, conn: socket.socket) -> None:
        """Gỡ đăng ký client khỏi `selectors`, giải phóng bộ đệm đọc và đóng socket an toàn."""
        if self.sel is not None:
            try:
                self.sel.unregister(conn)
            except (KeyError, ValueError):
                pass
        # Thu hồi bộ đệm byte của client tránh rò rỉ RAM khi vận hành dài ngày
        self._client_bufs.pop(conn, None)
        try:
            conn.close()
        except OSError:
            pass

    def _read_client(self, conn: socket.socket) -> None:
        """
        Đọc dữ liệu không khóa từ một client, tách từng thông điệp theo ký tự xuống dòng `\\n`,
        gọi `process_message()` và trả phản hồi JSON kèm `\\n`.

        Có cơ chế bảo vệ chống cạn RAM (DoS guard): tự ngắt kết nối nếu client gửi quá 16 KB
        liên tiếp mà không có ký tự `\\n`.
        """
        try:
            chunk = conn.recv(4096)
        except OSError:
            self._close_client(conn)
            return

        if not chunk:
            # Client đã đóng đầu gửi (EOF): xử lý nốt phần dữ liệu cuối còn trong bộ đệm (nếu không kèm '\n')
            buf = self._client_bufs.get(conn, b"")
            if buf.strip():
                resp = self.process_message(buf.decode("utf-8", errors="replace"))
                try:
                    conn.sendall((json.dumps(resp) + "\n").encode("utf-8"))
                except OSError:
                    pass
            self._close_client(conn)
            return

        # Nối mảng byte vừa nhận vào bộ đệm tích lũy của client
        buf = self._client_bufs.get(conn, b"") + chunk
        if len(buf) > 16384:
            # Bảo vệ chống tràn bộ đệm: dòng lệnh vượt quá 16 KB không có '\n' -> ngắt ngay
            self._close_client(conn)
            return

        # Xử lý lần lượt mọi thông điệp hoàn chỉnh (kết thúc bằng '\n') đã tích lũy trong buf
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            if line.strip():
                resp = self.process_message(line.decode("utf-8", errors="replace"))
                try:
                    # Trả kết quả JSON theo giao thức 1-dòng-1-phản-hồi để client C đọc bằng fgets/recv
                    conn.sendall((json.dumps(resp) + "\n").encode("utf-8"))
                except OSError:
                    self._close_client(conn)
                    return

        # Giữ lại phần mảnh tin chưa hoàn chỉnh (chưa gặp '\n') cho lượt EVENT_READ tiếp theo
        self._client_bufs[conn] = buf

    def run(self) -> None:
        """
        Vòng lặp sự kiện chính (Single-Threaded Multiplexed Event Loop):
          - Ngủ hiệu suất cao trên `selectors.select(timeout=0.5)` (0% CPU lúc nhàn rỗi).
          - Định kỳ mỗi 24 giờ gọi `run_maintenance()` dọn bản ghi > 90 ngày + nén WAL.
          - Định kỳ mỗi 10 giây gửi `WATCHDOG=1` giữ nhịp sống cho systemd watchdog.
        """
        self._setup_sockets()
        assert self.sel is not None
        # Báo hiệu systemd dịch vụ đã bind socket xong và sẵn sàng phục vụ (Type=notify)
        sd_notify("READY=1")
        print(
            f"[DB] Ready v2 (Zero-SHM-Write, Zero-2s-Flash-Wear): db={self.db_path}, "
            f"interval={self.db_interval_sec:.0f}s, retention={self.retention_days}d, "
            f"sock={self.sock_path}, chart={self.chart_bin_path}",
            flush=True,
        )
        # Khởi tạo mốc đồng hồ đơn điệu cho nhịp gửi tín hiệu systemd Watchdog (10 giây/lần)
        last_wd = time.monotonic()

        while g_running:
            # Chờ sự kiện socket tối đa 0.5s để vừa phản hồi tức thì, vừa kiểm tra định kỳ cờ g_running & watchdog
            events = self.sel.select(timeout=0.5)
            for key, _mask in events:
                if key.data == "ACCEPT":
                    self._accept_client()
                else:
                    self._read_client(key.fileobj)

            # Kiểm tra chu kỳ bảo trì DB hàng ngày (86,400 giây theo CLOCK_MONOTONIC)
            now = time.monotonic()
            if (now - self.last_maintenance_mono) >= MAINTENANCE_PERIOD_SEC:
                res = self.run_maintenance()
                print(f"[DB] Daily maintenance: {res}", flush=True)

            # Gửi nhịp tim WATCHDOG=1 mỗi 10 giây (nhỏ hơn nhiều so với WatchdogSec trong unit systemd)
            if (now - last_wd) >= 10.0:
                sd_notify("WATCHDOG=1")
                last_wd = now

    def close(self) -> None:
        """Dọn dẹp toàn bộ tài nguyên theo thứ tự an toàn khi tắt dịch vụ (Graceful Shutdown)."""
        # Báo cho systemd biết tiến trình đang dừng chủ động (không phải treo/crash)
        sd_notify("STOPPING=1")
        # Đóng toàn bộ các kết nối client đang mở (duyệt trên bản sao list() vì _close_client xóa khóa dict)
        for c in list(self._client_bufs.keys()):
            self._close_client(c)
        # Đóng bộ ghép kênh selectors (giải phóng fd epoll)
        if self.sel is not None:
            self.sel.close()
            self.sel = None
        # Đóng socket lắng nghe chính
        if self.server_sock is not None:
            try:
                self.server_sock.close()
            except OSError:
                pass
            self.server_sock = None
        # Đóng socket DGRAM đánh thức HMI
        if self.notify_sock is not None:
            try:
                self.notify_sock.close()
            except OSError:
                pass
            self.notify_sock = None
        # Gỡ bỏ file đường dẫn /run/ce224/db.sock để không để lại socket mồ côi trên tmpfs
        if self.sock_path and os.path.exists(self.sock_path):
            try:
                os.unlink(self.sock_path)
            except OSError:
                pass
        # Đóng kết nối SQLite sạch sẽ (SQLite tự động thực hiện checkpoint cuối nếu là kết nối cuối)
        self.conn.close()


# ==============================================================================
# XỬ LÝ TÍN HIỆU POSIX (GRACEFUL SHUTDOWN) & ĐIỂM VÀO CHƯƠNG TRÌNH (MAIN)
# ==============================================================================
def _sig_handler(_signum, _frame) -> None:
    """
    Hàm bắt tín hiệu SIGINT (Ctrl+C) và SIGTERM (systemctl stop ce224-db).
    Chỉ hạ cờ toàn cục `g_running = False` để vòng lặp `selectors.select()` thoát
    êm ái và thực thi khối `finally: mgr.close()` đóng sạch SQLite WAL & socket.
    """
    global g_running
    g_running = False


def main() -> int:
    """Phân tích tham số CLI, thiết lập bảo mật umask/signal và khởi chạy daemon DatabaseManager."""
    # Định nghĩa các tham số dòng lệnh dùng trong systemd/ce224-db.service và kiểm thử thủ công
    parser = argparse.ArgumentParser(description="CE224 v2 SQLite WAL & Atomic Chart Service")
    parser.add_argument("--db", default=DEFAULT_DB_PATH, help="Đường dẫn file SQLite")
    parser.add_argument(
        "--db-interval",
        type=float,
        default=DEFAULT_DB_INTERVAL_SEC,
        help="Chu kỳ tối thiểu ghi sensor_readings (giây, mặc định 300s = 5 phút)",
    )
    parser.add_argument(
        "--retention-days",
        type=int,
        default=DEFAULT_RETENTION_DAYS,
        help="Số ngày giữ dữ liệu lịch sử trước khi dọn tự động (mặc định: 90)",
    )
    parser.add_argument("--sock", default=DB_SOCK_PATH, help="Unix SOCK_STREAM socket path")
    parser.add_argument("--hmi-sock", default=HMI_SOCK_PATH, help="Unix DGRAM wakeup HMI socket")
    parser.add_argument("--chart-bin", default=CHART_BIN_PATH, help="Đường dẫn tmpfs chart.bin")
    parser.add_argument("--seed", action="store_true", help="Nạp dữ liệu mẫu nếu DB trống")
    args = parser.parse_args()

    # Đăng ký hàm dừng sạch khi người dùng nhấn Ctrl+C hoặc systemd gửi lệnh dừng dịch vụ
    signal.signal(signal.SIGINT, _sig_handler)
    signal.signal(signal.SIGTERM, _sig_handler)
    # Thiết lập umask 0027 (chặt chẽ): mọi file tạo ra mặc định là 0640 (owner RW, group R, other ---)
    # và thư mục là 0750 — tăng cường cô lập quyền giữa nhóm ce224 với các user khác trên Linux
    os.umask(0o027)

    # Khởi tạo đối tượng quản trị DB theo đúng tham số CLI
    mgr = DatabaseManager(
        db_path=args.db,
        db_interval_sec=args.db_interval,
        retention_days=args.retention_days,
        sock_path=args.sock,
        hmi_sock_path=args.hmi_sock,
        chart_bin_path=args.chart_bin,
        seed_if_empty=args.seed,
    )
    try:
        # Chạy vòng lặp phục vụ sự kiện tới khi nhận tín hiệu dừng
        mgr.run()
    finally:
        # Luôn đóng socket, xóa db.sock và đóng SQLite dù thoát bình thường hay phát sinh ngoại lệ
        mgr.close()
    return 0


# Điểm vào thực thi trực tiếp khi chạy `python3 Database_manager.py` (không chạy khi bị import làm module test)
if __name__ == "__main__":
    sys.exit(main())
