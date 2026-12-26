"""
================================================================================
FILE:        web_flask/ipc_bridge.py
MODULE:      Cầu nối IPC (Inter-Process Communication) cho Web HMI CE224 v2
VAI TRÒ:     Thực hiện toàn bộ giao tiếp thời gian thực giữa tầng Web Flask và
             các tiến trình nền (C11 & Python) của hệ thống Tưới Cây Thông Minh
             trên Orange Pi Zero 3W mà hoàn toàn KHÔNG ghi vào bộ nhớ Flash.

SƠ ĐỒ LUỒNG DỮ LIỆU & TÁCH BIỆT ĐƯỜNG AN TOÀN (SAFETY-CRITICAL SEPARATION):
  1. Telemetry 2 giây (chỉ đọc RAM tmpfs - Zero Flash Wear):
       [ce224_tcp_server (C11)] ──(atomic rename)──► [/run/ce224/live_state.json]
                                                               │
                                                read_live_state() (kiểm tra stale >15s)
                                                               ▼
                                                        [web_flask/app.py]

  2. Điều khiển an toàn trực tiếp (bypass hoàn toàn Python DB & SQLite):
       [web_flask/app.py] ──send_ctrl_cmd() / ping_ctrl()──► [/run/ce224/ctrl.sock]
                              (AF_UNIX SOCK_STREAM + JSON ACK)      │
                                                                    ▼
                                                       [ce224_tcp_server (C11)] ──► [ESP32]

  3. Bơm phím ảo 4 nút cho màn hình LCD vật lý:
       [web_flask/app.py] ──send_hmi_button()──► [/run/ce224/hmi.sock (AF_UNIX SOCK_DGRAM)]
                                                               │
                                                               ▼
                                                       [ce224_hmi (LVGL v9)]

  4. Đồng bộ vẽ biểu đồ lên màn hình LCD vật lý:
       [web_flask/app.py] ──send_db_chart_sync()──► [/run/ce224/db.sock (AF_UNIX SOCK_STREAM)]
                                                               │
                                                               ▼
                                                       [Database_manager.py] ──► chart.bin

INPUT / OUTPUT:
  - Input  : Đường dẫn file tmpfs/Unix socket từ `WebConfig`, payload lệnh dict/chuỗi
             đã qua bước xác thực đầu vào ở tầng Flask.
  - Output :
      + `read_live_state(...)` -> dict chuẩn hóa có cờ fail-safe (`available`,
        `stale`, `sensor_fault`, `fault_code`, `face_key`, `age_sec`, ...).
      + Các hàm RPC (`send_ctrl_cmd`, `send_db_chart_sync`) -> tuple
        `(ok: bool, resp_or_err: dict | str, latency_ms: float)`.
      + `send_hmi_button(...)` -> tuple `(ok: bool, detail_or_err: str)`.

LIÊN KẾT VỚI CÁC MODULE KHÁC:
  - `web_flask/app.py`      : Gọi toàn bộ 5 hàm public của module này trong các
                              API `/api/health`, `/api/live`, `/api/control/*`,
                              `/api/hmi/*`.
  - `tcp/server_tcp.c`      : Tiến trình C11 xuất `/run/ce224/live_state.json`
                              (kèm `sensor_flags`, `sensor_mono_ms`, `fault_code`)
                              và lắng nghe `/run/ce224/ctrl.sock`.
  - `hmi_lvgl/src/ipc_client.c` & `inc/ce224_ipc.h`:
                              Định nghĩa khớp 1:1 các mã `FACE_META`, `FAULT_META`,
                              bitmask `FLAG_*` và giao thức `BTN <KEY>`.
  - `Database_manager.py`   : Lắng nghe `/run/ce224/db.sock` xử lý `CHART_REQ`.
================================================================================
"""

# ==============================================================================
# KHAI BÁO THƯ VIỆN CHUẨN PYTHON
# ==============================================================================
import datetime          # Lấy mốc thời gian hiện tại của máy chủ (ISO-8601) gắn vào phản hồi telemetry
import json              # Giải mã live_state.json và mã hóa/giải mã thông điệp JSON RPC qua Unix socket
import os                # Kiểm tra sự tồn tại của tệp RAM tmpfs và tệp Unix socket trên hệ thống tệp
import socket            # Giao tiếp Unix Domain Socket (AF_UNIX SOCK_STREAM cho RPC và SOCK_DGRAM cho HMI)
import time              # Đồng hồ đơn điệu monotonic_ns() chống nhảy giờ NTP và perf_counter() đo độ trễ ms
from typing import Any   # Chú thích kiểu dữ liệu động cho payload JSON trả về từ IPC

