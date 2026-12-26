"""
================================================================================
FILE:        web_flask/db_repo.py
MODULE:      Kho truy xuất SQLite WAL chỉ đọc (Read-Only Repository) cho Web HMI
VAI TRÒ:     Thực hiện toàn bộ truy vấn lịch sử cảm biến (`sensor_readings`),
             nhật ký tưới (`watering_log`), thống kê tổng quan DB, xuống mẫu
             biểu đồ (downsampling), xuất tệp CSV an toàn và chạy Read-Only SQL
             Explorer từ tệp SQLite WAL `/var/lib/ce224/sensor_data.db`.

SƠ ĐỒ LUỒNG DỮ LIỆU & ĐỒNG THỜI WAL (NON-BLOCKING READ):
  [Database_manager.py (Single Writer)] ──► [/var/lib/ce224/sensor_data.db (WAL)]
                                                        │
                                        Mở song song (?mode=ro + query_only=ON)
                                        Đóng ngay trong finally (0 rò rỉ FD)
                                                        ▼
                                            [web_flask/db_repo.py]
                                                        │
                                                        ▼
                                            [web_flask/app.py (/api/charts, /api/db/*)]

CAM KẾT BẢO MẬT & AN TOÀN FLASH (FLASH-SAFETY & DEFENSE-IN-DEPTH):
  1. Không ghi Flash từ tầng Web: Mọi kết nối đều dùng URI `?mode=ro`, bật
     `PRAGMA query_only = ON` và `PRAGMA busy_timeout = 5000` để đọc song song
     với `Database_manager.py` mà không xung đột khóa ghi.
  2. Chống rò rỉ tài nguyên (Zero FD Leak): Bọc kết nối bằng `@contextlib.contextmanager`
     gọi tường minh `conn.close()` trong `finally:` (khắc phục bẫy `with sqlite3.connect()`
     mặc định chỉ commit/rollback chứ không đóng kết nối -> gây `ResourceWarning`).
  3. Chống SQL Injection tuyệt đối: Tất cả API thông thường dùng 100% câu lệnh tham số
     hóa (`?`) kết hợp danh sách trắng (allowlist) cứng cho tên cột, tên bảng và hướng sắp xếp.
  4. Chống CSV Formula Injection: Mọi ô văn bản bắt đầu bằng `=`, `+`, `-`, `@`, `\\t`, `\\r`
     đều bị vô hiệu hóa bằng dấu nháy đơn `'` trước khi xuất CSV.
  5. Read-Only SQL Explorer được bảo vệ bởi **5 LỚP ĐỘC LẬP**:
       - Lớp 1: Kiểm tra đơn câu lệnh (`_strip_single_statement`) — chặn stacked queries (`;`).
       - Lớp 2: Allowlist từ khóa mở đầu (`_SQL_LEADING_OK`: `SELECT` / `WITH` / `EXPLAIN` / `PRAGMA`).
       - Lớp 3: Mở SQLite URI `?mode=ro` kết hợp `PRAGMA query_only = ON`.
       - Lớp 4: Cài đặt `conn.set_authorizer(_readonly_authorizer)` — mặc định từ chối
                mọi hành động ghi/DDL/`ATTACH`/`PRAGMA` nguy hiểm ngay ở pha biên dịch C.
       - Lớp 5: Cài đặt `conn.set_progress_handler(_progress_guard, 1000)` — ngắt cứng
                truy vấn ăn CPU/đệ quy vô hạn nếu vượt quá 50.000 lệnh máy ảo SQLite VM.

INPUT / OUTPUT:
  - Input  : Đường dẫn `db_path` từ `WebConfig` và tham số truy vấn đã truyền từ `app.py`.
  - Output : Dict JSON sẵn sàng trả HTTP API hoặc cặp `(filename, csv_text)` cho xuất CSV.

LIÊN KẾT VỚI CÁC MODULE KHÁC:
  - `web_flask/app.py`    : Khởi tạo `Ce224DbRepo` trong `create_app()`, gọi qua 6 route
                            `/api/charts`, `/api/db/overview`, `/api/db/readings`,
                            `/api/db/watering-log`, `/api/db/export`, `/api/db/query` và `/api/health`.
  - `Database_manager.py` : Tiến trình nền duy nhất có quyền ghi vào `sensor_data.db`
                            (định nghĩa schema bảng `sensor_readings` và `watering_log`).
================================================================================
"""

# ==============================================================================
# KHAI BÁO THƯ VIỆN CHUẨN PYTHON
# ==============================================================================
import contextlib                    # Tạo context manager _open_readonly() đảm bảo đóng conn trong finally
import csv                           # Ghi dữ liệu bảng sang định dạng CSV chuẩn RFC 4180
import datetime                      # Tính cửa sổ thời gian TIME/DAYS, khoảng thời lượng tưới, timestamp file CSV
import io                            # Bộ đệm chuỗi trong RAM (StringIO) để tạo nội dung CSV không cần ghi đĩa tạm
import os                            # Giữ sẵn cho tương thích hệ thống tệp
from pathlib import Path             # Chuẩn hóa đường dẫn tuyệt đối -> URI file:///...?mode=ro và đọc kích thước file
import re                            # Biểu thức chính quy kiểm tra từ khóa SQL đầu câu, ngày ISO-8601 và giờ HH:MM:SS
import sqlite3                       # Engine SQLite tích hợp (hỗ trợ URI mode=ro, authorizer và progress_handler)
import time                          # Đo thời gian thực thi truy vấn SQL Explorer (elapsedMs) bằng perf_counter()
from typing import Any, Iterator     # Chú thích kiểu dữ liệu rõ ràng cho API repository

# ==============================================================================
# DANH SÁCH TRẮNG (ALLOWLIST) CỘT CẢM BIẾN, BẢNG XUẤT CSV & PRAGMA CHỈ ĐỌC
# ==============================================================================
# Bảng ánh xạ khóa metric phía API -> bộ 3 (tên_cột_SQL_hợp_lệ, nhãn_tiếng_Việt, đơn_vị_đo)
METRIC_COLUMNS: dict[str, tuple[str, str, str]] = {
    "temperature": ("temperature", "Nhiệt độ", "°C"),
    "air_humidity": ("air_humidity", "Độ ẩm không khí", "%"),
    "soil_humidity": ("soil_humidity", "Độ ẩm đất", "%"),
}

# Danh sách trắng các bảng được phép tải xuống CSV (chống tiêm tên bảng hệ thống như sqlite_master)
EXPORT_TABLES = frozenset({"sensor_readings", "watering_log"})

# Danh sách trắng các lệnh PRAGMA chỉ đọc có nhận đối số (ví dụ: PRAGMA table_info('sensor_readings'))
ALLOWED_READONLY_PRAGMAS_WITH_ARG = frozenset(
    {"table_info", "table_xinfo", "index_list", "index_info", "foreign_key_list"}
)
# Danh sách trắng các lệnh PRAGMA chỉ đọc KHÔNG đối số (bắt buộc arg2 is None để chặn dạng gán giá trị)
ALLOWED_READONLY_PRAGMAS_NO_ARG = frozenset(
    {"table_list", "database_list", "journal_mode", "page_count", "page_size", "freelist_count"}
)