# ==============================================================================
# BẢNG ÁNH XẠ TRẠNG THÁI BIỂU CẢM & MÃ LỖI CẢM BIẾN (KHỚP 1:1 VỚI C/LVGL)
# ==============================================================================
# Bảng ánh xạ mã nguyên `face_state` (0..4) từ ce224_tcp_server sang cặp
# `(khóa_máy_FACE_KEY, nhãn_tiếng_Việt_hiển_thị)` cho giao diện Web HMI.
FACE_META: dict[int, tuple[str, str]] = {
    0: ("SAD", "Khát nước (<30%)"),     # Độ ẩm đất dưới ngưỡng khô 30% -> cần tưới
    1: ("NORMAL", "Bình thường"),       # Độ ẩm đất và nhiệt độ trong vùng tối ưu
    2: ("HAPPY", "Đủ nước (>60%)"),     # Độ ẩm đất dồi dào trên 60%
    3: ("HOT", "Nóng (>35°C)"),         # Nhiệt độ môi trường vượt ngưỡng 35°C (ưu tiên cảnh báo nhiệt)
    4: ("FAULT", "Cảnh báo / Lỗi"),     # Lỗi phần cứng cảm biến hoặc mất kết nối ESP32 (>15s)
}

# Bảng diễn giải mã lỗi `fault_code` (0..6) do ce224_tcp_server (server_tcp.c) sinh ra
# khi kiểm tra tính hợp lệ vật lý của gói telemetry từ ESP32.
FAULT_META: dict[int, str] = {
    0: "Bình thường",                                 # Không có lỗi cảm biến hay kết nối
    1: "Lỗi giá trị NaN / Inf",                       # Giá trị float hỏng (NaN/Infinity) từ ADC/DHT
    2: "Nhiệt độ ngoài dải [-10..80°C]",              # Giá trị nhiệt độ vượt dải vật lý hợp lệ của cảm biến
    3: "Độ ẩm không khí ngoài dải [0..100%]",         # Độ ẩm không khí nằm ngoài miền phần trăm vật lý
    4: "Độ ẩm đất ngoài dải [0..100%]",               # Độ ẩm đất nằm ngoài miền phần trăm vật lý
    5: "Nghi tuột dây / chập cảm biến đất",           # Tín hiệu bất thường dạng đứt dây/ngắn mạch đầu dò đất
    6: "Mất kết nối ESP32 (>15 giây)",                # Quá hạn watchdog kết nối TCP/telemetry với nút ESP32
}

# ==============================================================================
# BITMASK CỜ TRẠNG THÁI `sensor_flags` (KHỚP NHỊ PHÂN VỚI ce224_ipc.h BÊN C)
# Mỗi bit độc lập biểu diễn 1 trạng thái nhị phân của hệ thống đo & đồng hồ.
# ==============================================================================
FLAG_SENSOR_VALID = 1 << 0   # Bit 0 (0x01): Dữ liệu cảm biến đã vượt qua bộ lọc kiểm tra hợp lệ vật lý
FLAG_SENSOR_FAULT = 1 << 1   # Bit 1 (0x02): Đang có lỗi cảm biến (kết hợp với trường fault_code != 0)
FLAG_ESP_CONNECTED = 1 << 2  # Bit 2 (0x04): Kết nối TCP với bo mạch ESP32 đang hoạt động bình thường
FLAG_CLOCK_VALID = 1 << 3    # Bit 3 (0x08): Đồng hồ thời gian thực hệ thống hợp lệ (năm >= 2026 / đã có NTP)

# ==============================================================================
# DANH SÁCH TRẮNG (ALLOWLIST) LỆNH PHÍM ẢO HMI & ÁNH XẠ LOẠI BIỂU ĐỒ
# ==============================================================================
# Tập bất biến 4 nút vật lý hợp lệ trên màn hình LCD 2.4"; chống tiêm thông điệp lạ vào hmi.sock
VALID_HMI_BUTTONS = frozenset({"UP", "DOWN", "OK", "ESC"})
# Ánh xạ tên đại lượng phía Web API sang mã số nguyên `chart_type` khớp `Database_manager.py` & `ce224_ipc.h`
CHART_TYPE_MAP = {"temperature": 0, "air_humidity": 1, "soil_humidity": 2}


# ==============================================================================
# HÀM NỘI BỘ DỰNG TRẠNG THÁI DỰ PHÒNG AN TOÀN (FAIL-SAFE OFFLINE STATE)
# ==============================================================================
def _offline_state(
    face_label: str, fault_label: str, status: str, server_time: str
) -> dict[str, Any]:
    """
    Khởi tạo bản ghi trạng thái fail-safe khi không thể đọc được `live_state.json`.

    Thiết kế fail-safe đảm bảo giao diện Web HMI KHÔNG bao giờ hiển thị số liệu
    giả mạo hoặc bị treo trắng trang khi tiến trình `ce224-tcp` chưa chạy hoặc tệp
    tmpfs bị lỗi: tất cả số đo trả về `None`, cờ `available=False`, `stale=True`,
    `sensor_fault=True`, biểu cảm ép về `FAULT (4)` và mã lỗi `6`.

    Args:
        face_label (str): Thông điệp hiển thị dưới biểu tượng trạng thái trên UI.
        fault_label (str): Mô tả chi tiết nguyên nhân lỗi cho người vận hành.
        status (str): Mã trạng thái ngắn gọn (ví dụ `TCP_GATEWAY_OFFLINE`, `READ_ERROR`).
        server_time (str): Mốc thời gian hiện tại của máy chủ Flask (ISO-8601).

    Returns:
        dict[str, Any]: Cấu trúc JSON đầy đủ schema giống `read_live_state()` bình thường.
    """
    return {
        "available": False,          # Báo rõ cho UI biết nguồn telemetry hiện không khả dụng
        "stale": True,               # Đánh dấu dữ liệu đã cũ/mất đồng bộ để kích hoạt cảnh báo đỏ
        "waiting_first": False,      # Không ở trạng thái chờ gói đầu tiên mà là lỗi gateway offline
        "esp_connected": False,      # Khẳng định không có kết nối ESP32 hợp lệ
        "sensor_valid": False,       # Không có mẫu đo hợp lệ để hiển thị
        "sensor_fault": True,        # Bật cờ cảnh báo lỗi để giao diện khóa/nhắc người dùng
        "clock_valid": False,        # Chưa xác nhận được trạng thái đồng hồ từ gateway C
        "temperature": None,         # Dùng None thay vì 0.0 để tránh hiểu nhầm nhiệt độ đang là 0°C
        "air_humidity": None,        # Dùng None để UI hiển thị "--" thay vì 0%
        "soil_humidity": None,       # Dùng None để tránh nhầm độ ẩm đất 0% (khô hạn giả)
        "face_state": 4,             # Mã 4 = FACE_FAULT khớp với màn hình LVGL
        "face_key": "FAULT",         # Khóa trạng thái để chọn màu/icon cảnh báo trên CSS/SVG
        "face_label": face_label,    # Nhãn trạng thái dễ hiểu cho người dùng cuối
        "motor_state": 0,            # Mặc định an toàn: hiển thị bơm ở trạng thái TẮT (0)
        "auto_mode": 0,              # Mặc định an toàn: hiển thị chế độ MANUAL (0)
        "sensor_flags": 0,           # Bitmask rỗng vì không đọc được cờ từ tiến trình C
        "fault_code": 6,             # Mã 6 = Mất kết nối gateway / ESP32
        "fault_label": fault_label,  # Giải thích chi tiết lỗi tệp/gateway
        "esp_rx_count": 0,           # Bộ đếm gói tin nhận được = 0
        "age_sec": None,             # Không xác định được tuổi mẫu đo
        "timestamp": "",             # Chuỗi mốc thời gian cảm biến rỗng
        "status": status,            # Mã trạng thái kỹ thuật phục vụ chẩn đoán
        "server_time": server_time,  # Giờ máy chủ để người dùng biết Web Flask vẫn đang phản hồi
    }