# ==============================================================================
# BIỂU THỨC CHÍNH QUY XÁC THỰC ĐẦU VÀO (SQL LEADING KEYWORD & NGÀY/GIỜ)
# ==============================================================================
# Lớp bảo vệ 2 của SQL Explorer: câu lệnh hợp lệ bắt buộc mở đầu bằng SELECT, WITH, EXPLAIN hoặc PRAGMA
_SQL_LEADING_OK = re.compile(r"^\s*(SELECT|WITH|EXPLAIN|PRAGMA)\b", re.IGNORECASE)
# Kiểm tra chuỗi lọc ngày/giờ ISO-8601: chấp nhận YYYY-MM-DD hoặc YYYY-MM-DD[T ]HH:MM[:SS]
_ISO_DATE_RE = re.compile(r"^\d{4}-\d{2}-\d{2}(?:[T ]\d{2}:\d{2}(?::\d{2})?)?$")
# Kiểm tra chuỗi giờ đầu vào startTime cho biểu đồ chế độ TIME: HH:MM hoặc HH:MM:SS (1..2 chữ số)
_HMS_RE = re.compile(r"^(\d{1,2}):(\d{1,2})(?::(\d{1,2}))?$")


# ==============================================================================
# NGOẠI LỆ NGHIỆP VỤ CHO READ-ONLY SQL EXPLORER
# ==============================================================================
class SqlQueryError(ValueError):
    """
    Ngoại lệ có cấu trúc ném ra khi câu SQL người dùng gửi vi phạm quy tắc chỉ đọc,
    vượt giới hạn tài nguyên hoặc sai cú pháp.

    Tầng route `POST /api/db/query` trong `app.py` bắt ngoại lệ này để ánh xạ
    trực tiếp sang phong bì JSON lỗi chuẩn `{"ok": false, "error": {...}}` với
    đúng mã trạng thái HTTP (`400`, `403`, hoặc `422`).

    Thuộc tính:
        code (str): Mã lỗi định danh máy (ví dụ `VALIDATION_ERROR`, `FORBIDDEN_SQL`,
            `QUERY_TIMEOUT`, `SQL_ERROR`).
        message (str): Thông báo lỗi tiếng Việt an toàn để hiển thị cho người dùng.
        status_code (int): Mã HTTP phản hồi tương ứng (mặc định `422`).
    """

    def __init__(self, code: str, message: str, status_code: int = 422):
        # Gọi hàm khởi tạo ValueError cha với chuỗi thông báo để tương thích log/traceback chuẩn
        super().__init__(message)
        # Lưu mã lỗi chuẩn hóa cho client frontend xử lý logic hiển thị
        self.code = code
        # Lưu mô tả tiếng Việt chi tiết
        self.message = message
        # Lưu mã HTTP status code sẽ trả về từ Flask
        self.status_code = status_code


# ==============================================================================
# CONTEXT MANAGER MỞ KẾT NỐI SQLITE CHỈ ĐỌC AN TOÀN (KHÔNG RÒ RỈ FD)
# ==============================================================================
@contextlib.contextmanager
def _open_readonly(db_path: str, timeout_ms: int = 5000) -> Iterator[sqlite3.Connection]:
    """
    Mở kết nối SQLite ở chế độ chỉ đọc tuyệt đối (`?mode=ro` + `PRAGMA query_only=ON`)
    và đảm bảo đóng kết nối tường minh trong `finally:` để tránh rò rỉ file descriptor.

    Lưu ý kỹ thuật cực kỳ quan trọng:
      Trong thư viện `sqlite3` của Python, câu lệnh `with sqlite3.connect(...) as conn:`
      CHỈ tự động commit/rollback transaction khi thoát khối chứ KHÔNG gọi `conn.close()`.
      Trên tiến trình web chạy 24/7 ở bo mạch nhúng, việc không đóng kết nối sẽ gây ra
      `ResourceWarning: unclosed database` và cạn kiệt file descriptor (EMFILE). Do đó
      hàm này dùng `@contextlib.contextmanager` để chắc chắn 100% gọi `conn.close()`.

    Args:
        db_path (str): Đường dẫn tệp cơ sở dữ liệu SQLite (`.db`).
        timeout_ms (int): Thời gian chờ khóa WAL tối đa (ms) trước khi báo bận (mặc định 5000 ms).

    Yields:
        sqlite3.Connection: Kết nối SQLite chỉ đọc đã cấu hình `row_factory = sqlite3.Row`.

    Raises:
        FileNotFoundError: Nếu tệp CSDL chưa tồn tại trên đĩa (không tự tạo tệp rỗng!).
    """
    # Chuyển sang đường dẫn tuyệt đối (resolve symlink) để xây dựng chuẩn file URI
    resolved = Path(db_path).resolve()
    # Kiểm tra tệp tồn tại trước khi mở nhằm trả lỗi 503 DB_UNAVAILABLE rõ ràng
    if not resolved.exists():
        raise FileNotFoundError(f"SQLite database not found: {db_path}")
    # Lớp bảo vệ 3a: gắn tham số URI `?mode=ro` yêu cầu nhân SQLite mở tệp ở chế độ Read-Only
    uri = f"{resolved.as_uri()}?mode=ro"
    # Mở kết nối bằng chế độ URI kèm timeout mức Python (giây) cho các lần chờ khóa WAL
    conn = sqlite3.connect(uri, uri=True, timeout=timeout_ms / 1000.0)
    try:
        # Bật sqlite3.Row để truy cập cột vừa theo tên (`r["temperature"]`) vừa theo chỉ số
        conn.row_factory = sqlite3.Row
        # Đặt thời gian chờ ở tầng C SQLite khi Database_manager.py đang thực hiện checkpoint WAL
        conn.execute(f"PRAGMA busy_timeout = {int(timeout_ms)};")
        # Lớp bảo vệ 3b: khóa cứng chế độ chỉ đọc ở mức kết nối SQLite (mọi lệnh ghi đều thất bại)
        conn.execute("PRAGMA query_only = ON;")
        # Bàn giao kết nối an toàn cho khối `with _open_readonly(...) as conn:` bên gọi
        yield conn
    finally:
        # BẮT BUỘC đóng kết nối giải phóng FD ngay cả khi truy vấn bên trong phát sinh ngoại lệ
        conn.close()