# ==============================================================================
# HÀM ĐỌC TELEMETRY TỨC THỜI TỪ RAM TMPFS & PHÁT HIỆN STALE > 15 GIÂY
# ==============================================================================
def read_live_state(live_json_path: str, esp_stale_ms: int = 15000) -> dict[str, Any]:
    """
    Đọc tệp trạng thái nguyên tử trên RAM tmpfs (`live_state.json`) và tính toán
    các cờ fail-safe (stale, lỗi cảm biến, tuổi gói tin, trạng thái biểu cảm).

    Cơ chế bảo vệ thời gian thực:
      - Đọc thuần từ RAM tmpfs (`/run/ce224/live_state.json`), hoàn toàn không
        truy cập thẻ nhớ/Flash hay SQLite (Zero Flash Wear).
      - Phát hiện mất kết nối ESP32 (`stale > esp_stale_ms`, mặc định 15 giây)
        bằng đồng hồ đơn điệu `time.monotonic_ns()` so với `sensor_mono_ms` do
        tiến trình C ghi ra; cơ chế này miễn nhiễm hoàn toàn với bước nhảy đồng hồ
        tường khi NTP cập nhật giờ hoặc khi mất pin RTC sau khi khởi động lại.
      - Khi phát hiện `stale`, tự động ép `face_state = 4 (FAULT)`, `esp_connected = False`
        và `fault_code = 6` (nếu chưa có mã lỗi cụ thể hơn) để đồng bộ cảnh báo với LCD.

    Args:
        live_json_path (str): Đường dẫn tuyệt đối tới `live_state.json` trên tmpfs.
        esp_stale_ms (int): Ngưỡng quá hạn mất gói từ ESP32 tính theo mili-giây (mặc định 15000).

    Returns:
        dict[str, Any]: Bản ghi telemetry đã chuẩn hóa, làm tròn và gắn đầy đủ cờ an toàn.
    """
    # Ghi nhận thời gian máy chủ hiện tại để phản hồi cho frontend biết backend vẫn sống
    server_time = datetime.datetime.now().strftime("%Y-%m-%dT%H:%M:%S")
    # Nếu đường dẫn rỗng hoặc ce224_tcp_server chưa khởi tạo tệp live_state.json -> trả về trạng thái offline an toàn
    if not live_json_path or not os.path.exists(live_json_path):
        return _offline_state(
            "Chưa có dữ liệu từ ce224-tcp",
            "Không tìm thấy /run/ce224/live_state.json",
            "TCP_GATEWAY_OFFLINE",
            server_time,
        )

    # Mở đọc tệp JSON từ RAM tmpfs (do C cập nhật bằng atomic rename nên không gặp trạng thái ghi dở dang)
    try:
        with open(live_json_path, "r", encoding="utf-8") as fh:
            raw = json.load(fh)
    except (OSError, ValueError):
        # Bắt lỗi I/O (tệp bị xóa tạm thời, thiếu quyền) hoặc JSON hỏng -> trả về trạng thái fail-safe
        return _offline_state(
            "Lỗi đọc live_state.json",
            "Không thể giải mã JSON trạng thái",
            "READ_ERROR",
            server_time,
        )

    # Giải nén các trường đếm gói, bitmask cờ và mã lỗi từ JSON do ce224_tcp_server xuất ra
    rx_count = int(raw.get("esp_rx_count", 0))
    flags = int(raw.get("sensor_flags", 0))
    fault_code = int(raw.get("fault_code", 0))
    # Ưu tiên trường boolean tường minh nếu có, nếu không tự giải mã từ bitmask FLAG_ESP_CONNECTED (bit 2)
    esp_connected = bool(raw.get("esp_connected", (flags & FLAG_ESP_CONNECTED) != 0))
    # Tương tự: lấy cờ cảm biến hợp lệ trực tiếp hoặc giải mã từ bitmask FLAG_SENSOR_VALID (bit 0)
    sensor_valid = bool(raw.get("sensor_valid", (flags & FLAG_SENSOR_VALID) != 0))
    # Coi là lỗi cảm biến nếu bit FLAG_SENSOR_FAULT (bit 1) bật HOẶC mã fault_code khác 0
    sensor_fault = (flags & FLAG_SENSOR_FAULT) != 0 or fault_code != 0
    # Giải mã bit FLAG_CLOCK_VALID (bit 3) xác nhận đồng hồ hệ thống đã đồng bộ hợp lệ
    clock_valid = (flags & FLAG_CLOCK_VALID) != 0
    # Nếu rx_count == 0 nghĩa là ce224-tcp vừa khởi động và đang chờ bản tin đầu tiên từ ESP32
    waiting_first = rx_count == 0

    # Đọc đồng hồ đơn điệu (monotonic_ns chia 1.000.000 ra ms): luôn tăng đều, không bị nhảy lùi/tới khi NTP đổi giờ
    now_mono_ms = time.monotonic_ns() // 1_000_000
    # Mốc monotonic (ms) ghi tại thời điểm ce224_tcp_server nhận gói ESP32 gần nhất (cùng clock CLOCK_MONOTONIC của kernel)
    sensor_mono_ms = int(raw.get("sensor_mono_ms", 0))
    # Đồng hồ Unix epoch (ms) dùng dự phòng để tính tuổi hiển thị `age_sec` cho người dùng
    now_epoch_ms = int(time.time() * 1000)
    sensor_epoch_ms = int(raw.get("sensor_epoch_ms", 0))

    # Tính tuổi của gói dữ liệu (đơn vị giây, làm tròn 1 chữ số thập phân) để hiển thị trên Dashboard
    age_sec: float | None = None
    if sensor_epoch_ms > 0 and now_epoch_ms >= sensor_epoch_ms:
        age_sec = round((now_epoch_ms - sensor_epoch_ms) / 1000.0, 1)
    elif sensor_mono_ms > 0 and now_mono_ms >= sensor_mono_ms:
        # Dự phòng sang chênh lệch đồng hồ đơn điệu nếu mốc epoch chưa có hoặc đồng hồ tường vừa bị lùi
        age_sec = round((now_mono_ms - sensor_mono_ms) / 1000.0, 1)

    # Kiểm tra quá hạn kết nối (> 15.000 ms) bằng đồng hồ đơn điệu:
    # Chỉ đánh dấu stale khi đã từng nhận >= 1 gói, có sensor_mono_ms hợp lệ và độ trễ vượt ngưỡng esp_stale_ms
    mono_stale = (
        rx_count > 0
        and sensor_mono_ms > 0
        and now_mono_ms >= sensor_mono_ms
        and (now_mono_ms - sensor_mono_ms) > esp_stale_ms
    )
    # Tổng hợp cờ stale: bỏ qua lúc mới khởi động (waiting_first), báo stale nếu cờ esp_connected=False HOẶC quá hạn mono_stale
    stale = (not waiting_first) and ((not esp_connected) or mono_stale)

    # Đọc mã biểu cảm gốc (mặc định 1 = NORMAL) và ép chuyển sang FAULT (4) nếu phát hiện mất kết nối (stale)
    face_state = int(raw.get("face_state", 1))
    if stale:
        face_state = 4                                      # Ép biểu cảm về FAULT đồng bộ với màn hình LCD
        fault_code = 6 if fault_code == 0 else fault_code   # Gán mã lỗi 6 (Mất kết nối ESP32 >15s) nếu chưa có lỗi khác
        esp_connected = False                               # Đồng bộ cờ kết nối về False
    # Tra cứu cặp (face_key, nhãn mặc định) từ bảng FACE_META, fallback an toàn về NORMAL nếu mã lạ
    face_key, default_face_label = FACE_META.get(face_state, ("NORMAL", "Bình thường"))

    # Xác định chuỗi nhãn trạng thái hiển thị theo thứ tự ưu tiên từ nghiêm trọng nhất xuống bình thường
    if stale:
        face_label = "Mất kết nối ESP32"
    elif waiting_first:
        face_label = "Đang chờ gói đầu tiên từ ESP32..."
    elif sensor_fault and raw.get("status"):
        # Nếu cảm biến lỗi và tiến trình C gửi kèm chuỗi chẩn đoán cụ thể thì ưu tiên hiển thị chuỗi đó
        face_label = str(raw["status"])
    else:
        face_label = default_face_label

    # Đóng gói từ điển JSON chuẩn hóa trả cho endpoint GET /api/live và /api/health
    return {
        "available": True,                                                  # Đọc thành công tệp live_state.json
        "stale": stale,                                                     # True nếu mất kết nối ESP32 > 15s
        "waiting_first": waiting_first,                                     # True nếu chưa nhận gói đầu sau boot
        "esp_connected": esp_connected,                                     # Trạng thái kết nối ESP32 đã qua lọc stale
        "sensor_valid": sensor_valid,                                       # Bit FLAG_SENSOR_VALID
        "sensor_fault": sensor_fault or stale,                              # Bật cờ lỗi chung khi cảm biến lỗi hoặc mất ESP32
        "clock_valid": clock_valid,                                         # Bit FLAG_CLOCK_VALID (đã đồng bộ giờ)
        "temperature": round(float(raw.get("temperature", 0.0)), 2),        # Nhiệt độ (°C) làm tròn 2 chữ số thập phân
        "air_humidity": round(float(raw.get("air_humidity", 0.0)), 2),      # Độ ẩm không khí (%) làm tròn 2 chữ số
        "soil_humidity": round(float(raw.get("soil_humidity", 0.0)), 2),    # Độ ẩm đất (%) làm tròn 2 chữ số
        "face_state": face_state,                                           # Mã số biểu cảm 0..4 (khớp LVGL)
        "face_key": face_key,                                               # Khóa chuỗi SAD/NORMAL/HAPPY/HOT/FAULT
        "face_label": face_label,                                           # Nhãn tiếng Việt ưu tiên hiển thị trên UI
        "motor_state": 1 if int(raw.get("motor_state", 0)) else 0,          # Chuẩn hóa trạng thái bơm nhị phân 0 (Tắt) / 1 (Bật)
        "auto_mode": 1 if int(raw.get("auto_mode", 0)) else 0,              # Chuẩn hóa chế độ nhị phân 0 (MANUAL) / 1 (AUTO)
        "sensor_flags": flags,                                              # Giá trị bitmask gốc để hỗ trợ chẩn đoán sâu
        "fault_code": fault_code,                                           # Mã lỗi cuối cùng 0..6
        "fault_label": FAULT_META.get(fault_code, str(raw.get("status", "Lỗi cảm biến"))),  # Mô tả lỗi tiếng Việt
        "esp_rx_count": rx_count,                                           # Tổng số gói đã nhận từ ESP32 kể từ lúc khởi động
        "age_sec": age_sec,                                                 # Tuổi mẫu đo hiện tại tính theo giây
        "timestamp": str(raw.get("timestamp", "")),                         # Mốc thời gian của mẫu đo do gateway gắn
        "status": str(raw.get("status", "")),                               # Chuỗi trạng thái nguyên bản từ ce224_tcp_server
        "server_time": server_time,                                         # Mốc thời gian máy chủ Flask lúc phục vụ request
    }


# ==============================================================================
# CƠ CHẾ RPC CHUNG QUA UNIX DOMAIN STREAM SOCKET (AF_UNIX SOCK_STREAM)
# ==============================================================================
def _unix_stream_rpc(
    sock_path: str, payload: bytes, timeout_sec: float = 1.5
) -> tuple[bool, dict[str, Any] | str, float]:
    """
    Gửi một dòng lệnh qua Unix Domain `SOCK_STREAM`, đọc phản hồi JSON ACK và đo độ trễ.

    Cơ chế an toàn & hiệu năng:
      - Kiểm tra khả dụng `socket.AF_UNIX` để hoạt động an toàn trên nền tảng không hỗ trợ.
      - Dùng `time.perf_counter()` (độ phân giải cao, đơn điệu) để đo chính xác độ trễ
        khứ hồi `latency_ms` kể cả trong nhánh lỗi/timeout.
      - Dùng context manager `with socket.socket(...)` đảm bảo giải phóng file descriptor
        ngay lập tức sau mỗi lần gọi, không rò rỉ socket.
      - Vòng lặp `recv(1024)` dừng ngay khi gặp ký tự kết thúc dòng `\\n` HOẶC đạt trần
        an toàn `4096 bytes` (chặn rủi ro bị peer lỗi bơm dữ liệu vô hạn gây cạn RAM).

    Args:
        sock_path (str): Đường dẫn tệp Unix socket đích (ví dụ `/run/ce224/ctrl.sock`).
        payload (bytes): Dữ liệu byte kết thúc bằng ký tự xuống dòng `\\n`.
        timeout_sec (float): Giới hạn thời gian cho cả quá trình connect/send/recv (giây).

    Returns:
        tuple[bool, dict[str, Any] | str, float]:
            - Phần tử 0 (`ok`): `True` nếu nhận được JSON có `"status": "ok"`, ngược lại `False`.
            - Phần tử 1 (`resp_or_err`): Dict JSON phản hồi khi thành công, hoặc chuỗi mô tả lỗi.
            - Phần tử 2 (`elapsed_ms`): Thời gian khứ hồi RPC tính bằng mili-giây (làm tròn 2 chữ số).
    """
    # Bảo vệ đa nền tảng (ví dụ Windows cũ không hỗ trợ AF_UNIX)
    if not hasattr(socket, "AF_UNIX"):
        return False, "AF_UNIX sockets are not supported on this OS", 0.0

    # Bấm giờ độ phân giải cao trước khi thiết lập kết nối Unix socket
    t0 = time.perf_counter()
    try:
        # Mở kết nối Unix SOCK_STREAM trong khối with để đảm bảo đóng FD ngay khi rời khối
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
            # Áp dụng timeout cứng cho connect/sendall/recv tránh treo luồng worker Waitress
            sock.settimeout(timeout_sec)
            # Kết nối tới daemon cục bộ (kernel đồng thời truyền credentials SO_PEERCRED)
            sock.connect(sock_path)
            # Gửi trọn vẹn toàn bộ dòng lệnh (sendall lặp tới khi gửi đủ mọi byte)
            sock.sendall(payload)
            # Bộ đệm hứng từng mảnh phản hồi cho đến khi gặp '\n' hoặc chạm ngưỡng 4096 byte
            chunks: list[bytes] = []
            while True:
                chunk = sock.recv(1024)
                if not chunk:
                    # Đầu bên kia đã đóng kết nối (EOF) -> dừng vòng lặp đọc
                    break
                chunks.append(chunk)
                # Thoát ngay khi thấy kết thúc dòng NDJSON hoặc tổng dung lượng >= 4 KiB (chống vòng lặp vô hạn)
                if b"\n" in chunk or sum(len(c) for c in chunks) >= 4096:
                    break
        # Tính tổng độ trễ khứ hồi RPC (ms) ngay sau khi đóng socket
        elapsed_ms = round((time.perf_counter() - t0) * 1000.0, 2)
        # Ghép mảnh byte và giải mã UTF-8 an toàn (thay thế byte lỗi thay vì văng ngoại lệ)
        raw_text = b"".join(chunks).decode("utf-8", errors="replace").strip()
        if not raw_text:
            return False, "Empty response from IPC service", elapsed_ms
        # Chỉ phân tích dòng đầu tiên của giao thức JSON-per-line
        parsed = json.loads(raw_text.splitlines()[0])
        # Giao thức nội bộ CE224 quy ước trường "status": "ok" biểu thị lệnh đã được chấp nhận
        if parsed.get("status") != "ok":
            return False, str(parsed.get("msg", "IPC command rejected")), elapsed_ms
        return True, parsed, elapsed_ms
    except (OSError, ValueError, json.JSONDecodeError) as exc:
        # Ghi nhận độ trễ ngay cả khi thất bại (timeout, connection refused, socket chưa tồn tại, JSON hỏng)
        elapsed_ms = round((time.perf_counter() - t0) * 1000.0, 2)
        return False, str(exc), elapsed_ms