# ==============================================================================
# CÁC HÀM TIỆN ÍCH XỬ LÝ THỜI GIAN, CHỐNG CSV INJECTION, DOWNSAMPLING & THỐNG KÊ
# ==============================================================================
def _normalize_hms(raw: str) -> str:
    """
    Kiểm tra tính hợp lệ và chuẩn hóa chuỗi giờ bắt đầu sang định dạng 2 chữ số `HH:MM:SS`.

    Args:
        raw (str): Chuỗi giờ từ query string `startTime` (ví dụ `"8:5"` hoặc `"08:30:15"`).

    Returns:
        str: Chuỗi chuẩn 8 ký tự `"HH:MM:SS"` (ví dụ `"08:05:00"`) để so sánh chuỗi ISO-8601.

    Raises:
        ValueError: Nếu sai định dạng regex hoặc giờ/phút/giây vượt ngoài phạm vi đồng hồ 24h.
    """
    # Đối chiếu mẫu HH:MM hoặc HH:MM:SS sau khi loại bỏ khoảng trắng thừa hai đầu
    match = _HMS_RE.match((raw or "").strip())
    if not match:
        raise ValueError("startTime phải có dạng HH:MM hoặc HH:MM:SS")
    # Tách giờ, phút, giây (nếu không truyền giây thì mặc định = 0)
    hh = int(match.group(1))
    mm = int(match.group(2))
    ss = int(match.group(3) or "0")
    # Kiểm tra biên vật lý của đồng hồ 24 giờ
    if not (0 <= hh <= 23 and 0 <= mm <= 59 and 0 <= ss <= 59):
        raise ValueError("startTime ngoài phạm vi hợp lệ (00:00:00..23:59:59)")
    # Định dạng đệm số 0 đứng trước để so sánh thứ tự từ điển khớp hoàn toàn với timestamp ISO-8601
    return f"{hh:02d}:{mm:02d}:{ss:02d}"


def _sanitize_csv_cell(value: Any) -> Any:
    """
    Vô hiệu hóa lỗ hổng CSV Formula Injection (Excel / LibreOffice DDE Injection).

    Cơ chế bảo mật:
      Khi người dùng mở tệp CSV tải về bằng Excel hoặc LibreOffice Calc, bất kỳ ô
      văn bản nào bắt đầu bằng ký tự `=`, `+`, `-`, `@`, Tab (`\\t`) hoặc CR (`\\r`)
      có thể bị phần mềm bảng tính thực thi như công thức hoặc lệnh DDE nguy hiểm
      (ví dụ nguồn tưới giả mạo `"=WEB+1"`). Hàm này giữ nguyên kiểu số thuần túy
      (`int`, `float`) và chèn dấu nháy đơn `'` vào trước mọi chuỗi nguy hiểm để ép
      bảng tính hiển thị đúng dạng văn bản tĩnh.

    Args:
        value (Any): Giá trị thô của một ô lấy từ kết quả truy vấn SQLite.

    Returns:
        Any: Giá trị đã làm sạch an toàn sẵn sàng truyền cho `csv.writer.writerow()`.
    """
    # Chuyển giá trị NULL SQL thành chuỗi rỗng trong tệp CSV
    if value is None:
        return ""
    # Số nguyên / số thực (nhiệt độ, độ ẩm, ID) là an toàn -> giữ nguyên để bảng tính vẽ đồ thị dễ dàng
    if isinstance(value, (int, float)):
        return value
    # Chuyển các kiểu còn lại về chuỗi và kiểm tra ký tự đầu tiên có thuộc nhóm kích hoạt công thức hay không
    text = str(value)
    if text and text[0] in ("=", "+", "-", "@", "\t", "\r"):
        # Thêm tiền tố dấu nháy đơn "'" vô hiệu hóa thực thi công thức khi mở bằng Excel/Calc
        return "'" + text
    return text