# ==============================================================================
# CÁC HÀM GIAO TIẾP CÔNG KHAI TỚI 3 DAEMON NỀN (TCP, HMI, DB)
# ==============================================================================
def send_ctrl_cmd(
    ctrl_sock_path: str, cmd_obj: dict[str, Any], timeout_sec: float = 1.5
) -> tuple[bool, dict[str, Any] | str, float]:
    """
    Gửi lệnh điều khiển JSON trực tiếp tới tiến trình C `ce224_tcp_server` qua `ctrl.sock`.

    Đường lệnh này bỏ qua hoàn toàn Python DB & SQLite để đảm bảo độ trễ ~1 ms cho
    các tác vụ an toàn (`SET_MODE`, `SET_MOTOR`, `EMERGENCY_STOP`, `PING`).

    Args:
        ctrl_sock_path (str): Đường dẫn socket `/run/ce224/ctrl.sock`.
        cmd_obj (dict[str, Any]): Đối tượng lệnh JSON (ví dụ `{"cmd": "SET_MOTOR", ...}`).
        timeout_sec (float): Thời gian chờ ACK tối đa (mặc định 1.5 giây).

    Returns:
        tuple[bool, dict[str, Any] | str, float]: `(ok, ack_dict_hoặc_lỗi, latency_ms)`.
    """
    # Mã hóa JSON dạng nén không khoảng trắng thừa (separators) + ký tự xuống dòng '\n' theo giao thức NDJSON
    line = (json.dumps(cmd_obj, separators=(",", ":")) + "\n").encode("utf-8")
    return _unix_stream_rpc(ctrl_sock_path, line, timeout_sec=timeout_sec)


def ping_ctrl(ctrl_sock_path: str, timeout_sec: float = 0.8) -> tuple[bool, float]:
    """
    Gửi gói kiểm tra sức khỏe `PING` tới `ce224_tcp_server` và đo độ trễ phản hồi.

    Được gọi bởi endpoint `GET /api/health` để xác nhận kênh điều khiển bơm trực tiếp
    đang sẵn sàng hoạt động.

    Args:
        ctrl_sock_path (str): Đường dẫn socket `/run/ce224/ctrl.sock`.
        timeout_sec (float): Thời gian chờ ngắn (mặc định 0.8 giây) cho phép kiểm tra sức khỏe nhanh.

    Returns:
        tuple[bool, float]: `(ctrl_ok, latency_ms)` — trạng thái sống và độ trễ (ms).
    """
    ok, _resp, ms = send_ctrl_cmd(ctrl_sock_path, {"cmd": "PING"}, timeout_sec=timeout_sec)
    return ok, ms


def send_hmi_button(hmi_sock_path: str, button: str) -> tuple[bool, str]:
    """
    Bơm sự kiện nhấn phím ảo (4 nút điều hướng LCD) tới tiến trình `ce224_hmi` qua `SOCK_DGRAM`.

    Sử dụng datagram không kết nối (fire-and-forget) khớp với cơ chế vòng lặp sự kiện
    non-blocking của LVGL trên màn hình ILI9341 2.4". Chỉ chấp nhận đúng 4 tên phím
    trong allowlist `VALID_HMI_BUTTONS` nhằm ngăn chặn tiêm lệnh không hợp lệ.

    Args:
        hmi_sock_path (str): Đường dẫn datagram socket `/run/ce224/hmi.sock`.
        button (str): Tên nút cần gửi (`UP`, `DOWN`, `OK`, `ESC` — không phân biệt hoa thường).

    Returns:
        tuple[bool, str]: `(True, "BTN <KEY>")` nếu gửi thành công, ngược lại `(False, lý_do_lỗi)`.
    """
    # Chuẩn hóa tên phím (bỏ khoảng trắng thừa, viết hoa) trước khi đối chiếu allowlist
    btn = button.strip().upper()
    if btn not in VALID_HMI_BUTTONS:
        return False, f"Invalid button: {button}"
    # Kiểm tra nền tảng có hỗ trợ Unix socket hay không
    if not hasattr(socket, "AF_UNIX"):
        return False, "AF_UNIX sockets are not supported on this OS"
    # Xác nhận tệp socket của ce224-hmi đã được daemon tạo ra trước khi gửi datagram
    if not os.path.exists(hmi_sock_path):
        return False, "ce224-hmi socket is not active"
    try:
        # Mở socket AF_UNIX SOCK_DGRAM tạm thời, gửi 1 gói tin ASCII "BTN <KEY>" rồi tự đóng FD
        with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as sock:
            sock.settimeout(0.5)
            sock.sendto(f"BTN {btn}".encode("ascii"), hmi_sock_path)
        return True, f"BTN {btn}"
    except OSError as exc:
        # Trả về chi tiết lỗi hệ điều hành (ví dụ ECONNREFUSED khi socket mồ côi)
        return False, str(exc)