def _downsample_rows(rows: list[sqlite3.Row], max_points: int) -> list[dict[str, Any]]:
    """
    Giảm mật độ điểm thời gian (Bucket Averaging Downsampling) cho đồ thị SVG trên Web HMI.

    Thuật toán thiết kế tối ưu cho biểu đồ lịch sử nhiều ngày (tối đa 30 ngày):
      - Nếu tổng số bản ghi <= `max_points` (hoặc `max_points < 3`): giữ nguyên toàn bộ điểm gốc.
      - Nếu vượt quá `max_points`:
          1. **Bảo toàn tuyệt đối điểm đầu tiên và điểm cuối cùng** (không làm trung bình
             biên để giữ nguyên mốc thời gian bắt đầu/kết thúc và giá trị mới nhất).
          2. Chia tập các điểm ở giữa (`rows[1:-1]`) thành đúng `max_points - 2` giỏ (bucket)
             đều nhau theo chỉ số.
          3. Với mỗi bucket: chọn `timestamp` của điểm chính giữa bucket và lấy trung bình
             cộng làm tròn 2 chữ số cho cả 3 đại lượng (`temperature`, `air_humidity`, `soil_humidity`).

    Args:
        rows (list[sqlite3.Row]): Danh sách bản ghi gốc đã sắp xếp tăng dần theo thời gian.
        max_points (int): Số điểm tối đa mong muốn trên biểu đồ (đã được kẹp trong `[10..500]`).

    Returns:
        list[dict[str, Any]]: Danh sách điểm đã xuống mẫu, sẵn sàng gửi JSON tới client SVG chart.
    """
    total = len(rows)
    # Trường hợp số điểm ít hơn hoặc bằng giới hạn (hoặc không đủ 3 điểm để chia biên + bucket) -> trả nguyên bản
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

    # Giữ nguyên chính xác điểm đầu tiên (mốc mở đầu chuỗi thời gian)
    out: list[dict[str, Any]] = [
        {
            "timestamp": str(rows[0]["timestamp"]),
            "temperature": round(float(rows[0]["temperature"]), 2),
            "air_humidity": round(float(rows[0]["air_humidity"]), 2),
            "soil_humidity": round(float(rows[0]["soil_humidity"]), 2),
        }
    ]
    # Tách phần thân giữa (loại bỏ điểm đầu và điểm cuối) để chia giỏ lấy trung bình
    interior = rows[1:-1]
    # Số giỏ trung gian = max_points - 2 (vì đã dành 2 vị trí cho điểm đầu và điểm cuối)
    buckets = max_points - 2
    # Bước nhảy thực (float) giúp phân bổ số mẫu đồng đều giữa các giỏ ngay cả khi không chia hết
    step = len(interior) / float(buckets)
    for idx in range(buckets):
        # Xác định khoảng chỉ số [lo, hi) của bucket thứ idx; đảm bảo mỗi bucket có ít nhất 1 phần tử
        lo = int(idx * step)
        hi = max(lo + 1, int((idx + 1) * step))
        chunk = interior[lo:hi]
        # Lấy mốc timestamp đại diện là phần tử chính giữa của bucket
        mid = chunk[len(chunk) // 2]
        n = float(len(chunk))
        # Ghi nhận điểm tổng hợp trung bình cộng cho cả 3 kênh cảm biến
        out.append(
            {
                "timestamp": str(mid["timestamp"]),
                "temperature": round(sum(float(r["temperature"]) for r in chunk) / n, 2),
                "air_humidity": round(sum(float(r["air_humidity"]) for r in chunk) / n, 2),
                "soil_humidity": round(sum(float(r["soil_humidity"]) for r in chunk) / n, 2),
            }
        )
    # Giữ nguyên chính xác điểm cuối cùng (mẫu đo gần thời điểm hiện tại nhất)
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
    """
    Tính bộ chỉ số thống kê mô tả (`min`, `max`, `avg`, `last`) trên dãy số thực gốc.

    Luôn được gọi trên toàn bộ dữ liệu thô TRƯỚC khi downsampling để các đỉnh/đáy
    (`min`/`max`) hiển thị trên thẻ thống kê chính xác 100%, không bị làm phẳng.

    Args:
        values (list[float]): Danh sách giá trị đo thô đã sắp xếp theo thời gian tăng dần.

    Returns:
        dict[str, float | None]: Từ điển chứa 4 khóa `min`, `max`, `avg`, `last` (hoặc `None` nếu rỗng).
    """
    if not values:
        return {"min": None, "max": None, "avg": None, "last": None}
    return {
        "min": round(min(values), 2),                      # Giá trị nhỏ nhất trong khoảng lọc
        "max": round(max(values), 2),                      # Giá trị lớn nhất trong khoảng lọc
        "avg": round(sum(values) / float(len(values)), 2), # Trung bình cộng toàn khoảng lọc
        "last": round(values[-1], 2),                      # Giá trị đo mới nhất ở cuối khoảng
    }


# ==============================================================================
# LỚP BẢO VỆ 1, 2 & 4 CỦA READ-ONLY SQL EXPLORER
# ==============================================================================
def _strip_single_statement(sql: str) -> str:
    """
    Thực thi **Lớp bảo vệ 1** (chặn stacked queries) và **Lớp bảo vệ 2** (allowlist từ khóa đầu)
    cho câu lệnh SQL người dùng nhập vào Read-Only SQL Explorer.

    Quy trình kiểm duyệt:
      1. Kiểm tra không rỗng và không vượt quá giới hạn độ dài `4000` ký tự.
      2. Cho phép và tước bỏ tối đa MỘT dấu chấm phẩy `;` ở cuối câu lệnh.
      3. Chạy máy trạng thái phân tích từ vựng từng ký tự (character-by-character scanner)
         theo dõi ngữ cảnh nháy đơn `'...'` (hỗ trợ escape `''`) và nháy kép `"..."`
         (hỗ trợ escape `""`): nếu phát hiện bất kỳ dấu `;` nào nằm ngoài chuỗi ký tự
         thì chặn ngay với mã lỗi `403 FORBIDDEN_SQL` (chống `SELECT 1; DROP TABLE ...`).
      4. Kiểm tra từ khóa mở đầu bằng `_SQL_LEADING_OK` — chỉ cho phép `SELECT`, `WITH`,
         `EXPLAIN` hoặc `PRAGMA`.

    Args:
        sql (str): Chuỗi SQL thô người dùng gửi qua `POST /api/db/query`.

    Returns:
        str: Chuỗi đơn câu lệnh SQL đã được làm sạch dấu `;` cuối và vượt qua Lớp 1 & 2.

    Raises:
        SqlQueryError: Mã `422 VALIDATION_ERROR` nếu rỗng/quá dài, hoặc `403 FORBIDDEN_SQL`
            nếu chứa nhiều câu lệnh hay mở đầu bằng từ khóa bị cấm.
    """
    # Loại bỏ khoảng trắng/xuống dòng dư thừa ở hai đầu chuỗi SQL
    cleaned = (sql or "").strip()
    if not cleaned:
        raise SqlQueryError("VALIDATION_ERROR", "Câu lệnh SQL không được để trống.", 422)
    # Giới hạn độ dài 4000 ký tự để tránh câu truy vấn phình lớn gây tốn CPU phân tích
    if len(cleaned) > 4000:
        raise SqlQueryError("VALIDATION_ERROR", "Câu lệnh SQL vượt quá 4000 ký tự.", 422)

    # Cho phép người dùng gõ dấu ';' kết thúc quen thuộc, nhưng chỉ tước đúng 1 dấu cuối cùng
    if cleaned.endswith(";"):
        cleaned = cleaned[:-1].rstrip()
    if not cleaned:
        raise SqlQueryError("VALIDATION_ERROR", "Câu lệnh SQL không hợp lệ.", 422)

    # Lớp bảo vệ 1: Quét từng ký tự phát hiện dấu ';' còn sót ngoài chuỗi literal (stacked queries)
    in_single = False  # True khi con trỏ đang nằm bên trong chuỗi nháy đơn SQL '...'
    in_double = False  # True khi con trỏ đang nằm bên trong định danh nháy kép SQL "..."
    i = 0
    n = len(cleaned)
    while i < n:
        ch = cleaned[i]
        if in_single:
            # Quy ước chuẩn SQL: cặp nháy đơn liên tiếp '' là ký tự nháy đơn escaped, không kết thúc chuỗi
            if ch == "'" and i + 1 < n and cleaned[i + 1] == "'":
                i += 2
                continue
            if ch == "'":
                in_single = False
        elif in_double:
            # Quy ước chuẩn SQL: cặp nháy kép liên tiếp "" là ký tự nháy kép escaped trong định danh
            if ch == '"' and i + 1 < n and cleaned[i + 1] == '"':
                i += 2
                continue
            if ch == '"':
                in_double = False
        else:
            # Đang ở ngoài chuỗi -> chuyển trạng thái khi gặp nháy mở, hoặc chặn ngay nếu gặp ';'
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

    # Lớp bảo vệ 2: Chỉ cho phép câu lệnh mở đầu bằng từ khóa chỉ đọc trong allowlist regex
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
    """
    **Lớp bảo vệ 4** (SQLite C Authorizer Callback) — kiểm soát quyền mức nhân SQLite
    theo nguyên tắc mặc định từ chối (Default-Deny).

    Khi gắn qua `conn.set_authorizer(_readonly_authorizer)`, nhân C của SQLite sẽ gọi
    hàm này cho TỪNG thao tác trong quá trình biên dịch (prepare) câu lệnh SQL:
      - CHỈ cho phép: `SQLITE_SELECT`, `SQLITE_READ`, `SQLITE_FUNCTION`, và
        `SQLITE_RECURSIVE` (cho CTE `WITH RECURSIVE`, nhưng vẫn bị chặn vòng lặp vô hạn
        bởi Lớp 5 `set_progress_handler`).
      - Với `SQLITE_PRAGMA`: chỉ cho phép đúng các PRAGMA đọc metadata trong danh sách trắng:
          + Nhóm không đối số (`ALLOWED_READONLY_PRAGMAS_NO_ARG`): bắt buộc `arg2 is None`
            để ngăn gán thay đổi cấu hình (ví dụ chặn `PRAGMA journal_mode = DELETE`).
          + Nhóm có đối số (`ALLOWED_READONLY_PRAGMAS_WITH_ARG`): đọc cấu trúc bảng/index.
      - TẤT CẢ các hành động khác (`INSERT`, `UPDATE`, `DELETE`, `DROP`, `ALTER`, `CREATE`,
        `ATTACH`, `DETACH`, `VACUUM`, `REINDEX`, `PRAGMA writable_schema=ON`...) đều trả
        về `sqlite3.SQLITE_DENY`.

    Args:
        action (int): Mã hành động `sqlite3.SQLITE_*` do engine SQLite truyền vào.
        arg1 (str | None): Tham số 1 (ví dụ tên bảng hoặc tên PRAGMA).
        arg2 (str | None): Tham số 2 (ví dụ tên cột hoặc giá trị gán của PRAGMA).
        _db_name (str | None): Tên database (không sử dụng).
        _trigger (str | None): Tên trigger/view gọi gián tiếp (không sử dụng).

    Returns:
        int: `sqlite3.SQLITE_OK` nếu được phép, hoặc `sqlite3.SQLITE_DENY` để chặn cứng.
    """
    # Tập mã hành động đọc thuần túy được phép thực thi trong SQL Explorer
    allowed_actions = {
        sqlite3.SQLITE_SELECT,    # Thực thi truy vấn SELECT
        sqlite3.SQLITE_READ,      # Đọc giá trị từ cột của bảng/view
        sqlite3.SQLITE_FUNCTION,  # Gọi hàm SQL (COUNT, AVG, MIN, MAX, strftime, ...)
    }
    # Bổ sung mã SQLITE_RECURSIVE nếu phiên bản Python/SQLite hiện tại hỗ trợ hằng số này
    if hasattr(sqlite3, "SQLITE_RECURSIVE"):
        allowed_actions.add(sqlite3.SQLITE_RECURSIVE)

    # Cho phép ngay nếu hành động thuộc tập đọc thuần túy
    if action in allowed_actions:
        return sqlite3.SQLITE_OK

    # Riêng lệnh PRAGMA phải đối chiếu chặt theo 2 danh sách trắng chỉ đọc
    if action == sqlite3.SQLITE_PRAGMA:
        pname = (arg1 or "").lower()
        # PRAGMA trạng thái hệ thống chỉ được phép đọc (arg2 is None), tuyệt đối cấm gán giá trị mới
        if pname in ALLOWED_READONLY_PRAGMAS_NO_ARG and arg2 is None:
            return sqlite3.SQLITE_OK
        # PRAGMA tra cứu lược đồ bảng/chỉ mục/khóa ngoại chỉ đọc metadata
        if pname in ALLOWED_READONLY_PRAGMAS_WITH_ARG:
            return sqlite3.SQLITE_OK
        # Từ chối mọi PRAGMA lạ hoặc có khả năng sửa cấu trúc (như writable_schema, locking_mode...)
        return sqlite3.SQLITE_DENY

    # Chính sách Default-Deny: chặn mọi hành động ghi, DDL, ATTACH, transaction mutating...
    return sqlite3.SQLITE_DENY


# ==============================================================================
# LỚP REPOSITORY TRUY VẤN SQLITE CHỈ ĐỌC CHO WEB HMI
# ==============================================================================
class Ce224DbRepo:
    """
    Lớp truy xuất dữ liệu SQLite WAL chỉ đọc dành riêng cho tầng API của Web HMI.

    Đóng gói toàn bộ logic đọc dữ liệu lịch sử (`sensor_readings`, `watering_log`),
    tổng hợp biểu đồ, phân trang, xuất CSV an toàn và chạy SQL Explorer 5 lớp bảo vệ
    mà không giữ kết nối mở dài hạn (mỗi phương thức tự mở/đóng qua `_open_readonly`).

    Thuộc tính:
        db_path (str): Đường dẫn tệp CSDL SQLite (`/var/lib/ce224/sensor_data.db`).
        max_sql_rows (int): Số dòng kết quả tối đa trả về từ `execute_readonly_sql()`.
    """

    def __init__(self, db_path: str, max_sql_rows: int = 500):
        """
        Khởi tạo repository với đường dẫn CSDL và giới hạn dòng cho SQL Explorer.

        Args:
            db_path (str): Đường dẫn tới tệp `sensor_data.db`.
            max_sql_rows (int): Trần số dòng kết quả của SQL Explorer (mặc định 500).
        """
        self.db_path = db_path
        self.max_sql_rows = max_sql_rows

    def health_check(self) -> bool:
        """
        Kiểm tra nhanh khả năng mở và đọc tệp SQLite WAL (dùng bởi `GET /api/health`).

        Sử dụng timeout ngắn `1500 ms` và câu lệnh nhẹ nhất `SELECT 1` để xác minh tệp
        tồn tại, không hỏng cấu trúc và không bị khóa treo.

        Returns:
            bool: `True` nếu đọc SQLite thành công, `False` nếu thiếu tệp hoặc lỗi SQLite.
        """
        try:
            with _open_readonly(self.db_path, timeout_ms=1500) as conn:
                conn.execute("SELECT 1").fetchone()
            return True
        except (OSError, sqlite3.Error):
            return False

    def get_overview(self) -> dict[str, Any]:
        """
        Thu thập thống kê tổng quan về tệp CSDL SQLite WAL, số lượng bản ghi và lược đồ bảng.

        Cung cấp dữ liệu cho tab SQLite Overview (`GET /api/db/overview`): dung lượng
        file `.db` và file nhật ký `.db-wal`, chế độ journal, tổng số mẫu cảm biến kèm
        mốc đầu/cuối, thống kê lượt tưới AUTO/MANUAL và DDL `CREATE TABLE` của các bảng.

        Returns:
            dict[str, Any]: Từ điển tổng quan CSDL sẵn sàng trả về dưới dạng JSON.

        Raises:
            FileNotFoundError: Nếu tệp CSDL chưa tồn tại.
        """
        # Xác định đường dẫn tệp DB chính và tệp Write-Ahead Log đi kèm (-wal)
        db_file = Path(self.db_path)
        wal_file = Path(f"{self.db_path}-wal")
        # Đọc kích thước byte thực tế trên đĩa để giám sát dung lượng thẻ nhớ/Flash
        size_bytes = db_file.stat().st_size if db_file.exists() else 0
        wal_bytes = wal_file.stat().st_size if wal_file.exists() else 0

        # Mở kết nối chỉ đọc, thực hiện 4 truy vấn thống kê gọn nhẹ rồi tự động đóng FD
        with _open_readonly(self.db_path) as conn:
            # Kiểm tra chế độ ghi nhật ký hiện tại (kỳ vọng "WAL")
            journal_mode = conn.execute("PRAGMA journal_mode;").fetchone()[0]
            # Đếm tổng số mẫu cảm biến và lấy mốc thời gian sớm nhất / mới nhất
            r_row = conn.execute(
                "SELECT COUNT(*) AS cnt, MIN(timestamp) AS first_ts, MAX(timestamp) AS last_ts "
                "FROM sensor_readings"
            ).fetchone()
            # Đếm tổng số lần tưới, thời điểm tưới gần nhất và phân tách số lượt AUTO vs MANUAL
            w_row = conn.execute(
                "SELECT COUNT(*) AS cnt, MAX(start_time) AS last_ts, "
                "SUM(CASE WHEN mode = 'AUTO' THEN 1 ELSE 0 END) AS auto_cnt, "
                "SUM(CASE WHEN mode = 'MANUAL' THEN 1 ELSE 0 END) AS manual_cnt "
                "FROM watering_log"
            ).fetchone()
            # Đọc danh sách bảng và câu lệnh DDL tạo bảng (loại bỏ các bảng nội bộ sqlite_*)
            tables_raw = conn.execute(
                "SELECT name, sql FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%' "
                "ORDER BY name ASC"
            ).fetchall()

        return {
            "db_name": db_file.name,
            "journal_mode": str(journal_mode).upper(),
            "size_bytes": size_bytes,
            "wal_bytes": wal_bytes,
            "retention_days": 90,                                 # Khớp chính sách lưu trữ 90 ngày của Database_manager.py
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
        """
        Truy vấn chuỗi thời gian lịch sử cảm biến cho biểu đồ SVG tương tác (`GET /api/charts`).

        Hỗ trợ hai chế độ lọc thời gian khớp hoàn toàn với màn hình LCD LVGL:
          - `TIME`: Từ mốc `start_time` (`HH:MM[:SS]`) trong ngày hôm nay tới thời điểm hiện tại.
          - `DAYS`: Trong `days` ngày gần nhất (kẹp an toàn trong `[1..30]` ngày).

        Hỗ trợ chế độ đơn đại lượng (`temperature` / `air_humidity` / `soil_humidity`) hoặc
        chế độ tổng hợp `all` trả về đồng thời cả 3 chuỗi dữ liệu và bộ thống kê riêng.

        Args:
            metric (str): Đại lượng cần vẽ hoặc `"all"` để lấy cả 3 kênh.
            range_mode (str): `"TIME"` hoặc `"DAYS"`.
            start_time (str): Giờ bắt đầu trong ngày khi `range_mode == "TIME"`.
            days (int): Số ngày gần nhất khi `range_mode == "DAYS"` (clamp 1..30).
            max_points (int): Số điểm tối đa sau xuống mẫu bucket averaging (clamp 10..500).

        Returns:
            dict[str, Any]: Cấu trúc chuỗi thời gian, nhãn khoảng lọc, số điểm gốc/đã xuống mẫu và thống kê.

        Raises:
            ValueError: Nếu `metric`, `range_mode` hoặc `start_time` không hợp lệ.
            FileNotFoundError: Nếu tệp SQLite không tồn tại.
        """
        # Kiểm tra metric nằm trong danh sách trắng METRIC_COLUMNS hoặc chế độ đặc biệt "all"
        if metric != "all" and metric not in METRIC_COLUMNS:
            raise ValueError("metric phải là temperature, air_humidity, soil_humidity hoặc all")
        # Chuẩn hóa và kiểm tra chế độ khoảng thời gian (chỉ chấp nhận TIME hoặc DAYS)
        rm = (range_mode or "DAYS").strip().upper()
        if rm not in ("TIME", "DAYS"):
            raise ValueError("rangeMode phải là TIME hoặc DAYS")

        # Xác định biên thời gian [start_iso, now_iso] theo đồng hồ cục bộ của bo mạch
        now = datetime.datetime.now()
        now_iso = now.strftime("%Y-%m-%dT%H:%M:%S")
        if rm == "TIME":
            # Chế độ trong ngày: chuẩn hóa HH:MM:SS rồi ghép với ngày hôm nay
            hms = _normalize_hms(start_time)
            today_iso = now.date().isoformat()
            start_iso = f"{today_iso}T{hms}"
            range_label = f"Hôm nay ({now.strftime('%d/%m')}) {hms[:5]} → Hiện tại"
        else:
            # Chế độ nhiều ngày: kẹp cứng số ngày trong [1..30] để giới hạn phạm vi quét DB
            n_days = max(1, min(30, int(days)))
            start_dt = now - datetime.timedelta(days=n_days)
            start_iso = start_dt.strftime("%Y-%m-%dT%H:%M:%S")
            range_label = f"{n_days} ngày gần nhất ({start_dt.strftime('%d/%m')} → {now.strftime('%d/%m')})"

        # Kẹp mật độ điểm đầu ra trong [10..500] để đồ thị SVG mượt và phản hồi JSON nhẹ
        clamped_pts = max(10, min(500, int(max_points)))
        # Truy vấn 100% tham số hóa (?) sắp xếp tăng dần theo thời gian & id
        with _open_readonly(self.db_path) as conn:
            rows = conn.execute(
                "SELECT timestamp, temperature, air_humidity, soil_humidity "
                "FROM sensor_readings "
                "WHERE timestamp >= ? AND timestamp <= ? "
                "ORDER BY timestamp ASC, id ASC",
                (start_iso, now_iso),
            ).fetchall()

        # Giảm mật độ điểm bằng thuật toán Bucket Averaging (giữ nguyên điểm đầu & cuối)
        points = _downsample_rows(rows, clamped_pts)
        # Tách trục X (mốc thời gian) dùng chung cho 1 hoặc 3 đường đồ thị
        timestamps = [p["timestamp"] for p in points]

        # Nhánh 1: Chế độ tổng hợp "all" trả về đồng thời 3 chuỗi và 3 bảng thống kê trên dữ liệu gốc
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
                "rawCount": len(rows),      # Tổng số mẫu thực trong DB trước khi downsample
                "count": len(points),       # Số điểm vẽ thực tế trả về cho trình duyệt
                "timestamps": timestamps,
                "series": series,
                "statsByMetric": stats_map,
            }

        # Nhánh 2: Chế độ đơn đại lượng — tra tên cột, nhãn tiếng Việt và đơn vị từ allowlist
        col, label, unit = METRIC_COLUMNS[metric]
        # Tính thống kê trên toàn bộ giá trị thô (raw_vals) để min/max không bị mất đỉnh sau khi gộp bucket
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
        """
        Liệt kê dữ liệu bảng `sensor_readings` có phân trang, lọc khoảng ngày và lọc biểu cảm.

        Phục vụ endpoint `GET /api/db/readings`. Toàn bộ giá trị lọc được truyền qua
        tham số ràng buộc (`?`), còn hướng sắp xếp chỉ chấp nhận đúng hai hằng cố định
        `"ASC"` / `"DESC"` nhằm loại trừ tuyệt đối nguy cơ SQL Injection.

        Args:
            page (int): Trang hiện tại (bắt đầu từ 1).
            page_size (int): Số bản ghi mỗi trang (kẹp cứng trong `[1..200]`).
            date_from (str | None): Mốc bắt đầu định dạng `YYYY-MM-DD` hoặc ISO-8601.
            date_to (str | None): Mốc kết thúc định dạng `YYYY-MM-DD` (tự mở rộng tới `T23:59:59`).
            face_state (int | None): Mã trạng thái biểu cảm cần lọc (`0..4`).
            sort_order (str): Hướng sắp xếp (`"asc"` hoặc `"desc"`, mặc định `"desc"`).

        Returns:
            dict[str, Any]: Từ điển gồm mảng `"data"` và siêu dữ liệu phân trang `"pagination"`.

        Raises:
            ValueError: Nếu định dạng ngày `from`/`to` sai hoặc `face_state` ngoài `0..4`.
        """
        # Kẹp an toàn chỉ số trang (>= 1) và kích thước trang (1..200 dòng/trang)
        page = max(1, int(page))
        page_size = max(1, min(200, int(page_size)))
        # Allowlist cứng cho mệnh đề ORDER BY (không bao giờ nội suy trực tiếp input người dùng)
        order_sql = "ASC" if (sort_order or "").lower() == "asc" else "DESC"

        # Xây dựng mệnh đề WHERE động chỉ từ các mảnh tĩnh an toàn kèm danh sách tham số hóa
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
            # Nếu người dùng chỉ nhập ngày (10 ký tự YYYY-MM-DD), tự nối cuối ngày T23:59:59 để bao trọn ngày đó
            bound = f"{date_to}T23:59:59" if len(date_to) == 10 else date_to
            clauses.append("timestamp <= ?")
            params.append(bound)
        if face_state is not None:
            if face_state not in (0, 1, 2, 3, 4):
                raise ValueError("faceState phải nằm trong 0..4")
            clauses.append("face_state = ?")
            params.append(face_state)

        where_sql = ("WHERE " + " AND ".join(clauses)) if clauses else ""
        # Tính vị trí bắt đầu (OFFSET) cho trang hiện tại
        offset = (page - 1) * page_size

        # Mở kết nối chỉ đọc: đếm tổng dòng khớp bộ lọc và lấy đúng 1 trang kết quả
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

        # Tính tổng số trang theo công thức chia làm tròn lên (tối thiểu 1 trang kể cả khi bảng rỗng)
        total_pages = max(1, (total + page_size - 1) // page_size)
        return {
            "data": [
                {
                    "id": int(r["id"]),
                    "timestamp": str(r["timestamp"]),
                    "temperature": round(float(r["temperature"]), 2),
                    "air_humidity": round(float(r["air_humidity"]), 2),
                    "soil_humidity": round(float(r["soil_humidity"]), 2),
                    "face_state": int(r["face_state"]),
                }
                for r in rows
            ],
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
        """
        Liệt kê nhật ký bật/tắt máy bơm (`watering_log`) có phân trang, bộ lọc và thời lượng tưới.

        Phục vụ endpoint `GET /api/db/watering-log`. Với mỗi bản ghi đã có đủ `start_time`
        và `end_time`, phương thức tự tính thời lượng chạy bơm `duration_sec` (giây, không âm).

        Args:
            page (int): Số thứ tự trang (>= 1).
            page_size (int): Số dòng mỗi trang (kẹp cứng `[1..200]`).
            mode (str | None): Lọc theo chế độ tưới (`"AUTO"` hoặc `"MANUAL"`).
            source (str | None): Lọc theo nguồn phát lệnh (ví dụ `"WEB"`, `"HMI"`, `"TCP"`, tối đa 20 ký tự).
            sort_order (str): Hướng sắp xếp theo `id` (`"asc"` hoặc `"desc"`).

        Returns:
            dict[str, Any]: Từ điển gồm mảng `"data"` (kèm `duration_sec`) và `"pagination"`.

        Raises:
            ValueError: Nếu `mode` khác `AUTO` / `MANUAL`.
        """
        # Kẹp an toàn các tham số phân trang và hướng sắp xếp allowlist
        page = max(1, int(page))
        page_size = max(1, min(200, int(page_size)))
        order_sql = "ASC" if (sort_order or "").lower() == "asc" else "DESC"

        # Lắp ghép điều kiện lọc parameterized SQL
        clauses: list[str] = []
        params: list[Any] = []
        if mode:
            m = mode.strip().upper()
            if m not in ("AUTO", "MANUAL"):
                raise ValueError("mode phải là AUTO hoặc MANUAL")
            clauses.append("mode = ?")
            params.append(m)
        if source:
            # So sánh nguồn phát lệnh không phân biệt hoa thường và cắt giới hạn 20 ký tự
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

        # Biến đổi từng dòng kết quả và tính thời lượng tưới thực tế (duration_sec)
        items = []
        for r in rows:
            dur_sec: int | None = None
            # Chỉ tính thời lượng khi bơm đã tắt (có cả start_time và end_time)
            if r["start_time"] and r["end_time"]:
                try:
                    # Chuẩn hóa định dạng khoảng trắng -> 'T' và cắt 19 ký tự YYYY-MM-DDTHH:MM:SS
                    t0 = datetime.datetime.fromisoformat(str(r["start_time"]).replace(" ", "T")[:19])
                    t1 = datetime.datetime.fromisoformat(str(r["end_time"]).replace(" ", "T")[:19])
                    # Chặn giá trị âm phòng trường hợp đồng hồ hệ thống bị lùi giữa lúc tưới
                    dur_sec = max(0, int((t1 - t0).total_seconds()))
                except ValueError:
                    # Dữ liệu thời gian không đúng chuẩn ISO -> để None an toàn thay vì lỗi toàn trang
                    dur_sec = None
            items.append(
                {
                    "id": int(r["id"]),
                    "start_time": str(r["start_time"]),
                    "end_time": str(r["end_time"]) if r["end_time"] else None,
                    "duration_sec": dur_sec,
                    "mode": str(r["mode"]),
                    "source": str(r["source"]),
                    "trigger_humidity": (
                        round(float(r["trigger_humidity"]), 2)
                        if r["trigger_humidity"] is not None
                        else None
                    ),
                }
            )

        total_pages = max(1, (total + page_size - 1) // page_size)
        return {
            "data": items,
            "pagination": {
                "page": page,
                "pageSize": page_size,
                "totalItems": total,
                "totalPages": total_pages,
            },
        }

    def export_csv(self, table: str, limit: int = 10000) -> tuple[str, str]:
        """
        Xuất dữ liệu bảng `sensor_readings` hoặc `watering_log` ra nội dung CSV an toàn.

        Cơ chế bảo mật & tài nguyên:
          - Kiểm tra tên bảng theo danh sách trắng `EXPORT_TABLES` và dùng nhánh `if/else`
            với câu SQL tĩnh hoàn toàn (không nội suy tên bảng vào SQL).
          - Kẹp số dòng xuất tối đa `limit` trong `[1..50000]` tránh tràn RAM khi DB lớn.
          - Làm sạch MỌI ô dữ liệu qua `_sanitize_csv_cell()` để vô hiệu hóa CSV Formula Injection.
          - Sinh nội dung trực tiếp trong `io.StringIO` (RAM) nên không ghi tệp tạm xuống Flash.

        Args:
            table (str): Tên bảng hợp lệ (`"sensor_readings"` hoặc `"watering_log"`).
            limit (int): Số dòng mới nhất cần xuất (mặc định 10.000, tối đa 50.000).

        Returns:
            tuple[str, str]: Cặp `(tên_tệp_gợi_ý_có_timestamp, nội_dung_csv_UTF8)`.

        Raises:
            ValueError: Nếu tên bảng không thuộc `EXPORT_TABLES`.
        """
        # Chặn mọi tên bảng ngoài allowlist
        if table not in EXPORT_TABLES:
            raise ValueError("table phải là sensor_readings hoặc watering_log")
        # Kẹp cứng giới hạn bản ghi xuất tối đa 50.000 dòng bảo vệ bộ nhớ 128 MB của ce224-web
        clamped_limit = max(1, min(50000, int(limit)))

        # Dựng CSV trong bộ đệm RAM (không tạo tệp tạm trên đĩa Flash)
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

        # Ghi dòng tiêu đề cột
        writer.writerow(cols)
        # Ghi từng bản ghi sau khi vô hiệu hóa ký tự công thức (=, +, -, @, \t, \r) trên từng ô
        for r in rows:
            writer.writerow([_sanitize_csv_cell(r[c]) for c in cols])

        # Gắn dấu thời gian YYYYMMDD_HHMMSS vào tên tệp tải về giúp quản lý lịch sử xuất dễ dàng
        stamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
        filename = f"ce224_{table}_{stamp}.csv"
        return filename, buf.getvalue()

    def execute_readonly_sql(self, sql: str) -> dict[str, Any]:
        """
        Thực thi câu truy vấn tùy ý trong Read-Only SQL Explorer với **5 LỚP BẢO VỆ ĐỘC LẬP**.

        Kiến trúc phòng thủ chiều sâu (Defense-in-Depth):
          - **Lớp 1**: `_strip_single_statement()` chặn stacked queries (nhiều câu ngăn bởi `;`).
          - **Lớp 2**: `_SQL_LEADING_OK` chỉ cho phép mở đầu bằng `SELECT` / `WITH` / `EXPLAIN` / `PRAGMA`.
          - **Lớp 3**: `_open_readonly()` mở SQLite URI `?mode=ro` + bật `PRAGMA query_only = ON`.
          - **Lớp 4**: `conn.set_authorizer(_readonly_authorizer)` chặn mọi lệnh ghi/DDL/ATTACH/PRAGMA cấm
                       ở pha biên dịch C của SQLite.
          - **Lớp 5**: `conn.set_progress_handler(_progress_guard, 1000)` ngắt cứng truy vấn nếu tiêu thụ
                       quá `50 * 1000 = 50.000` lệnh máy ảo SQLite VM (chống DoS CPU từ `CROSS JOIN`
                       hay `WITH RECURSIVE` vô tận).

        Ngoài ra, kết quả chỉ lấy `cur.fetchmany(self.max_sql_rows + 1)` để phát hiện cờ `truncated`
        mà không kéo hàng trăm nghìn dòng vào RAM.

        Args:
            sql (str): Câu truy vấn SQL do người dùng gửi từ tab SQL Explorer.

        Returns:
            dict[str, Any]: Chứa `columns`, `rows`, `rowCount`, `truncated`, `maxRows`, `elapsedMs`.

        Raises:
            SqlQueryError:
                - `422 VALIDATION_ERROR` nếu câu rỗng/quá 4000 ký tự.
                - `403 FORBIDDEN_SQL` nếu bị chặn bởi Lớp 1, 2 hoặc Lớp 4 (authorizer).
                - `400 QUERY_TIMEOUT` nếu bị ngắt bởi Lớp 5 (vượt 50.000 VM ops).
                - `400 SQL_ERROR` nếu sai cú pháp SQLite.
        """
        # Kích hoạt Lớp 1 (đơn câu lệnh) & Lớp 2 (từ khóa đầu hợp lệ)
        cleaned = _strip_single_statement(sql)
        # Bấm giờ độ phân giải cao để hiển thị thời gian thực thi (ms) trên giao diện SQL Explorer
        t0 = time.perf_counter()
        # Ngân sách Lớp 5: callback gọi mỗi 1000 bước máy ảo SQLite, tối đa 50 lần => trần 50.000 VM ops
        op_budget = {"remaining": 50}  # 50 * 1000 = 50,000 SQLite VM ops max

        def _progress_guard() -> int:
            """Callback tiến độ của SQLite: trả 1 (khác 0) khi hết ngân sách để ngắt truy vấn ngay lập tức."""
            op_budget["remaining"] -= 1
            return 1 if op_budget["remaining"] <= 0 else 0

        try:
            # Kích hoạt Lớp 3 (?mode=ro + PRAGMA query_only=ON) với timeout ngắn 3000 ms
            with _open_readonly(self.db_path, timeout_ms=3000) as conn:
                # Kích hoạt Lớp 4: cài bộ cấp quyền Default-Deny ở nhân SQLite C
                conn.set_authorizer(_readonly_authorizer)
                # Kích hoạt Lớp 5: cài bộ đếm bước máy ảo VM chống truy vấn tốn CPU / lặp vô hạn
                conn.set_progress_handler(_progress_guard, 1000)
                # Thực thi câu lệnh đã được bọc đủ 5 lớp bảo vệ
                cur = conn.execute(cleaned)
                # Trích xuất danh sách tên cột từ metadata con trỏ (rỗng nếu không trả bảng)
                columns = [desc[0] for desc in (cur.description or [])]
                # Lấy dư đúng 1 dòng (+1) so với max_sql_rows để biết kết quả có bị cắt bớt hay không
                fetched = cur.fetchmany(self.max_sql_rows + 1)
        except sqlite3.DatabaseError as exc:
            # Phân loại lỗi từ nhân SQLite C sang mã lỗi nghiệp vụ rõ ràng và mã HTTP tương ứng
            msg = str(exc)
            if "not authorized" in msg.lower():
                # Bị Lớp 4 (_readonly_authorizer) từ chối
                raise SqlQueryError(
                    "FORBIDDEN_SQL",
                    "Truy vấn bị từ chối bởi bộ lọc bảo mật chỉ đọc (SQLite authorizer).",
                    403,
                ) from exc
            if "interrupted" in msg.lower():
                # Bị Lớp 5 (_progress_guard) ngắt do vượt ngưỡng 50.000 VM ops
                raise SqlQueryError(
                    "QUERY_TIMEOUT",
                    "Truy vấn vượt giới hạn tài nguyên cho phép, hãy thêm LIMIT hoặc điều kiện lọc.",
                    400,
                ) from exc
            # Các lỗi cú pháp SQLite khác (sai tên bảng, sai tên cột, thiếu ngoặc...)
            raise SqlQueryError("SQL_ERROR", f"Lỗi cú pháp SQL: {msg}", 400) from exc

        # Nếu đọc được nhiều hơn max_sql_rows nghĩa là bảng gốc còn thêm dữ liệu -> bật cờ truncated
        truncated = len(fetched) > self.max_sql_rows
        # Chuyển các đối tượng sqlite3.Row sang mảng 2 chiều thuần JSON và cắt đúng tối đa max_sql_rows
        rows = [[row[i] for i in range(len(columns))] for row in fetched[: self.max_sql_rows]]
        # Tính tổng thời gian thực thi truy vấn (ms) làm tròn 2 chữ số thập phân
        elapsed_ms = round((time.perf_counter() - t0) * 1000.0, 2)
        return {
            "columns": columns,
            "rows": rows,
            "rowCount": len(rows),
            "truncated": truncated,
            "maxRows": self.max_sql_rows,
            "elapsedMs": elapsed_ms,
        }