def send_db_chart_sync(
    db_sock_path: str, metric: str, range_mode: str, value: str, timeout_sec: float = 2.0
) -> tuple[bool, dict[str, Any] | str, float]:
    """
    Gửi yêu cầu `CHART_REQ` tới `Database_manager.py` để đồng bộ vẽ biểu đồ lên màn hình LCD.

    Khi nhận được lệnh này qua `/run/ce224/db.sock`, `Database_manager.py` sẽ truy vấn
    SQLite, đóng gói tệp nhị phân 600 byte `/run/ce224/chart.bin` (kèm CRC32) bằng
    atomic rename và bắn tín hiệu đánh thức màn hình `ce224_hmi` tự cập nhật đồ thị.

    Args:
        db_sock_path (str): Đường dẫn socket `/run/ce224/db.sock`.
        metric (str): Đại lượng cần vẽ (`temperature`, `air_humidity`, `soil_humidity`).
        range_mode (str): Chế độ khoảng thời gian (`TIME` theo giờ hôm nay hoặc `DAYS` theo số ngày).
        value (str): Tham số đi kèm (ví dụ `08:00:00` cho `TIME` hoặc `1`/`7` cho `DAYS`).
        timeout_sec (float): Thời gian chờ phản hồi từ dịch vụ DB (mặc định 2.0 giây).

    Returns:
        tuple[bool, dict[str, Any] | str, float]: `(ok, resp_dict_hoặc_lỗi, latency_ms)`.
    """
    # Chuyển tên metric sang mã số nguyên 0/1/2 theo bảng ánh xạ allowlist CHART_TYPE_MAP
    chart_type = CHART_TYPE_MAP.get(metric)
    if chart_type is None:
        return False, "Metric must be temperature, air_humidity, or soil_humidity", 0.0
    # Chuẩn hóa và kiểm tra nghiêm ngặt chế độ khoảng thời gian (chỉ chấp nhận TIME hoặc DAYS)
    rm = range_mode.strip().upper()
    if rm not in ("TIME", "DAYS"):
        return False, "range_mode must be TIME or DAYS", 0.0
    # Đóng gói lệnh văn bản ASCII khớp cú pháp parser trong Database_manager.py
    line = f"CHART_REQ {chart_type} {rm} {value.strip()}\n".encode("ascii")
    return _unix_stream_rpc(db_sock_path, line, timeout_sec=timeout_sec)
