# CE224 v2 — Tài Liệu Giải Phẫu Mã Nguồn, Socket, SQLite & Cây Gọi Hàm Toàn Hệ Thống

> **Phạm vi tài liệu**: Giải thích từ gốc tới ngọn cho người đọc/review code (kể cả người mới học C & Embedded Linux) toàn bộ 4 tiến trình trên **Orange Pi Zero 3W**:
> 1. **`tcp/`** (`ce224-tcp.service` — C11 Edge Gateway)
> 2. **`Database_manager.py` & SQLite WAL** (`ce224-db.service` — Python SQLite Engine)
> 3. **`hmi_lvgl/`** (`ce224-hmi.service` — C11 LVGL + SPI + GPIO IRQ)
> 4. **`web_flask/`** (`ce224-web.service` — Python Flask/Waitress + Offline SVG Frontend)
>
> *Ghi chú: File [`README.md`](./README.md) gốc của dự án được giữ nguyên (chứa pinout, Device Tree, CI/CD, câu hỏi bảo vệ). File này tập trung sâu vào **giải phẫu code từng hàm, bản chất SQLite, kiểm kê toàn bộ Socket và phân cấp gọi hàm Cấp 1 → Cấp 4**.*

---

## Mục Lục

1. [Bức Tranh Tổng Thể Toàn Project & Luồng Dữ Liệu Liên Kết Hàm](#1-bức-tranh-tổng-thể-toàn-project--luồng-dữ-liệu-liên-kết-hàm)
2. [Giải Phẫu Chi Tiết Thư Mục `tcp/` (Header trước → Source sau)](#2-giải-phẫu-chi-tiết-thư-mục-tcp-header-trước--source-sau)
3. [Giải Phẫu Database SQLite: Thực Thể Hay Thư Mục? Nằm Ở Đâu? Đọc/Ghi Thế Nào?](#3-giải-phẫu-database-sqlite-thực-thể-hay-thư-mục-nằm-ở-đâu-đọcghi-thế-nào)
4. [Kiểm Kê TOÀN BỘ Socket Trong Hệ Thống (Keep-Alive vs Tạm Thời, Config C & Python, Liên Kết Input → Output)](#4-kiểm-kê-toàn-bộ-socket-trong-hệ-thống-keep-alive-vs-tạm-thời-config-c--python-liên-kết-input--output)
5. [Phân Cấp Hàm Toàn Project (Cấp 1 → Cấp 2 → Cấp 3 → Cấp 4)](#5-phân-cấp-hàm-toàn-project-cấp-1--cấp-2--cấp-3--cấp-4)
6. [Tóm Tắt Nhanh `hmi_lvgl/`, `Database_manager.py` & `web_flask/` Để Đối Chiếu Chéo](#6-tóm-tắt-nhanh-hmi_lvgl-database_managerpy--web_flask-để-đối-chiếu-chéo)

---

## 1. Bức Tranh Tổng Thể Toàn Project & Luồng Dữ Liệu Liên Kết Hàm

### 1.1. 4 Tiến Trình Chạy Song Song & Cách Chúng Nói Chuyện Với Nhau

Trên Orange Pi Zero 3W, khi bật nguồn, `systemd` khởi động **4 tiến trình độc lập** dưới user không đặc quyền `ce224`:

```mermaid
flowchart TB
    ESP["ESP32 Node\nCam bien + Relay + AUTO FSM"]
    USER_LCD["Nguoi dung tai mach\nMan hinh LCD 320x240 + 4 Nut bam"]
    USER_WEB["Trinh duyet LAN\nhttp://IP-OrangePi:5000"]
    SYSD["systemd PID 1\nGiam sat READY / WATCHDOG 30s"]

    subgraph OPI["Orange Pi Zero 3W (/opt/ce224, User=ce224)"]
        subgraph P1["1. ce224-tcp (C11: tcp/server_tcp.c)"]
            TCP_MAIN["poll() loop\nUDP 5000 | TCP 5007/8080 | ctrl.sock"]
        end

        subgraph P2["2. ce224-db (Python: Database_manager.py)"]
            DB_MAIN["selectors/epoll loop\nLắng nghe db.sock"]
        end

        subgraph P3["3. ce224-hmi (C11: hmi_lvgl/src/main.c)"]
            HMI_MAIN["Thread 1: LVGL 5ms loop\nThread 2: btn_irq poll() 0% CPU"]
        end

        subgraph P4["4. ce224-web (Python: web_flask/run_server.py)"]
            WEB_MAIN["Waitress WSGI (4 threads)\nFlask app.py + db_repo.py"]
        end

        subgraph RAM["Tang RAM tmpfs (Mat khi reboot - 0 hao mon the nho)"]
            SHM["/dev/shm/ce224_shm\n128 B C11 Atomic Seqlock"]
            LIVE["/run/ce224/live_state.json\nJSON trang thai 2s (atomic rename)"]
            CHART["/run/ce224/chart.bin\n600 B + IEEE CRC32 (atomic rename)"]
            S_CTRL["Socket: /run/ce224/ctrl.sock\nAF_UNIX SOCK_STREAM"]
            S_DB["Socket: /run/ce224/db.sock\nAF_UNIX SOCK_STREAM"]
            S_HMI["Socket: /run/ce224/hmi.sock\nAF_UNIX SOCK_DGRAM"]
        end

        subgraph FLASH["Tang Flash ben vung (/var/lib/ce224/)"]
            SQLITE[("sensor_data.db\n+ sensor_data.db-wal\n+ sensor_data.db-shm")]
        end
    end

    ESP <-->|"UDP:5000 Discovery\nTCP:5007/8080 Keep-Alive"| TCP_MAIN
    USER_LCD <-->|"SPI /dev/spidev3.0\nGPIO IRQ / evdev"| HMI_MAIN
    USER_WEB <-->|"HTTP TCP:5000"| WEB_MAIN

    TCP_MAIN -->|"Single-Writer STLR"| SHM
    TCP_MAIN -->|"Atomic rename"| LIVE
    TCP_MAIN -->|"DGRAM SENSOR_UPD"| S_HMI
    TCP_MAIN -->|"Async JSON 25ms"| S_DB
    S_CTRL -->|"SET_MODE / SET_MOTOR / PING"| TCP_MAIN

    SHM -->|"O_RDONLY LDAR"| HMI_MAIN
    HMI_MAIN -->|"Direct C-to-C ACK <50ms"| S_CTRL
    HMI_MAIN -->|"CHART_REQ"| S_DB
    S_HMI -->|"Wakeup + BTN ao"| HMI_MAIN
    CHART -->|"Doc + check CRC32"| HMI_MAIN

    S_DB -->|"Receive JSON / CHART_REQ"| DB_MAIN
    DB_MAIN -->|"Atomic rename 600 B"| CHART
    DB_MAIN -->|"DGRAM CHART_READY/ERR"| S_HMI
    DB_MAIN <-->|"DUY NHAT GHI (5p/lan + bom)"| SQLITE

    LIVE -->|"Doc RAM 2s"| WEB_MAIN
    WEB_MAIN -->|"Direct Control & E-Stop"| S_CTRL
    WEB_MAIN -->|"BTN UP/DOWN/OK/ESC"| S_HMI
    WEB_MAIN -->|"CHART_REQ dong bo LCD"| S_DB
    SQLITE -->|"CHI DOC (?mode=ro + 5 lop)"| WEB_MAIN

    TCP_MAIN -.->|"NOTIFY_SOCKET"| SYSD
    DB_MAIN -.->|"NOTIFY_SOCKET"| SYSD
    HMI_MAIN -.->|"NOTIFY_SOCKET"| SYSD
    WEB_MAIN -.->|"NOTIFY_SOCKET"| SYSD
```

### 1.2. Bản Đồ Chuyển Tiếp Dữ Liệu Giữa Các Hàm ("Output Thằng Này Là Input Thằng Kia")

Sơ đồ dưới đây cho thấy **chuỗi hàm thực sự chạy nối đuôi nhau** qua 3 kịch bản cốt lõi nhất của dự án:

```mermaid
flowchart LR
    subgraph FLOW1["Luong 1: Cam bien ESP32 -> LCD + Web + SQLite"]
        direction LR
        F1A["server_tcp.c\nprocess_esp_read()"]
        F1B["server_tcp.c\nextract_next_frame_buf()"]
        F1C["server_tcp.c\nhandle_esp_json_frame()"]
        F1D["ce224_hmac.c\nce224_verify_sensor_hmac()"]
        F1E["sensor_diag.c\nce224_validate_sensor()"]
        F1F["server_tcp.c\nshm_publish_state()\npublish_live_state_tmpfs()\nnotify_hmi_dgram()\nsend_db_event_async()"]
        F1G["ipc_client.c\nipc_poll_events()\nipc_read_shm_snapshot()"]
        F1H["ui_screens.c\nui_screens_handle_ipc()\nrefresh_sensor_and_pump_ui()"]
        F1I["ili9341_dma.c\nili9341_dma_lvgl_flush_cb()"]
        F1J["ipc_bridge.py\nread_live_state()"]
        F1K["Database_manager.py\n_read_client() -> process_message()\nhandle_sensor_live()"]

        F1A --> F1B --> F1C
        F1C --> F1D
        F1C --> F1E
        F1C --> F1F
        F1F -->|"SHM + hmi.sock"| F1G --> F1H --> F1I
        F1F -->|"live_state.json"| F1J
        F1F -->|"db.sock"| F1K
    end
```

```mermaid
flowchart LR
    subgraph FLOW2["Luong 2: Bam nut Bat/Tat Bom (LCD hoac Web) -> ESP32 (KHONG QUA SQLite)"]
        direction LR
        F2A["btn_irq.c\nbtn_irq_thread_fn()\nqueue_push()"]
        F2B["main.c -> ui_screens.c\nbtn_irq_pop()\nui_screens_handle_button()"]
        F2C["ipc_client.c\nipc_send_motor_cmd()\nunix_stream_rpc()"]
        F2W["app.py -> ipc_bridge.py\napi_control_motor()\nsend_ctrl_cmd()"]
        F2D["server_tcp.c\nprocess_ctrl_read()\nhandle_ctrl_json_frame()"]
        F2E["server_tcp.c\npush_json_to_all_esp32()\n+ send ACK + SHM + tmpfs"]
        F2F["Database_manager.py\nrecord_pump_transition()\nINSERT/UPDATE watering_log"]

        F2A --> F2B --> F2C -->|"ctrl.sock"| F2D
        F2W -->|"ctrl.sock"| F2D
        F2D --> F2E
        F2D -.->|"Async db.sock"| F2F
    end
```

```mermaid
flowchart LR
    subgraph FLOW3["Luong 3: Xem Bieu Do Lich Su Tren LCD"]
        direction LR
        F3A["ui_screens.c\nui_screens_handle_button()"]
        F3B["ipc_client.c\nipc_request_chart_days()\nunix_stream_rpc()"]
        F3C["Database_manager.py\nprocess_message()\nhandle_chart_req()"]
        F3D["Database_manager.py\npack_chart_blob() 600B+CRC32\nwrite_chart_blob_atomic()\nnotify_hmi(CHART_READY)"]
        F3E["ipc_client.c\nipc_poll_events()\nipc_read_chart_blob()"]
        F3F["ui_screens.c\nui_screens_handle_ipc()\npopulate_chart_from_blob()"]

        F3A --> F3B -->|"db.sock"| F3C --> F3D -->|"chart.bin + hmi.sock"| F3E --> F3F
    end
```

---

## 2. Giải Phẫu Chi Tiết Thư Mục `tcp/` (Header trước → Source sau)

Thư mục [`tcp/`](./tcp/) biên dịch thành 1 binary duy nhất **`ce224_tcp_server`** (từ 3 file `.c`: `server_tcp.c`, `sensor_diag.c`, `ce224_hmac.c`, cộng header `jsmn.h` và `../hmi_lvgl/inc/ce224_ipc.h`). Toàn bộ code viết theo chuẩn **ISO C11**, **0 lệnh `malloc`/`free`**, biên dịch cực chặt với `-Wall -Wextra -Werror -Wconversion -Wshadow -fstack-protector-strong`.

### 2.1. Module Kiểm Định Cảm Biến: `sensor_diag.h` → `sensor_diag.c`

#### A. Header [`tcp/sensor_diag.h`](./tcp/sensor_diag.h)
- **`ce224_sensor_sample_t`** ([L22-L26](./tcp/sensor_diag.h#L22-L26)): Gói 3 số đo thô đầu vào (`temperature`, `air_humidity`, `soil_humidity`).
- **`ce224_diag_result_t`** ([L28-L33](./tcp/sensor_diag.h#L28-L33)): Kết quả chẩn đoán trả ra gồm:
  - `valid` (`bool`): dữ liệu có đáng tin cậy về mặt vật lý không?
  - `fault_code` (`ce224_fault_code_t`): mã lỗi cụ thể (`0..6`).
  - `face_state` (`ce224_face_state_t`): khuôn mặt hiển thị tương ứng (`0..4`).
  - `reason[32]`: chuỗi mô tả ngắn (ví dụ `"TUOT/CHAP CAM BIEN DAT"`).
- **2 hàm công khai**: `ce224_compute_face_state()` và `ce224_validate_sensor()`.

#### B. Source [`tcp/sensor_diag.c`](./tcp/sensor_diag.c)
- **Các ngưỡng vật lý** ([L10-L15](./tcp/sensor_diag.c#L10-L15)): Nhiệt độ `[-10..80] °C`, độ ẩm `[0..100] %`, ngưỡng nghi tuột/chập cảm biến đất (`<= 0.1%` hoặc `>= 99.9%`).
- **`ce224_compute_face_state(temp, soil)`** ([L17-L29](./tcp/sensor_diag.c#L17-L29)):
  - Thứ tự ưu tiên: `temp > 35°C → FACE_HOT (3)` → `soil < 30% → FACE_SAD (0)` → `soil > 60% → FACE_HAPPY (2)` → mặc định `FACE_NORMAL (1)`.
- **`ce224_validate_sensor(sample)`** ([L31-L91](./tcp/sensor_diag.c#L31-L91)):
  - Kiểm tra theo chuỗi phòng thủ tuần tự: con trỏ `NULL` → `isnan()`/`isinf()` (lỗi số thực hỏng từ DHT22) → nhiệt độ ngoài `[-10..80]` → ẩm KK ngoài `[0..100]` → ẩm đất ngoài `[0..100]` → ẩm đất `<= 0.1%` hoặc `>= 99.9%` (dấu hiệu đứt dây hoặc chập nguồn ADC).
  - Nếu vi phạm bất kỳ bước nào → trả `valid = false`, `face_state = FACE_FAULT` ngay lập tức.
  - Nếu vượt qua hết → trả `valid = true`, `fault_code = CE224_FAULT_NONE`, gọi `ce224_compute_face_state()`, ghi `"OK"`.

---

### 2.2. Module Xác Thực Mật Mã: `ce224_hmac.h` → `ce224_hmac.c`

Mục đích: Tự cài đặt thuật toán **SHA-256** (FIPS 180-4) và **HMAC-SHA256** (FIPS 198-1) thuần C11 để xác thực gói tin ESP32 mà không cần cài OpenSSL và không dùng `malloc`.

#### A. Header [`tcp/ce224_hmac.h`](./tcp/ce224_hmac.h)
- Hằng số: `CE224_SHA256_DIGEST_LEN = 32` byte (256 bit), `CE224_SHA256_HEX_LEN = 64` ký tự hex.
- 5 hàm công khai: `ce224_sha256`, `ce224_hmac_sha256`, `ce224_bytes_to_hex`, `ce224_ct_hex_equal`, `ce224_verify_sensor_hmac`.

#### B. Source [`tcp/ce224_hmac.c`](./tcp/ce224_hmac.c)
- **`sha256_ctx_t`** ([L9-L14](./tcp/ce224_hmac.c#L9-L14)) & **`g_k256[64]`** ([L16-L33](./tcp/ce224_hmac.c#L16-L33)): Bộ đệm trạng thái băm (8 thanh ghi 32-bit, tổng số bit đã băm, khối tạm 64 byte) và 64 hằng số chuẩn SHA-256.
- **`rotr32(x, n)`** ([L35-L38](./tcp/ce224_hmac.c#L35-L38)): Xoay phải bit vòng tròn 32-bit (`(x >> n) | (x << (32 - n))`).
- **`sha256_transform(ctx, block)`** ([L40-L94](./tcp/ce224_hmac.c#L40-L94)): Hàm nén lõi SHA-256 — mở rộng 16 từ 32-bit (Big-Endian) thành 64 từ `w[0..63]`, chạy 64 vòng trộn bit `a..h` rồi cộng dồn vào `ctx->state[0..7]`.
- **`sha256_init(ctx)`** ([L96-L108](./tcp/ce224_hmac.c#L96-L108)): Nạp 8 giá trị khởi tạo chuẩn SHA-256 (`0x6a09e667`, ...).
- **`sha256_update(ctx, data, len)`** ([L110-L122](./tcp/ce224_hmac.c#L110-L122)): Nạp từng byte vào `ctx->data`; hễ đầy đủ 64 byte (512 bit) thì gọi `sha256_transform()`.
- **`sha256_final(ctx, hash)`** ([L124-L160](./tcp/ce224_hmac.c#L124-L160)): Đệm chuẩn SHA-256 (thêm byte `0x80`, đệm `0x00`, gắn độ dài `bitlen` 64-bit Big-Endian vào 8 byte cuối), gọi `sha256_transform()` lần cuối và xuất 32 byte kết quả.
- **`ce224_sha256(data, len, out)`** ([L162-L170](./tcp/ce224_hmac.c#L162-L170)): Hàm bọc 1 lệnh gọi `init → update → final`.
- **`ce224_hmac_sha256(key, key_len, msg, msg_len, out)`** ([L172-L214](./tcp/ce224_hmac.c#L172-L214)):
  - Cài công thức chuẩn $\text{HMAC}(K, m) = \text{SHA256}((K' \oplus \text{opad}) \parallel \text{SHA256}((K' \oplus \text{ipad}) \parallel m))$ với `ipad = 0x36`, `opad = 0x5C`.
  - Nếu khóa dài `> 64` byte thì băm trước bằng `ce224_sha256()`.
  - Cuối hàm gọi `memset(..., 0)` xóa sạch khóa `k_block`, `ipad`, `opad`, `inner_hash` trên stack để tránh lộ khóa trong RAM.
- **`ce224_bytes_to_hex(in, len, out_hex, out_cap)`** ([L216-L233](./tcp/ce224_hmac.c#L216-L233)): Đổi mảng 32 byte nhị phân thành chuỗi 64 ký tự hex chữ thường (`"0123456789abcdef"`).
- **`ascii_tolower(c)`** ([L235-L238](./tcp/ce224_hmac.c#L235-L238)) & **`ce224_ct_hex_equal(a, b, len)`** ([L240-L254](./tcp/ce224_hmac.c#L240-L254)):
  - So sánh 2 chuỗi hex theo **thời gian hằng (constant-time)** — không dừng sớm như `strcmp()` mà luôn duyệt đủ cả 64 ký tự bằng phép `diff |= (ca ^ cb)`. Giúp kẻ tấn công không thể đoán từng byte chữ ký dựa vào thời gian phản hồi nhanh/chậm!
  ```c
  /* So sánh chuỗi chữ ký ở thời gian hằng (không rẽ nhánh dừng sớm) */
  bool ce224_ct_hex_equal(const char *a, const char *b, size_t len)
  {
      uint8_t diff = 0U;                 // Tích lũy mọi khác biệt bit giữa a và b
      size_t  i;
      if (!a || !b) { return false; }    // Phòng thủ con trỏ NULL
      for (i = 0U; i < len; i++) {       // LUÔN chạy hết đủ 64 vòng, không break sớm
          uint8_t ca = ascii_tolower((uint8_t)a[i]); // Đưa về chữ thường để 'A' == 'a'
          uint8_t cb = ascii_tolower((uint8_t)b[i]);
          diff |= (uint8_t)(ca ^ cb);    // XOR ra 0 nếu giống, khác 0 nếu lệch; OR dồn vào diff
      }
      return (diff == 0U);               // Chỉ bằng 0 khi TẤT CẢ 64 ký tự trùng khớp
  }
  ```
- **`ce224_verify_sensor_hmac(...)`** ([L256-L282](./tcp/ce224_hmac.c#L256-L282)):
  - Ghép chuỗi chuẩn hóa `"<device>|<temp:.2f>|<hum:.2f>|<soil:.2f>|<timestamp>"` → tính `ce224_hmac_sha256()` → đổi sang hex → so sánh với chữ ký ESP32 gửi lên bằng `ce224_ct_hex_equal()`.

---

### 2.3. Bộ Tách Token JSON Zero-Allocation: [`tcp/jsmn.h`](./tcp/jsmn.h)

Thay vì dùng thư viện JSON cấp phát động (`malloc` hàng chục node rồi phải `free` dễ gây memory leak), dự án dùng **`jsmn.h`** (header-only):
- **Tư duy hoạt động**: Người gọi cấp sẵn mảng tĩnh `jsmntok_t toks[64]` trên stack. `jsmn_parse()` chỉ quét qua chuỗi JSON 1 lượt và ghi lại **chỉ số vị trí `[start, end)`**, kiểu (`JSMN_OBJECT`, `JSMN_ARRAY`, `JSMN_STRING`, `JSMN_PRIMITIVE`) và chỉ số `parent` của từng phần tử — **0 byte `malloc`**!
- **6 hàm `static inline`**:
  1. `jsmn_init()` ([L44-L49](./tcp/jsmn.h#L44-L49)): Đặt con trỏ quét `pos=0`, `toknext=0`, `toksuper=-1`.
  2. `jsmn_alloc_token()` ([L51-L64](./tcp/jsmn.h#L51-L64)): Lấy slot tiếp theo trong mảng `tokens[]` (trả `NULL` nếu quá 64 token).
  3. `jsmn_fill_token()` ([L66-L73](./tcp/jsmn.h#L66-L73)): Điền `type`, `start`, `end`.
  4. `jsmn_parse_primitive()` ([L75-L115](./tcp/jsmn.h#L75-L115)): Tách số (`25.5`, `-10`), `true`, `false`, `null`.
  5. `jsmn_parse_string()` ([L117-L178](./tcp/jsmn.h#L117-L178)): Tách chuỗi `"..."`, kiểm tra ký tự escape hợp lệ (`\"`, `\n`, `\uXXXX`).
  6. `jsmn_parse()` ([L180-L318](./tcp/jsmn.h#L180-L318)): Vòng lặp chính quét từng ký tự `{`, `}`, `[`, `]`, `"`, `:`, `,` và dựng liên kết cha-con giữa các token.

---

### 2.4. Trái Tim Thời Gian Thực: [`tcp/server_tcp.c`](./tcp/server_tcp.c) (1,588 dòng)

#### A. Cấu trúc dữ liệu & biến toàn cục đầu file ([L52-L112](./tcp/server_tcp.c#L52-L112))
- **Các hằng số mạng & an toàn**:
  - `UDP_DISCOVERY_PORT = 5000`, `TCP_ESP32_PORT = 5007`, `TCP_LEGACY_PORT = 8080`.
  - `MAX_ESP_CLIENTS = 8`, `MAX_CTRL_CLIENTS = 8`, `RX_BUF_CAP = 2048 B`, `JSON_MAX_TOKENS = 64`.
  - `ESP_IDLE_TIMEOUT_MS = 30000 ms` (30s chống Slowloris), `CTRL_IDLE_TIMEOUT_MS = 5000 ms` (5s).
  - `FAILSAFE_MAX_PUMP_SEC = 60 s`, `FAILSAFE_HB_TIMEOUT_SEC = 15 s` (tham số Dead-Man Switch gửi kèm xuống ESP32).
- **`tcp_client_t`** ([L76-L84](./tcp/server_tcp.c#L76-L84)): Lưu 1 kết nối ESP32 gồm `fd`, bộ đệm nhận `rx_buf[2048]`, `rx_len`, `peer_ip`, `peer_port`, mốc thời gian nhận gói cuối `last_rx_ms`, cờ `warned_unsigned`.
- **`ctrl_client_t`** ([L86-L93](./tcp/server_tcp.c#L86-L93)): Lưu 1 kết nối từ LCD/Web tới `ctrl.sock` gồm `fd`, `rx_buf[2048]`, `peer_uid`, `peer_pid`, `last_rx_ms`.
- **`g_state`** ([L105](./tcp/server_tcp.c#L105)): Struct `ce224_shm_payload_t` giữ **bản trạng thái gốc duy nhất (Single Source of Truth)** trong RAM của `ce224_tcp_server`.

#### B. Giải thích chi tiết từng nhóm hàm trong [`tcp/server_tcp.c`](./tcp/server_tcp.c)

**Nhóm 1 — Thời gian, Tín hiệu, Systemd & Khóa bí mật ([L116-L222](./tcp/server_tcp.c#L116-L222))**
1. `signal_handler(sig)` ([L116-L120](./tcp/server_tcp.c#L116-L120)): Bắt `SIGINT`/`SIGTERM`, đặt `g_running = 0` để vòng `poll()` thoát êm.
2. `monotonic_ms()` ([L122-L129](./tcp/server_tcp.c#L122-L129)): Lấy thời gian tăng đều (`CLOCK_MONOTONIC`, ms) — dùng tính timeout 15s/30s/5s chống nhảy đồng hồ NTP.
3. `wall_epoch_ms()` ([L131-L138](./tcp/server_tcp.c#L131-L138)): Lấy thời gian đồng hồ thực (`CLOCK_REALTIME`, ms) để hiển thị thời điểm đo.
4. `format_iso_now(out, cap)` ([L140-L150](./tcp/server_tcp.c#L140-L150)): Tạo chuỗi `"YYYY-MM-DDTHH:MM:SS"` bằng `localtime_r()` (thread-safe); trả `true` nếu năm `>= 2026`.
5. `systemd_notify(state)` ([L152-L183](./tcp/server_tcp.c#L152-L183)): Mở tạm Unix DGRAM socket, gửi `"READY=1"` / `"WATCHDOG=1"` / `"STOPPING=1"` tới `$NOTIFY_SOCKET`, rồi `close()` ngay.
6. `ensure_runtime_dir()` ([L185-L191](./tcp/server_tcp.c#L185-L191)): Tạo thư mục `/run/ce224` (mode `0750`) nếu chưa tồn tại.
7. `load_psk(psk_path)` ([L193-L222](./tcp/server_tcp.c#L193-L222)): Nạp khóa bí mật HMAC từ biến môi trường `CE224_PSK` (ưu tiên) hoặc từ file `/etc/ce224/psk.key` (cắt khoảng trắng/xuống dòng ở cuối).

**Nhóm 2 — Xuất Trạng Thái Ra 4 Kênh IPC ([L227-L405](./tcp/server_tcp.c#L227-L405))**
8. `init_shm_single_writer()` ([L227-L255](./tcp/server_tcp.c#L227-L255)): Tạo `/dev/shm/ce224_shm` bằng `shm_open(O_CREAT|O_RDWR, 0640)`, ép đúng kích thước `128 B` bằng `ftruncate()`, rồi `mmap(..., PROT_READ|PROT_WRITE, MAP_SHARED, ...)`.
9. `shm_publish_state()` ([L257-L282](./tcp/server_tcp.c#L257-L282)): **Single-Writer C11 Atomic Seqlock** trên ARM64:
   ```c
   // 1. Đọc seq hiện tại, làm tròn về số chẵn cơ sở
   cur  = atomic_load_explicit(&g_shm->seq, memory_order_relaxed);
   base = (cur == 0U) ? 2U : (cur & ~1U);
   // 2. Chuyển seq sang số LẺ (báo Reader biết: tôi đang ghi, khoan đọc!)
   atomic_store_explicit(&g_shm->seq, base + 1U, memory_order_relaxed);
   // 3. Rào chắn bộ nhớ: cấm CPU đẩy memcpy lên trước bước ghi số lẻ
   atomic_thread_fence(memory_order_release);
   // 4. Chép 120 byte payload vào vùng nhớ dùng chung
   memcpy(&g_shm->payload, &g_state, sizeof(ce224_shm_payload_t));
   // 5. Chuyển seq sang số CHẴN bằng memory_order_release (lệnh STLR trên ARM64)
   //    bảo đảm 100% payload đã thấy được ở mọi nhân CPU trước khi seq chẵn!
   atomic_store_explicit(&g_shm->seq, base + 2U, memory_order_release);
   ```
10. `json_escape_str(src, dst, cap)` ([L284-L306](./tcp/server_tcp.c#L284-L306)): Escape ký tự `"` và `\` và biến ký tự điều khiển (`< 32`) thành dấu cách để chuỗi trạng thái không bao giờ làm vỡ JSON.
11. `publish_live_state_tmpfs()` ([L312-L355](./tcp/server_tcp.c#L312-L355)): Ghi JSON 15 trường trạng thái ra `/run/ce224/live_state.json.tmp` rồi gọi `rename()` nguyên tử sang `/run/ce224/live_state.json` (Web Flask đọc file này mỗi 2s).
12. `notify_hmi_dgram(payload)` ([L357-L371](./tcp/server_tcp.c#L357-L371)): Dùng `g_dgram_fd` (giữ mở sẵn) bắn datagram `"SENSOR_UPD"` không chặn (`MSG_DONTWAIT | MSG_NOSIGNAL`) tới `/run/ce224/hmi.sock`.
13. `send_db_event_async(json_line)` ([L377-L405](./tcp/server_tcp.c#L377-L405)): Mở tạm Unix `SOCK_STREAM`, đặt timeout cực ngắn **25 ms**, kết nối `/run/ce224/db.sock`, gửi 1 dòng JSON rồi `close()` ngay — không chờ phản hồi để **không bao giờ làm treo đường điều khiển bơm** kể cả khi SQLite bận/chết.

**Nhóm 3 — 8 Hàm Tiện Ích Đọc Giá Trị Từ `jsmn` ([L410-L535](./tcp/server_tcp.c#L410-L535))**
14. `jsmn_tok_eq()` ([L410-L418](./tcp/server_tcp.c#L410-L418)): So sánh token kiểu `JSMN_STRING` với tên khóa `s`.
15. `jsmn_find_in_object()` ([L420-L436](./tcp/server_tcp.c#L420-L436)): Tìm vị trí token **giá trị** tương ứng với `key` là con trực tiếp (`parent == obj_idx`) của object `obj_idx`.
16. `jsmn_tok_to_float()` ([L438-L463](./tcp/server_tcp.c#L438-L463)): Chép token primitive ra mảng tạm, chặn `"null"`/`"true"`/`"false"`, chuyển thành `float` bằng `strtof()`.
17. `jsmn_tok_to_i64()` ([L465-L495](./tcp/server_tcp.c#L465-L495)): Chuyển `"true"→1`, `"false"→0`, hoặc số nguyên sang `int64_t` bằng `strtoll()`.
18. `jsmn_tok_to_str()` ([L497-L514](./tcp/server_tcp.c#L497-L514)): Trích xuất chuỗi và unescape `\\`.
19. `jsmn_get_float()`, `jsmn_get_i64()`, `jsmn_get_str()` ([L516-L535](./tcp/server_tcp.c#L516-L535)): 3 hàm bọc gọn ghép `jsmn_find_in_object()` + `jsmn_tok_to_*()`.

**Nhóm 4 — Khởi Tạo Socket & Quản Lý Pool Kết Nối ([L540-L815](./tcp/server_tcp.c#L540-L815))**
20. `set_nonblocking(fd)` ([L540-L546](./tcp/server_tcp.c#L540-L546)): Thêm cờ `O_NONBLOCK` qua `fcntl()` để mọi lệnh đọc/chấp nhận không bao giờ chặn vòng `poll()`.
21. `enable_tcp_keepalive(fd)` ([L548-L565](./tcp/server_tcp.c#L548-L565)): Bật `SO_KEEPALIVE=1`, sau `10s` im lặng gửi probe mỗi `5s`, trượt `3` lần (`25s`) kernel tự cắt kết nối chết (ví dụ ESP32 mất điện đột ngột không gửi TCP FIN):
    ```c
    static void enable_tcp_keepalive(int32_t fd)
    {
        int on = 1, idle = 10, intvl = 5, cnt = 3;
        setsockopt(fd, SOL_SOCKET,  SO_KEEPALIVE,  &on,    sizeof(on));    // Bật cơ chế Keep-Alive ở tầng TCP
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE,  &idle,  sizeof(idle));  // Chờ 10s im lặng trước khi hỏi thăm
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl)); // Cách 5s gửi 1 gói probe
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT,   &cnt,   sizeof(cnt));   // 3 lần không trả lời -> tự đóng kết nối
    }
    ```
22. `create_udp_server(port)` ([L567-L593](./tcp/server_tcp.c#L567-L593)): Tạo UDP socket cổng 5000 (`SO_REUSEADDR`, `SO_BROADCAST`, `O_NONBLOCK`).
23. `create_tcp_listener(bind_addr_host, port)` ([L595-L628](./tcp/server_tcp.c#L595-L628)): Tạo TCP listener (`SO_REUSEADDR`, `SO_REUSEPORT`, `listen(8)`, `O_NONBLOCK`).
24. `create_unix_ctrl_listener(sock_path)` ([L630-L662](./tcp/server_tcp.c#L630-L662)): Xóa socket cũ, tạo Unix `SOCK_STREAM` tại `/run/ce224/ctrl.sock`, cấp quyền `chmod 0660`, `listen(8)`, `O_NONBLOCK`.
25. `init_pools()` ([L664-L675](./tcp/server_tcp.c#L664-L675)): Khởi tạo mảng `g_esp_clients[8]` và `g_ctrl_clients[8]` với `fd = -1`.
26. `close_esp_client(c)` & `close_ctrl_client(c)` ([L677-L693](./tcp/server_tcp.c#L677-L693)): Đóng `fd`, đặt lại `fd = -1`, `rx_len = 0`.
27. `has_active_esp_client()` ([L695-L704](./tcp/server_tcp.c#L695-L704)): Kiểm tra có ít nhất 1 ESP32 đang giữ kết nối TCP hay không.
28. `accept_esp_client(listen_fd, tag)` ([L706-L759](./tcp/server_tcp.c#L706-L759)): Chấp nhận ESP32 mới bằng `accept4(..., SOCK_CLOEXEC)`, bật non-blocking & TCP Keepalive. Nếu đầy 8 slot nhưng có slot cũ cùng IP → đóng slot cũ nhất của IP đó để ESP32 kết nối lại mượt mà!
29. `accept_ctrl_client(listen_fd)` ([L761-L798](./tcp/server_tcp.c#L761-L798)): Chấp nhận kết nối vào `ctrl.sock`, đọc **`SO_PEERCRED`** từ kernel Linux: chỉ cho phép `root (uid=0)`, cùng `uid`, hoặc cùng `gid` (`ce224`); tiến trình lạ bị đóng ngay lập tức:
    ```c
    /* Kernel Linux tự điền pid/uid/gid thật của tiến trình vừa connect() — không thể giả mạo */
    struct ucred cred;
    socklen_t    clen = (socklen_t)sizeof(cred);
    if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &clen) != 0) {
        close(cfd); return;                                   // Không xác thực được -> đóng ngay
    }
    if (cred.uid != 0 && cred.uid != geteuid() && cred.gid != getegid()) {
        close(cfd); return;                                   // Khác root và khác user/group ce224 -> từ chối
    }
    ```
30. `push_json_to_all_esp32(json_line)` ([L800-L815](./tcp/server_tcp.c#L800-L815)): Đẩy lệnh JSON tức thì xuống toàn bộ slot ESP32 đang mở; nếu `send()` báo lỗi đứt mạng thì đóng luôn slot đó.

**Nhóm 5 — Nghiệp Vụ, Tách Khung Stream & Vòng Lặp `poll()` ([L820-L1588](./tcp/server_tcp.c#L820-L1588))**
31. `handle_udp_discovery(udp_fd)` ([L820-L846](./tcp/server_tcp.c#L820-L846)): Đọc gói UDP trên cổng 5000; nếu đúng `"HELLO_RX"` thì trả `"HELLO_ACK"` về đúng địa chỉ nguồn ESP32.
32. `handle_esp_json_frame(cli, json)` ([L848-L1040](./tcp/server_tcp.c#L848-L1040)): **Hàm nghiệp vụ trung tâm cho dữ liệu ESP32**:
    1. Parse JSON bằng `jsmn_parse()` (hỗ trợ cả JSON phẳng và lồng `"sensors": {...}`, cùng nhiều tên trường đồng nghĩa `temperature`/`temp`, `soil_humidity`/`soil_moisture`/`soil`).
    2. Kiểm tra chữ ký HMAC-SHA256 theo `g_auth_mode` (`compat` hoặc `strict`).
    3. Gọi `ce224_validate_sensor()` kiểm định tính hợp lệ cảm biến.
    4. Xử lý chế độ: nếu `AUTO` thì cập nhật `g_state.motor_state` theo trạng thái bơm thực tế ESP32 báo về; nếu `MANUAL` thì giữ nguyên lệnh tay người dùng đã chọn.
    5. Cập nhật `g_state` → gọi `shm_publish_state()`, `publish_live_state_tmpfs()`, `notify_hmi_dgram("SENSOR_UPD")`.
    6. Nếu cảm biến hợp lệ (`diag.valid`) → đóng gói JSON `action="sensor_live"` đẩy bất đồng bộ sang `send_db_event_async()`.
    7. Trả JSON phản hồi về cho ESP32 kèm `max_pump_sec=60`, `heartbeat_timeout_sec=15`, `interval=2`.
33. `handle_ctrl_json_frame(cli, json)` ([L1047-L1176](./tcp/server_tcp.c#L1047-L1176)): **Hàm nghiệp vụ trung tâm cho kênh điều khiển `ctrl.sock`**:
    - `SET_MODE`: đổi `g_state.auto_mode` → cập nhật SHM + tmpfs + đánh thức HMI → `push_json_to_all_esp32()` ngay lập tức → trả ACK JSON cho LCD/Web → gửi `mode_event` async sang DB.
    - `SET_MOTOR`: đổi `g_state.motor_state` (mặc định ép `auto_mode=0` khi điều khiển tay) → cập nhật SHM + tmpfs + đánh thức HMI → `push_json_to_all_esp32()` → trả ACK JSON → gửi `pump_event` async sang DB để ghi `watering_log`.
    - `GET_STATE`: trả toàn bộ thông số hiện tại trong `g_state`.
    - `PING`: trả `{"status":"ok","msg":"PONG"}\n`.
34. `extract_next_frame_buf(rx_buf, rx_len, out, out_cap)` ([L1181-L1250](./tcp/server_tcp.c#L1181-L1250)): **Bộ tách khung TCP (Stream Framing)** — vì TCP là luồng byte (2 gói JSON có thể dính liền `{...}{...}` hoặc 1 gói bị xé làm đôi), hàm đếm độ sâu ngoặc `{`/`}` (có bỏ qua ngoặc nằm trong chuỗi `"..."`) để cắt đúng từng đối tượng JSON hoàn chỉnh, rồi dùng `memmove()` dịch phần dư lên đầu buffer!
    ```c
    /* Ý tưởng lõi của extract_next_frame_buf(): tách đúng 1 JSON object ra khỏi luồng TCP */
    if (ch == '"')      { in_str = true; }   // Bỏ qua mọi dấu { } nằm bên trong chuỗi văn bản
    else if (ch == '{') { depth++; }         // Gặp ngoặc mở (kể cả lồng "sensors":{...}) -> tăng độ sâu
    else if (ch == '}') {
        depth--;
        if (depth == 0) {                    // Về 0 => đã khớp đủ 1 gói JSON trọn vẹn từ start_obj..i
            memcpy(out, rx_buf + start_obj, flen);      // Copy gói hoàn chỉnh ra mảng out[]
            out[flen] = '\0';
            memmove(rx_buf, rx_buf + i + 1U, rem);      // Dồn các byte dư của gói sau về đầu rx_buf
            *rx_len = rem;
            return true;
        }
    }
    ```
35. `process_esp_read(cli)` ([L1252-L1290](./tcp/server_tcp.c#L1252-L1290)) & `process_ctrl_read(cli)` ([L1292-L1327](./tcp/server_tcp.c#L1292-L1327)): `recv()` nối thêm byte vào `rx_buf`, cập nhật `last_rx_ms`, rồi chạy vòng lặp giới hạn tối đa `MAX_FRAMES_PER_TICK = 8` lần gọi `extract_next_frame_buf()` → `handle_*_json_frame()`.
36. `sweep_idle_and_stale(now_ms)` ([L1329-L1367](./tcp/server_tcp.c#L1329-L1367)): Chạy mỗi 1 giây:
    - Đóng socket ESP32 im lặng `>= 30s` (chống tấn công Slowloris chiếm hết 8 slot).
    - Đóng socket `ctrl.sock` im lặng `>= 5s`.
    - Nếu đã từng nhận gói từ ESP32 nhưng quá `15s` (`CLOCK_MONOTONIC`) không có gói mới → đánh dấu `CE224_FAULT_ESP_OFFLINE`, `FACE_FAULT`, `"MAT KET NOI ESP32"` rồi xuất lên SHM, `live_state.json` và đánh thức LCD cảnh báo đỏ!
37. `print_usage()` ([L1372-L1379](./tcp/server_tcp.c#L1372-L1379)) & `main()` ([L1381-L1588](./tcp/server_tcp.c#L1381-L1588)):
    - Đọc cấu hình `--auth-mode` / `--psk-file` → đăng ký `SIGINT`/`SIGTERM` và bỏ qua `SIGPIPE` (`SIG_IGN` để ghi vào socket đã đứt không làm sập tiến trình) → `umask(0027)` → `load_psk()` → `init_shm_single_writer()` → xuất trạng thái ban đầu `"CHO KET NOI ESP32"` → mở `g_dgram_fd` + 4 listener (`fd_udp`, `fd_tcp_5007`, `fd_tcp_8080`, `fd_ctrl_unix`) → báo `READY=1` → chạy vòng lặp `poll(fds, nfds, 1000)` đơn luồng → thoát sạch & dọn dẹp tài nguyên khi dừng.

---

## 3. Giải Phẫu Database SQLite: Thực Thể Hay Thư Mục? Nằm Ở Đâu? Đọc/Ghi Thế Nào?

### 3.1. SQLite là một thực thể (file) hay một thư mục hay một server?

- **KHÔNG phải thư mục**, và **KHÔNG có tiến trình database server riêng** như MySQL/PostgreSQL.
- SQLite là một **thư viện nhúng (in-process library)** chạy trực tiếp bên trong tiến trình mở file. Dữ liệu được lưu trữ trong **1 file nhị phân duy nhất** trên đĩa, tổ chức bên trong thành các **trang cố định (page size = 4096 byte)** theo cấu trúc cây **B-Tree** (16 byte đầu file là chữ ký `"SQLite format 3\0"`).
- Tuy nhiên, vì dự án bật chế độ **`PRAGMA journal_mode=WAL;` (Write-Ahead Logging)**, khi hệ thống đang chạy, bạn sẽ thấy **tối đa 3 file** cùng nằm chung trong thư mục lưu trữ:

| Đường dẫn đầy đủ trên Orange Pi | Bản chất & Định dạng | Vai trò khi hệ thống chạy |
| :--- | :--- | :--- |
| **`/var/lib/ce224/sensor_data.db`** | **File cơ sở dữ liệu chính** (Nhị phân SQLite3 B-Tree) | Chứa cấu trúc 2 bảng (`sensor_readings`, `watering_log`), 2 index (`idx_timestamp`, `idx_watering_start`) và toàn bộ dữ liệu đã checkpoint. **Bền vững trên thẻ nhớ/eMMC** (còn nguyên sau reboot). |
| **`/var/lib/ce224/sensor_data.db-wal`** | **File nhật ký ghi trước** (Write-Ahead Log nhị phân) | Mọi lệnh `INSERT`/`UPDATE`/`DELETE` từ `Database_manager.py` được ghi nối tiếp vào đây trước (nhanh, cho phép Web đọc song song không bị khóa). Mỗi 24 giờ (`run_maintenance()`), lệnh `PRAGMA wal_checkpoint(TRUNCATE)` gộp dữ liệu từ `-wal` vào `.db` chính rồi cắt gọn file `-wal` về 0 byte. |
| **`/var/lib/ce224/sensor_data.db-shm`** | **File chỉ mục bộ nhớ chia sẻ** (WAL-index, ánh xạ `mmap`) | File tạm giúp nhân Linux chia sẻ bảng chỉ mục WAL trong RAM giữa tiến trình ghi (`ce224-db`) và tiến trình đọc (`ce224-web`). Tự động xóa khi không còn tiến trình nào mở DB. |

> **Chi tiết hay khi review `systemd/ce224-web.service`**: Tại sao `ce224-web` là dịch vụ **chỉ đọc SQLite** nhưng trong [`systemd/ce224-web.service`](./systemd/ce224-web.service#L24-L35) vẫn ghi `ReadWritePaths=/var/lib/ce224`? Vì khi SQLite ở chế độ WAL, ngay cả tiến trình chỉ đọc cũng cần quyền tạo/ánh xạ file **`sensor_data.db-shm`** trong thư mục đó; còn việc cấm ghi vào bảng dữ liệu được khóa chặt ở tầng ứng dụng bằng 5 lớp bảo vệ trong [`web_flask/db_repo.py`](./web_flask/db_repo.py).

### 3.2. Lúc chạy SQLite nằm ở đâu? Thư mục nào là Flash, thư mục nào là RAM?

| Thư mục / Đường dẫn | Nơi lưu vật lý | Quyền & Chủ sở hữu | Ai tạo? | Dữ liệu chứa bên trong |
| :--- | :--- | :--- | :--- | :--- |
| **`/var/lib/ce224/`** | **Thẻ nhớ / eMMC (Flash)** — còn sau reboot | `0750`, `ce224:ce224` | [`deploy/ce224-tmpfiles.conf`](./deploy/ce224-tmpfiles.conf#L4) & `StateDirectory=ce224` | `sensor_data.db`, `sensor_data.db-wal`, `sensor_data.db-shm` |
| **`/run/ce224/`** | **RAM `tmpfs`** — mất khi reboot, **0 hao mòn Flash** | `0750`, `ce224:ce224` | [`deploy/ce224-tmpfiles.conf`](./deploy/ce224-tmpfiles.conf#L3) & `RuntimeDirectory=ce224` | `live_state.json`, `chart.bin`, `ctrl.sock`, `db.sock`, `hmi.sock` |
| **`/dev/shm/`** | **RAM `tmpfs`** — mất khi reboot | File `0640`, `ce224:ce224` | `ce224_tcp_server` (`shm_open`) | `/dev/shm/ce224_shm` (128 B Atomic Seqlock) |
| **`/etc/ce224/`** | **Flash** (chỉ đọc bởi service) | `0750`, `root:ce224` | [`deploy/install_board.sh`](./deploy/install_board.sh#L50-L65) | `psk.key` (khóa HMAC), `ce224.env` (`CE224_AUTH_MODE`) |
| **`/opt/ce224/`** | **Flash** (chỉ đọc bởi service) | `root:ce224` | [`deploy/install_board.sh`](./deploy/install_board.sh#L35-L36) | Toàn bộ mã nguồn và file thực thi đã biên dịch |

### 3.3. Đường dẫn và cơ chế Đọc / Ghi / Truy Vấn dữ liệu SQLite

1. **Đường GHI duy nhất (Single-Writer)**:
   - Đường dẫn file: `/var/lib/ce224/sensor_data.db` (truyền vào [`Database_manager.py`](./Database_manager.py#L782) qua `--db`).
   - Kết nối mở **1 lần duy nhất và giữ suốt vòng đời tiến trình** tại [`Database_manager.py:206`](./Database_manager.py#L206):
     `sqlite3.connect(db_path, check_same_thread=False)` kèm 4 `PRAGMA` (`journal_mode=WAL`, `synchronous=NORMAL`, `busy_timeout=5000`, `auto_vacuum=INCREMENTAL`).
   - Tiến trình `ce224_tcp_server` muốn ghi dữ liệu **KHÔNG mở file `.db`**, mà gửi JSON qua **`/run/ce224/db.sock`** → `Database_manager.py` ghi vào 2 bảng:
     - `sensor_readings`: tối đa **1 lần / 5 phút** (`--db-interval 300`, ~288 lượt/ngày), và chỉ ghi khi năm đồng hồ `>= 2026`.
     - `watering_log`: chỉ ghi khi máy bơm thực sự chuyển cạnh `OFF→ON` (`INSERT`) hoặc `ON→OFF` (`UPDATE end_time`).
2. **Đường ĐỌC / TRUY VẤN (3 kênh)**:
   - **Kênh 1 — Web Flask (`web_flask/db_repo.py`)**: Mở trực tiếp file `/var/lib/ce224/sensor_data.db` bằng URI chỉ đọc **`file:///var/lib/ce224/sensor_data.db?mode=ro`** tại [`db_repo.py:57-69`](./web_flask/db_repo.py#L57-L69) (mở theo từng HTTP request và đóng ngay trong `finally:`), phục vụ biểu đồ, phân trang, xuất CSV và SQL Explorer 5 lớp bảo vệ.
   - **Kênh 2 — Màn hình LCD (`ce224_hmi`)**: Gửi lệnh `CHART_REQ` qua `/run/ce224/db.sock` → `Database_manager.py` truy vấn SQLite → đóng gói 600 B + CRC32 ra `/run/ce224/chart.bin` → báo `CHART_READY` qua `/run/ce224/hmi.sock` → LCD đọc `chart.bin`.
   - **Kênh 3 — Truy vấn thủ công qua SSH trên Orange Pi**:
     ```bash
     sqlite3 -readonly /var/lib/ce224/sensor_data.db \
       "SELECT id, timestamp, temperature, air_humidity, soil_humidity FROM sensor_readings ORDER BY id DESC LIMIT 10;"
     ```

---

## 4. Kiểm Kê TOÀN BỘ Socket Trong Hệ Thống (Keep-Alive vs Tạm Thời, Config C & Python, Liên Kết Input → Output)

Khi cả 4 service cùng chạy, toàn bộ dự án tạo ra đúng **8 nhóm socket** (bao gồm cả socket mạng `AF_INET` lẫn socket nội bộ `AF_UNIX`, cả loại giữ mở lâu dài lẫn loại tạo tạm rồi đóng ngay).

> **Lưu ý thú vị về Cổng `5000`**: Cổng `5000` được dùng đồng thời cho **UDP:5000** trong `ce224_tcp_server` (Discovery ESP32) và **TCP:5000** trong `ce224-web` (HTTP Web HMI). Trong nhân Linux, không gian cổng UDP và TCP tách biệt nhau hoàn toàn nên hai socket này chạy song song không hề xung đột.

### 4.1. Bảng Kiểm Kê Đầy Đủ 8 Nhóm Socket

| Mã | Địa chỉ / Đường dẫn / Cổng | Family & Type | Bên GIỮ MỞ (Persistent / Keep-Alive) | Bên TẠO TẠM RỒI ĐÓNG NGAY (Ephemeral) | Cấu hình chi tiết (C & Python) | Tác dụng |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **S1** | **`0.0.0.0:5000`** (UDP) | `AF_INET`<br>`SOCK_DGRAM \| SOCK_CLOEXEC` | **`ce224_tcp_server`** (`fd_udp` tạo ở [`server_tcp.c:1449`](./tcp/server_tcp.c#L1449), giữ suốt vòng đời, đóng ở [`L1572`](./tcp/server_tcp.c#L1572)) | *(ESP32 bên ngoài gửi broadcast `HELLO_RX`)* | **C** ([`L567-L593`](./tcp/server_tcp.c#L567-L593)): `SO_REUSEADDR=1`, `SO_BROADCAST=1`, `O_NONBLOCK`, `bind(INADDR_ANY:5000)`, chờ bởi `poll()`. | Tự động dò tìm IP Orange Pi trong mạng LAN (ESP32 gửi `HELLO_RX` → nhận `HELLO_ACK`). |
| **S2** | **`0.0.0.0:5007`** (chính)<br>**`0.0.0.0:8080`** (legacy) | `AF_INET`<br>`SOCK_STREAM \| SOCK_CLOEXEC` | **`ce224_tcp_server`** (`fd_tcp_5007`, `fd_tcp_8080` tạo ở [`L1450-L1451`](./tcp/server_tcp.c#L1450-L1451), giữ suốt vòng đời, đóng ở [`L1573-L1574`](./tcp/server_tcp.c#L1573-L1574)) | — *(Listener luôn mở)* | **C** ([`L595-L628`](./tcp/server_tcp.c#L595-L628)): `SO_REUSEADDR=1`, `SO_REUSEPORT=1`, `listen(fd, 8)`, `O_NONBLOCK`. | Chờ ESP32 kết nối TCP vào Orange Pi. |
| **S3** | **Kết nối TCP ESP32**<br>(`g_esp_clients[0..7]`) | `AF_INET`<br>`SOCK_STREAM` (từ `accept4(..., SOCK_CLOEXEC)`) | **`ce224_tcp_server` GIỮ MỞ (Keep-Alive)** để đẩy lệnh điều khiển xuống ESP32 tức thì. Chỉ đóng khi ESP32 ngắt (`recv==0`), lỗi `send()`, bị IP cũ thay thế, hoặc **im lặng > 30s** ([`L1333-L1342`](./tcp/server_tcp.c#L1333-L1342)). | Không tạo tạm — kết nối giữ sống liên tục. | **C** ([`L548-L565`](./tcp/server_tcp.c#L548-L565), [`L706-L759`](./tcp/server_tcp.c#L706-L759)): `O_NONBLOCK`, `SO_KEEPALIVE=1`, `TCP_KEEPIDLE=10s`, `TCP_KEEPINTVL=5s`, `TCP_KEEPCNT=3`, idle timeout `30s`, `MSG_NOSIGNAL`. | Nhận telemetry JSON mỗi 2s từ ESP32 & đẩy lệnh `SET_MODE`/`SET_MOTOR` tức thì xuống ESP32. |
| **S4** | **`/run/ce224/ctrl.sock`** | `AF_UNIX`<br>`SOCK_STREAM` | • **Listener (`fd_ctrl_unix`)**: `ce224_tcp_server` giữ mở suốt vòng đời ([`L1452`](./tcp/server_tcp.c#L1452) → đóng & `unlink` ở [`L1575-L1576`](./tcp/server_tcp.c#L1575-L1576)).<br>• **Slot chấp nhận (`g_ctrl_clients[0..7]`)**: đóng ngay khi client đóng (`recv==0` ở [`L1306`](./tcp/server_tcp.c#L1306)) hoặc **im lặng > 5s** ([`L1344-L1349`](./tcp/server_tcp.c#L1344-L1349)). | • **Client C (`ce224_hmi`)**: `unix_stream_rpc()` ([`ipc_client.c:227-278`](./hmi_lvgl/src/ipc_client.c#L227-L278)) **tạo → connect → send → recv ACK → close ngay**.<br>• **Client Python (`ce224-web`)**: `_unix_stream_rpc()` ([`ipc_bridge.py:169-200`](./web_flask/ipc_bridge.py#L169-L200)) dùng `with socket.socket(...)` **tạo → sendall → recv → close ngay**. | • **Server C** ([`L630-L662`](./tcp/server_tcp.c#L630-L662), [`L761-L798`](./tcp/server_tcp.c#L761-L798)): `SOCK_CLOEXEC`, `chmod 0660`, `listen(8)`, `O_NONBLOCK`, **`SO_PEERCRED`** (`uid==0 \|\| uid==my_uid \|\| gid==my_gid`).<br>• **Client C**: `SOCK_CLOEXEC`, `SO_SNDTIMEO=50ms`, `SO_RCVTIMEO=50ms`, `MSG_NOSIGNAL`.<br>• **Client Python**: `timeout=1.5s` (hoặc `0.8s` cho PING). | Đường điều khiển an toàn trực tiếp (`SET_MODE`, `SET_MOTOR`, `GET_STATE`, `PING`), nhận ACK < 1–50 ms không phụ thuộc SQLite. |
| **S5** | **`/run/ce224/db.sock`** | `AF_UNIX`<br>`SOCK_STREAM` | • **Listener (`self.server_sock`)**: `Database_manager.py` giữ mở suốt vòng đời ([`L650-L657`](./Database_manager.py#L650-L657) → đóng & `unlink` ở [`L755-L771`](./Database_manager.py#L755-L771)).<br>• **Accepted client**: đăng ký trong `selectors`, đóng ngay khi client ngắt (`not chunk` ở [`L691-L700`](./Database_manager.py#L691-L700)) hoặc buffer `> 16 KB`. | • **Client C (`ce224_tcp_server`)**: `send_db_event_async()` ([`server_tcp.c:377-405`](./tcp/server_tcp.c#L377-L405)) **tạo → connect → send → close ngay** (không đợi recv).<br>• **Client C (`ce224_hmi`)**: `unix_stream_rpc()` ([`ipc_client.c:227-278`](./hmi_lvgl/src/ipc_client.c#L227-L278)) **tạo → send `CHART_REQ` → recv → close ngay**.<br>• **Client Python (`ce224-web`)**: `_unix_stream_rpc()` ([`ipc_bridge.py:169-200`](./web_flask/ipc_bridge.py#L169-L200)) **tạo → send → recv → close ngay**. | • **Server Python** ([`L650-L670`](./Database_manager.py#L650-L670)): `chmod 0660`, `listen(16)`, `setblocking(False)`, `selectors.DefaultSelector` (`epoll`), **`SO_PEERCRED`** ([`L170-L179`](./Database_manager.py#L170-L179)).<br>• **Client C TCP**: `SOCK_CLOEXEC`, `SO_SNDTIMEO=25ms`, `SO_RCVTIMEO=25ms`.<br>• **Client C HMI**: `SO_SNDTIMEO=50ms`, `SO_RCVTIMEO=50ms`.<br>• **Client Python Web**: `timeout=2.0s`. | Ghi lịch sử cảm biến/bơm (`sensor_live`, `pump_event`, `mode_event`) và yêu cầu xuất biểu đồ LCD (`CHART_REQ`). |
| **S6** | **`/run/ce224/hmi.sock`** | `AF_UNIX`<br>`SOCK_DGRAM` | • **Receiver (`g_sock_fd`)**: `ce224_hmi` bind và **giữ mở suốt vòng đời** ([`ipc_client.c:114-135`](./hmi_lvgl/src/ipc_client.c#L114-L135) → đóng & `unlink` ở [`L145-L149`](./hmi_lvgl/src/ipc_client.c#L145-L149)).<br>• **Sender C (`ce224_tcp_server`)**: `g_dgram_fd` tạo 1 lần ở [`server_tcp.c:1444-1447`](./tcp/server_tcp.c#L1444-L1447) và **giữ mở tái sử dụng suốt vòng đời** (đóng ở [`L1577-L1579`](./tcp/server_tcp.c#L1577-L1579)).<br>• **Sender Python (`ce224-db`)**: `self.notify_sock` tạo 1 lần ở [`Database_manager.py:647-648`](./Database_manager.py#L647-L648) và **giữ mở suốt vòng đời** (đóng ở [`L761-L766`](./Database_manager.py#L761-L766)). | • **Sender Python (`ce224-web`)**: `send_hmi_button()` ([`ipc_bridge.py:215-229`](./web_flask/ipc_bridge.py#L215-L229)) dùng `with socket.socket(...)` **tạo → sendto → close ngay** mỗi lần bấm phím ảo. | • **Receiver C**: `SOCK_CLOEXEC`, `bind("/run/ce224/hmi.sock")`, `chmod 0660`, `O_NONBLOCK`.<br>• **Sender TCP C**: `SOCK_CLOEXEC`, `O_NONBLOCK`, `sendto(..., MSG_DONTWAIT \| MSG_NOSIGNAL)`.<br>• **Sender DB Python**: `setblocking(False)`.<br>• **Sender Web Python**: `settimeout(0.5)`. | Đánh thức LCD ngay (`SENSOR_UPD`, `CHART_READY`, `CHART_ERR`) và bấm 4 phím ảo từ Web (`BTN UP/DOWN/OK/ESC`). |
| **S7** | **`0.0.0.0:5000`** (HTTP TCP — Waitress) | `AF_INET`<br>`SOCK_STREAM` | • **Listener HTTP `:5000`**: `ce224-web` ([`run_server.py:59-67`](./web_flask/run_server.py#L59-L67)) **giữ mở suốt vòng đời** đến khi `server.close()` ([`L78`](./web_flask/run_server.py#L78)).<br>• **Kênh trình duyệt HTTP/1.1 Keep-Alive**: Waitress giữ kênh tối đa `channel_timeout=30s`. | Trình duyệt đóng hoặc hết `channel_timeout=30s` sẽ đóng kết nối. | **Python Waitress** ([`run_server.py:59-67`](./web_flask/run_server.py#L59-L67)): `host="0.0.0.0"`, `port=5000`, `threads=4` (`2..16`), `channel_timeout=30s`, `cleanup_interval=10s`, `ident="CE224-WebHMI"`, Flask `MAX_CONTENT_LENGTH=64KB`. | Phục vụ trang Web HMI và 13 API REST JSON. |
| **S8** | **`$NOTIFY_SOCKET`**<br>(VD `/run/systemd/notify`) | `AF_UNIX`<br>`SOCK_DGRAM` | **Receiver**: tiến trình `systemd` (PID 1) luôn mở sẵn. | **Cả 4 service đều TẠO TẠM RỒI ĐÓNG NGAY** mỗi lần báo `READY=1`, `WATCHDOG=1` (10s/lần), `STOPPING=1`:<br>• [`server_tcp.c:152-183`](./tcp/server_tcp.c#L152-L183)<br>• [`main.c:70-103`](./hmi_lvgl/src/main.c#L70-L103)<br>• [`Database_manager.py:73-84`](./Database_manager.py#L73-L84)<br>• [`run_server.py:20-31`](./web_flask/run_server.py#L20-L31) | **C**: `SOCK_CLOEXEC`, `MSG_NOSIGNAL`, xử lý abstract socket `@→\0`.<br>**Python**: `with socket.socket(AF_UNIX, SOCK_DGRAM)`, xử lý `@→\0`. | Báo trạng thái khởi động xong và giữ sống Watchdog (`WatchdogSec=30`) cho `systemd`. |

### 4.2. Chi Tiết Chuỗi Hàm Liên Kết Qua Từng Socket (Output Của Hàm A → Input Của Hàm B)

1. **Qua S1 (UDP:5000)**:
   - `ESP32` gửi `"HELLO_RX"` → `server_tcp.c:poll()` ([L1529](./tcp/server_tcp.c#L1529)) → `handle_udp_discovery()` ([L820-L846](./tcp/server_tcp.c#L820-L846)) xuất `"HELLO_ACK"` về lại ESP32.
2. **Qua S2 & S3 (TCP:5007/8080)**:
   - **Chiều lên (Telemetry)**: `ESP32` gửi JSON → `accept_esp_client()` ([`server_tcp.c:706`](./tcp/server_tcp.c#L706)) cấp slot → `process_esp_read()` ([L1252](./tcp/server_tcp.c#L1252)) gọi `extract_next_frame_buf()` ([L1181](./tcp/server_tcp.c#L1181)) tách từng JSON hoàn chỉnh → chuyển vào `handle_esp_json_frame()` ([L848](./tcp/server_tcp.c#L848)) → gọi `ce224_verify_sensor_hmac()` ([`ce224_hmac.c:256`](./tcp/ce224_hmac.c#L256)) & `ce224_validate_sensor()` ([`sensor_diag.c:31`](./tcp/sensor_diag.c#L31)) → xuất cùng lúc ra:
     - `shm_publish_state()` ([L257](./tcp/server_tcp.c#L257)) → Input của `ipc_read_shm_snapshot()` ([`ipc_client.c:152`](./hmi_lvgl/src/ipc_client.c#L152))
     - `publish_live_state_tmpfs()` ([L312](./tcp/server_tcp.c#L312)) → Input của `read_live_state()` ([`ipc_bridge.py:76`](./web_flask/ipc_bridge.py#L76))
     - `notify_hmi_dgram("SENSOR_UPD")` ([L357](./tcp/server_tcp.c#L357)) → Input của `ipc_poll_events()` ([`ipc_client.c:342`](./hmi_lvgl/src/ipc_client.c#L342))
     - `send_db_event_async()` ([L377](./tcp/server_tcp.c#L377)) → Input của `_read_client()` ([`Database_manager.py:684`](./Database_manager.py#L684))
     - `send(cli->fd, resp_buf)` ([L1033](./tcp/server_tcp.c#L1033)) → phản hồi về ESP32.
   - **Chiều xuống (Đẩy lệnh tức thì)**: `handle_ctrl_json_frame()` ([`server_tcp.c:1047`](./tcp/server_tcp.c#L1047)) tạo `push_buf` → truyền vào `push_json_to_all_esp32()` ([L800](./tcp/server_tcp.c#L800)) → đẩy thẳng xuống `g_esp_clients[i].fd`.
3. **Qua S4 (`/run/ce224/ctrl.sock`)**:
   - **Nguồn LCD**: `ui_screens_handle_button()` ([`ui_screens.c:1096,1109,1117`](./hmi_lvgl/ui/ui_screens.c#L1096-L1117)) → `ipc_send_mode_cmd()` / `ipc_send_motor_cmd()` ([`ipc_client.c:308,325`](./hmi_lvgl/src/ipc_client.c#L308-L340)) → `unix_stream_rpc()` ([L227](./hmi_lvgl/src/ipc_client.c#L227)).
   - **Nguồn Web**: `api_control_mode()` / `api_control_motor()` / `api_emergency_stop()` / `api_health()` ([`app.py:189,214,268,316`](./web_flask/app.py#L189-L338)) → `send_ctrl_cmd()` / `ping_ctrl()` ([`ipc_bridge.py:203,210`](./web_flask/ipc_bridge.py#L203-L212)) → `_unix_stream_rpc()` ([L169](./web_flask/ipc_bridge.py#L169)).
   - **Đích nhận**: `accept_ctrl_client()` ([`server_tcp.c:761`](./tcp/server_tcp.c#L761)) → `process_ctrl_read()` ([L1292](./tcp/server_tcp.c#L1292)) → `handle_ctrl_json_frame()` ([L1047](./tcp/server_tcp.c#L1047)) → trả chuỗi `ack_buf` quay ngược về `recv()` của bên gọi!
4. **Qua S5 (`/run/ce224/db.sock`)**:
   - **Nguồn TCP**: `handle_esp_json_frame()` ([L1018](./tcp/server_tcp.c#L1018)) & `handle_ctrl_json_frame()` ([L1104,1150](./tcp/server_tcp.c#L1104-L1150)) → `send_db_event_async()` ([L377](./tcp/server_tcp.c#L377)).
   - **Nguồn LCD**: `ui_screens_handle_button()` ([`ui_screens.c:1041,1069`](./hmi_lvgl/ui/ui_screens.c#L1041-L1069)) → `ipc_request_chart_time()` / `ipc_request_chart_days()` ([`ipc_client.c:289,298`](./hmi_lvgl/src/ipc_client.c#L289-L306)) → `unix_stream_rpc()`.
   - **Nguồn Web**: `api_hmi_chart_sync()` ([`app.py:362`](./web_flask/app.py#L362)) → `send_db_chart_sync()` ([`ipc_bridge.py:232`](./web_flask/ipc_bridge.py#L232)) → `_unix_stream_rpc()`.
   - **Đích nhận**: `DatabaseManager._accept_client()` ([L659](./Database_manager.py#L659)) → `_read_client()` ([L684](./Database_manager.py#L684)) → `process_message()` ([L539](./Database_manager.py#L539)) → rẽ nhánh sang `handle_sensor_live()` ([L352](./Database_manager.py#L352)), `record_pump_transition()` ([L319](./Database_manager.py#L319)), hoặc `handle_chart_req()` ([L422](./Database_manager.py#L422)).
5. **Qua S6 (`/run/ce224/hmi.sock`)**:
   - **3 Nguồn gửi**: `notify_hmi_dgram()` ([`server_tcp.c:357`](./tcp/server_tcp.c#L357)), `DatabaseManager.notify_hmi()` ([`Database_manager.py:311`](./Database_manager.py#L311)), `send_hmi_button()` ([`ipc_bridge.py:215`](./web_flask/ipc_bridge.py#L215)).
   - **Đích nhận**: `main.c` ([L334-L339](./hmi_lvgl/src/main.c#L334-L339)) gọi `ipc_poll_events(&iev)` ([`ipc_client.c:342`](./hmi_lvgl/src/ipc_client.c#L342)) → trả `iev` làm input cho `ui_screens_handle_ipc(&iev)` ([`ui_screens.c:1135`](./hmi_lvgl/ui/ui_screens.c#L1135)) → nếu là `IPC_EV_BTN_INJECT` thì gọi tiếp `ui_screens_handle_button()` ([L1175](./hmi_lvgl/ui/ui_screens.c#L1175))!
6. **Qua S7 (HTTP TCP:5000)**:
   - `static/js/app.js` → `static/js/api.js:requestJson()` ([L5](./web_flask/static/js/api.js#L5)) → Waitress (`run_server.py:59`) → các route `@app.get/post` trong `app.py` → gọi `ipc_bridge.py` hoặc `db_repo.py` → trả JSON về `app.js` vẽ DOM/SVG (`chart.js`).

---

## 5. Phân Cấp Hàm Toàn Project (Cấp 1 → Cấp 2 → Cấp 3 → Cấp 4)

Quy ước phân cấp để người mới đọc code lần từ **dưới lên trên** (hiểu hàm nguyên tử trước rồi mới hiểu hàm ghép):
- **Cấp 1 (Leaf / Hàm nguyên tử)**: Tự làm xong việc (chỉ gọi hàm thư viện chuẩn C/Python/OS/LVGL), **KHÔNG gọi hàm nội bộ nào khác của dự án**.
- **Cấp 2**: Gọi 1 hoặc nhiều hàm **Cấp 1** để lấy giá trị trả về / ghép thao tác.
- **Cấp 3**: Gọi các hàm **Cấp 2** (có thể kèm Cấp 1) để hình thành khối xử lý hoàn chỉnh.
- **Cấp 4+ (Điều phối & Entry Point)**: Gọi các hàm **Cấp 3** (vòng lặp sự kiện, máy trạng thái, `main()`).

```mermaid
flowchart BT
    L1["Cap 1: Ham nguyen tu (Leaf)\nChi goi thu vien chuan / syscall OS / LVGL\nVD: monotonic_ms, rotr32, ce224_crc32, queue_push,\nspi_send_buf, _open_readonly, _unix_stream_rpc"]
    L2["Cap 2: Ham ket hop so cap\nGoi ham Cap 1 lay gia tri tra ve\nVD: ce224_validate_sensor, publish_live_state_tmpfs,\naccept_esp_client, send_cmd, try_attach_shm,\nhandle_sensor_live, get_charts, send_ctrl_cmd"]
    L3["Cap 3: Ham nghiep vu trung gian\nGoi ham Cap 2 (+ Cap 1)\nVD: jsmn_parse, jsmn_get_*, sweep_idle_and_stale,\nbtn_irq_thread_fn, set_window_raw, switch_state,\n_process_json, cac route Flask trong app.py"]
    L4["Cap 4+: Dieu phoi toan tien trinh / Entry Point\nVD: handle_esp_json_frame, handle_ctrl_json_frame,\nprocess_esp_read, ui_screens_handle_button,\nDatabaseManager.run(), create_app(), main()"]

    L1 --> L2 --> L3 --> L4
```

### 5.1. Tiến trình 1: `tcp/` (`ce224_tcp_server`)

| Cấp | File | Tên hàm (kèm dòng) | Gọi tới hàm nào ở cấp dưới? |
| :--- | :--- | :--- | :--- |
| **Cấp 1** | `sensor_diag.c` | `ce224_compute_face_state` ([L17](./tcp/sensor_diag.c#L17)) | *(Không gọi hàm nội bộ)* |
| **Cấp 1** | `ce224_hmac.c` | `rotr32` ([L35](./tcp/ce224_hmac.c#L35)), `sha256_init` ([L96](./tcp/ce224_hmac.c#L96)), `ce224_bytes_to_hex` ([L216](./tcp/ce224_hmac.c#L216)), `ascii_tolower` ([L235](./tcp/ce224_hmac.c#L235)) | *(Không gọi hàm nội bộ)* |
| **Cấp 1** | `jsmn.h` | `jsmn_init` ([L44](./tcp/jsmn.h#L44)), `jsmn_alloc_token` ([L51](./tcp/jsmn.h#L51)), `jsmn_fill_token` ([L66](./tcp/jsmn.h#L66)) | *(Không gọi hàm nội bộ)* |
| **Cấp 1** | `server_tcp.c` | `signal_handler` ([L116](./tcp/server_tcp.c#L116)), `monotonic_ms` ([L122](./tcp/server_tcp.c#L122)), `wall_epoch_ms` ([L131](./tcp/server_tcp.c#L131)), `format_iso_now` ([L140](./tcp/server_tcp.c#L140)), `systemd_notify` ([L152](./tcp/server_tcp.c#L152)), `ensure_runtime_dir` ([L185](./tcp/server_tcp.c#L185)), `load_psk` ([L193](./tcp/server_tcp.c#L193)), `init_shm_single_writer` ([L227](./tcp/server_tcp.c#L227)), `shm_publish_state` ([L257](./tcp/server_tcp.c#L257)), `json_escape_str` ([L284](./tcp/server_tcp.c#L284)), `notify_hmi_dgram` ([L357](./tcp/server_tcp.c#L357)), `send_db_event_async` ([L377](./tcp/server_tcp.c#L377)), `jsmn_tok_eq` ([L410](./tcp/server_tcp.c#L410)), `jsmn_tok_to_float` ([L438](./tcp/server_tcp.c#L438)), `jsmn_tok_to_i64` ([L465](./tcp/server_tcp.c#L465)), `jsmn_tok_to_str` ([L497](./tcp/server_tcp.c#L497)), `set_nonblocking` ([L540](./tcp/server_tcp.c#L540)), `enable_tcp_keepalive` ([L548](./tcp/server_tcp.c#L548)), `init_pools` ([L664](./tcp/server_tcp.c#L664)), `close_esp_client` ([L677](./tcp/server_tcp.c#L677)), `close_ctrl_client` ([L686](./tcp/server_tcp.c#L686)), `has_active_esp_client` ([L695](./tcp/server_tcp.c#L695)), `handle_udp_discovery` ([L820](./tcp/server_tcp.c#L820)), `extract_next_frame_buf` ([L1181](./tcp/server_tcp.c#L1181)), `print_usage` ([L1372](./tcp/server_tcp.c#L1372)) | *(Không gọi hàm nội bộ)* |
| **Cấp 2** | `sensor_diag.c` | `ce224_validate_sensor` ([L31](./tcp/sensor_diag.c#L31)) | `ce224_compute_face_state` |
| **Cấp 2** | `ce224_hmac.c` | `sha256_transform` ([L40](./tcp/ce224_hmac.c#L40)), `ce224_ct_hex_equal` ([L240](./tcp/ce224_hmac.c#L240)) | `rotr32`, `ascii_tolower` |
| **Cấp 2** | `jsmn.h` | `jsmn_parse_primitive` ([L75](./tcp/jsmn.h#L75)), `jsmn_parse_string` ([L117](./tcp/jsmn.h#L117)) | `jsmn_alloc_token`, `jsmn_fill_token` |
| **Cấp 2** | `server_tcp.c` | `publish_live_state_tmpfs` ([L312](./tcp/server_tcp.c#L312))<br>`jsmn_find_in_object` ([L420](./tcp/server_tcp.c#L420))<br>`create_udp_server` ([L567](./tcp/server_tcp.c#L567)), `create_tcp_listener` ([L595](./tcp/server_tcp.c#L595))<br>`create_unix_ctrl_listener` ([L630](./tcp/server_tcp.c#L630))<br>`accept_esp_client` ([L706](./tcp/server_tcp.c#L706))<br>`accept_ctrl_client` ([L761](./tcp/server_tcp.c#L761))<br>`push_json_to_all_esp32` ([L800](./tcp/server_tcp.c#L800)) | `json_escape_str`<br>`jsmn_tok_eq`<br>`set_nonblocking`<br>`ensure_runtime_dir`, `set_nonblocking`<br>`monotonic_ms`, `set_nonblocking`, `enable_tcp_keepalive`, `close_esp_client`<br>`set_nonblocking`, `monotonic_ms`<br>`close_esp_client` |
| **Cấp 3** | `ce224_hmac.c` | `sha256_update` ([L110](./tcp/ce224_hmac.c#L110)), `sha256_final` ([L124](./tcp/ce224_hmac.c#L124)) | `sha256_transform` (Cấp 2) |
| **Cấp 3** | `jsmn.h` | `jsmn_parse` ([L180](./tcp/jsmn.h#L180)) | `jsmn_parse_string`, `jsmn_parse_primitive` (Cấp 2), `jsmn_alloc_token` |
| **Cấp 3** | `server_tcp.c` | `jsmn_get_float` ([L516](./tcp/server_tcp.c#L516)), `jsmn_get_i64` ([L523](./tcp/server_tcp.c#L523)), `jsmn_get_str` ([L530](./tcp/server_tcp.c#L530))<br>`sweep_idle_and_stale` ([L1329](./tcp/server_tcp.c#L1329)) | `jsmn_find_in_object` (Cấp 2) + `jsmn_tok_to_*`<br>`publish_live_state_tmpfs` (Cấp 2), `close_*_client`, `shm_publish_state`, `notify_hmi_dgram` |
| **Cấp 4+** | `ce224_hmac.c` | `ce224_sha256` ([L162](./tcp/ce224_hmac.c#L162)) → `ce224_hmac_sha256` ([L172](./tcp/ce224_hmac.c#L172)) → `ce224_verify_sensor_hmac` ([L256](./tcp/ce224_hmac.c#L256)) | Chuỗi băm SHA256 → HMAC → kiểm chứng chữ ký hằng thời gian |
| **Cấp 4+** | `server_tcp.c` | `handle_esp_json_frame` ([L848](./tcp/server_tcp.c#L848)) → `process_esp_read` ([L1252](./tcp/server_tcp.c#L1252))<br>`handle_ctrl_json_frame` ([L1047](./tcp/server_tcp.c#L1047)) → `process_ctrl_read` ([L1292](./tcp/server_tcp.c#L1292))<br>**`main()`** ([L1381](./tcp/server_tcp.c#L1381)) | Gọi toàn bộ nhóm JSON/HMAC/Diag/Publish/Push/Accept/Process/Sweep trong vòng `poll()` |

### 5.2. Tiến trình 2: `Database_manager.py` (`ce224-db`)

| Cấp | Tên hàm / phương thức (kèm dòng) | Gọi tới hàm nào ở cấp dưới? |
| :--- | :--- | :--- |
| **Cấp 1** | `sd_notify` ([L73](./Database_manager.py#L73)), `compute_face_state` ([L87](./Database_manager.py#L87)), `_normalize_hms` ([L97](./Database_manager.py#L97)), `pack_chart_blob` ([L111](./Database_manager.py#L111)), `write_chart_blob_atomic` ([L151](./Database_manager.py#L151)), `check_peer_cred` ([L170](./Database_manager.py#L170)), `_init_schema` ([L240](./Database_manager.py#L240)), `_load_last_motor_state` ([L271](./Database_manager.py#L271)), `is_clock_valid` ([L302](./Database_manager.py#L302)), `notify_hmi` ([L311](./Database_manager.py#L311)), `record_pump_transition` ([L319](./Database_manager.py#L319)), `run_maintenance` ([L405](./Database_manager.py#L405)), `_setup_sockets` ([L640](./Database_manager.py#L640)), `_close_client` ([L672](./Database_manager.py#L672)), `_sig_handler` ([L775](./Database_manager.py#L775)) | *(Không gọi hàm nội bộ)* |
| **Cấp 2** | `_seed_if_empty` ([L279](./Database_manager.py#L279))<br>`handle_sensor_live` ([L352](./Database_manager.py#L352))<br>`handle_chart_req` ([L422](./Database_manager.py#L422))<br>`_accept_client` ([L659](./Database_manager.py#L659))<br>`close` ([L748](./Database_manager.py#L748)) | `compute_face_state`<br>`compute_face_state`, `record_pump_transition`, `is_clock_valid`<br>`_normalize_hms`, `pack_chart_blob`, `write_chart_blob_atomic`, `notify_hmi`<br>`check_peer_cred`<br>`sd_notify`, `_close_client` |
| **Cấp 3** | `DatabaseManager.__init__` ([L183](./Database_manager.py#L183))<br>`_process_json` ([L580](./Database_manager.py#L580)) | `_init_schema`, `_seed_if_empty` (Cấp 2), `_load_last_motor_state`<br>`handle_sensor_live`, `handle_chart_req` (Cấp 2), `record_pump_transition`, `run_maintenance` |
| **Cấp 4+** | `process_message` ([L539](./Database_manager.py#L539)) → `_read_client` ([L684](./Database_manager.py#L684)) → `run` ([L719](./Database_manager.py#L719)) → **`main()`** ([L780](./Database_manager.py#L780)) | Điều phối `selectors` event loop, bảo trì 24h và `WATCHDOG=1`. |

### 5.3. Tiến trình 3: `hmi_lvgl/` (`ce224_hmi`)

| Cấp | File | Tên hàm (kèm dòng) | Gọi tới hàm nào ở cấp dưới? |
| :--- | :--- | :--- | :--- |
| **Cấp 1** | `btn_irq.c` | `monotonic_ms` ([L58](./hmi_lvgl/src/btn_irq.c#L58)), `queue_push` ([L67](./hmi_lvgl/src/btn_irq.c#L67)), `find_offset_index` ([L79](./hmi_lvgl/src/btn_irq.c#L79)), `btn_irq_deinit` ([L334](./hmi_lvgl/src/btn_irq.c#L334)), `btn_irq_pop` ([L374](./hmi_lvgl/src/btn_irq.c#L374)), `btn_id_name` ([L398](./hmi_lvgl/src/btn_irq.c#L398)) | *(Không gọi hàm nội bộ)* |
| **Cấp 1** | `ili9341_dma.c` | `monotonic_us` ([L87](./hmi_lvgl/src/ili9341_dma.c#L87)), `read_kernel_spidev_bufsiz` ([L96](./hmi_lvgl/src/ili9341_dma.c#L96)), `gpio_req_out` ([L122](./hmi_lvgl/src/ili9341_dma.c#L122)), `gpio_set` ([L186](./hmi_lvgl/src/ili9341_dma.c#L186)), `gpio_release` ([L197](./hmi_lvgl/src/ili9341_dma.c#L197)), `spi_send_buf` ([L213](./hmi_lvgl/src/ili9341_dma.c#L213)), `ili9341_dma_get_stats` ([L558](./hmi_lvgl/src/ili9341_dma.c#L558)), `ili9341_dma_reset_stats` ([L565](./hmi_lvgl/src/ili9341_dma.c#L565)), `ili9341_dma_get_bufsiz` ([L572](./hmi_lvgl/src/ili9341_dma.c#L572)) | *(Không gọi hàm nội bộ)* |
| **Cấp 1** | `ce224_ipc.h`, `ipc_client.c` | `ce224_crc32` ([`ce224_ipc.h:165`](./hmi_lvgl/inc/ce224_ipc.h#L165)), `detach_shm` ([L39](./hmi_lvgl/src/ipc_client.c#L39)), `ensure_runtime_dir` ([L97](./hmi_lvgl/src/ipc_client.c#L97)), `unix_stream_rpc` ([L227](./hmi_lvgl/src/ipc_client.c#L227)), `ipc_poll_events` ([L342](./hmi_lvgl/src/ipc_client.c#L342)) | *(Không gọi hàm nội bộ)* |
| **Cấp 1** | `ui_screens.c`, `main.c` | `chart_short_name` ([L142](./hmi_lvgl/ui/ui_screens.c#L142)), `create_base_screen` ([L155](./hmi_lvgl/ui/ui_screens.c#L155)), `create_card` ([L166](./hmi_lvgl/ui/ui_screens.c#L166)), `create_label` ([L182](./hmi_lvgl/ui/ui_screens.c#L182)), `create_hline` ([L194](./hmi_lvgl/ui/ui_screens.c#L194)), `update_menu_highlight` ([L218](./hmi_lvgl/ui/ui_screens.c#L218)), `update_face_widget` ([L265](./hmi_lvgl/ui/ui_screens.c#L265)), `compute_esp_stale` ([L316](./hmi_lvgl/ui/ui_screens.c#L316)), `populate_chart_from_blob` ([L436](./hmi_lvgl/ui/ui_screens.c#L436)), `show_chart_error_msg` ([L522](./hmi_lvgl/ui/ui_screens.c#L522)), `ui_screens_get_state` ([L1251](./hmi_lvgl/ui/ui_screens.c#L1251)); `main.c`: `signal_handler`, `monotonic_ms`, `monotonic_us`, `systemd_notify`, `print_usage` | *(Không gọi hàm nội bộ)* |
| **Cấp 2** | `btn_irq.c` | `handle_evdev_readable` ([L90](./hmi_lvgl/src/btn_irq.c#L90)), `handle_gpio_readable` ([L128](./hmi_lvgl/src/btn_irq.c#L128)), `btn_irq_inject` ([L391](./hmi_lvgl/src/btn_irq.c#L391)) | `monotonic_ms`, `queue_push`, `find_offset_index` |
| **Cấp 2** | `ili9341_dma.c` | `send_cmd` ([L252](./hmi_lvgl/src/ili9341_dma.c#L252)), `send_reg_data` ([L262](./hmi_lvgl/src/ili9341_dma.c#L262)), `hw_reset` ([L297](./hmi_lvgl/src/ili9341_dma.c#L297)), `ili9341_dma_deinit` ([L460](./hmi_lvgl/src/ili9341_dma.c#L460)) | `gpio_set`, `spi_send_buf`, `gpio_release` |
| **Cấp 2** | `ipc_client.c` | `try_attach_shm` ([L52](./hmi_lvgl/src/ipc_client.c#L52)), `ipc_deinit` ([L142](./hmi_lvgl/src/ipc_client.c#L142)), `ipc_read_chart_blob` ([L191](./hmi_lvgl/src/ipc_client.c#L191)), `ipc_request_chart` ([L280](./hmi_lvgl/src/ipc_client.c#L280)), `ipc_request_chart_time` ([L289](./hmi_lvgl/src/ipc_client.c#L289)), `ipc_request_chart_days` ([L298](./hmi_lvgl/src/ipc_client.c#L298)), `ipc_send_motor_cmd` ([L308](./hmi_lvgl/src/ipc_client.c#L308)), `ipc_send_mode_cmd` ([L325](./hmi_lvgl/src/ipc_client.c#L325)) | `detach_shm`, `ce224_crc32`, `unix_stream_rpc` |
| **Cấp 2** | `ui_screens.c` | `create_menu_header` ([L205](./hmi_lvgl/ui/ui_screens.c#L205)), `refresh_time_picker_ui` ([L238](./hmi_lvgl/ui/ui_screens.c#L238)), `refresh_days_picker_ui` ([L257](./hmi_lvgl/ui/ui_screens.c#L257)), `refresh_sensor_and_pump_ui` ([L334](./hmi_lvgl/ui/ui_screens.c#L334)), `build_idle_screen` ([L586](./hmi_lvgl/ui/ui_screens.c#L586)), `build_watering_control_screen` ([L882](./hmi_lvgl/ui/ui_screens.c#L882)) | `create_label`, `create_hline`, `create_card`, `chart_short_name`, `update_menu_highlight`, `compute_esp_stale`, `update_face_widget` |
| **Cấp 3** | `btn_irq.c`, `ili9341_dma.c`, `ipc_client.c`, `ui_screens.c` | `btn_irq_thread_fn` ([L164](./hmi_lvgl/src/btn_irq.c#L164))<br>`set_window_raw` ([L272](./hmi_lvgl/src/ili9341_dma.c#L272))<br>`ipc_init` ([L105](./hmi_lvgl/src/ipc_client.c#L105)), `ipc_read_shm_snapshot` ([L152](./hmi_lvgl/src/ipc_client.c#L152))<br>`switch_state` ([L530](./hmi_lvgl/ui/ui_screens.c#L530)), `build_menu_screens` ([L665](./hmi_lvgl/ui/ui_screens.c#L665)), `build_chart_screens` ([L731](./hmi_lvgl/ui/ui_screens.c#L731)) | `handle_evdev_readable`, `handle_gpio_readable`<br>`send_cmd`, `send_reg_data`<br>`try_attach_shm`, `ensure_runtime_dir`<br>`refresh_*`, `create_menu_header`, `populate_chart_from_blob` |
| **Cấp 4+** | Toàn module HMI | `btn_irq_init` ([L206](./hmi_lvgl/src/btn_irq.c#L206))<br>`init_panel_hw` ([L307](./hmi_lvgl/src/ili9341_dma.c#L307)) → `ili9341_dma_init` ([L390](./hmi_lvgl/src/ili9341_dma.c#L390))<br>`ili9341_dma_flush_rect` ([L479](./hmi_lvgl/src/ili9341_dma.c#L479)) → `ili9341_dma_lvgl_flush_cb` ([L545](./hmi_lvgl/src/ili9341_dma.c#L545)) & `run_dma_benchmark` ([`main.c:105`](./hmi_lvgl/src/main.c#L105))<br>`ui_screens_init` ([L920](./hmi_lvgl/ui/ui_screens.c#L920)), `ui_screens_handle_button` ([L946](./hmi_lvgl/ui/ui_screens.c#L946)), `ui_screens_handle_ipc` ([L1135](./hmi_lvgl/ui/ui_screens.c#L1135)), `ui_screens_tick` ([L1185](./hmi_lvgl/ui/ui_screens.c#L1185))<br>**`main()`** ([`main.c:206`](./hmi_lvgl/src/main.c#L206)) | Vòng lặp 5 ms liên kết Nút nhấn + IPC + LVGL + SPI LCD + Watchdog. |

### 5.4. Tiến trình 4: `web_flask/` (`ce224-web`)

| Cấp | File | Tên hàm / phương thức (kèm dòng) | Gọi tới hàm nào ở cấp dưới? |
| :--- | :--- | :--- | :--- |
| **Cấp 1** | `config.py`, `run_server.py` | `WebConfig.from_env` ([`config.py:23`](./web_flask/config.py#L23)), `sd_notify` ([`run_server.py:20`](./web_flask/run_server.py#L20)) | *(Không gọi hàm nội bộ)* |
| **Cấp 1** | `ipc_bridge.py` | `_offline_state` ([L46](./web_flask/ipc_bridge.py#L46)), `_unix_stream_rpc` ([L169](./web_flask/ipc_bridge.py#L169)), `send_hmi_button` ([L215](./web_flask/ipc_bridge.py#L215)) | *(Không gọi hàm nội bộ)* |
| **Cấp 1** | `db_repo.py` | `_open_readonly` ([L57](./web_flask/db_repo.py#L57)), `_normalize_hms` ([L72](./web_flask/db_repo.py#L72)), `_sanitize_csv_cell` ([L84](./web_flask/db_repo.py#L84)), `_downsample_rows` ([L96](./web_flask/db_repo.py#L96)), `_calc_stats` ([L147](./web_flask/db_repo.py#L147)), `_strip_single_statement` ([L158](./web_flask/db_repo.py#L158)), `_readonly_authorizer` ([L213](./web_flask/db_repo.py#L213)) | *(Không gọi hàm nội bộ)* |
| **Cấp 1** | `app.py` | `_RateLimiter.allow` ([L65](./web_flask/app.py#L65)), `_ok` ([L82](./web_flask/app.py#L82)), `_err` ([L89](./web_flask/app.py#L89)), `_check_same_origin` ([L98](./web_flask/app.py#L98)) | *(Không gọi hàm nội bộ)* |
| **Cấp 1** | `static/js/` | `api.js`: `requestJson` ([L5](./web_flask/static/js/api.js#L5)), `buildQuery` ([L49](./web_flask/static/js/api.js#L49)); `chart.js`: `svgEl`, `clearEl`, `formatShortTs`, `getVisibleIndices`, `computeRange` | *(Không gọi hàm nội bộ)* |
| **Cấp 2** | `ipc_bridge.py` | `read_live_state` ([L76](./web_flask/ipc_bridge.py#L76)), `send_ctrl_cmd` ([L203](./web_flask/ipc_bridge.py#L203)), `send_db_chart_sync` ([L232](./web_flask/ipc_bridge.py#L232)) | `_offline_state`, `_unix_stream_rpc` |
| **Cấp 2** | `db_repo.py` | `health_check` ([L243](./web_flask/db_repo.py#L243)), `get_overview` ([L251](./web_flask/db_repo.py#L251)), `get_charts` ([L290](./web_flask/db_repo.py#L290)), `list_readings` ([L366](./web_flask/db_repo.py#L366)), `list_watering_log` ([L435](./web_flask/db_repo.py#L435)), `export_csv` ([L512](./web_flask/db_repo.py#L512)), `execute_readonly_sql` ([L543](./web_flask/db_repo.py#L543)) | `_open_readonly`, `_normalize_hms`, `_downsample_rows`, `_calc_stats`, `_sanitize_csv_cell`, `_strip_single_statement`, `_readonly_authorizer` |
| **Cấp 2** | `app.py`, `api.js` | `_parse_json_body` ([`app.py:114`](./web_flask/app.py#L114)); 12 hàm trong `window.Ce224Api` ([`api.js:61-116`](./web_flask/static/js/api.js#L61-L116)) | `_err`; `requestJson`, `buildQuery` |
| **Cấp 3** | `ipc_bridge.py`, `app.py`, `app.js` | `ping_ctrl` ([`ipc_bridge.py:210`](./web_flask/ipc_bridge.py#L210))<br>14 route Flask & hooks bảo mật ([`app.py:138-493`](./web_flask/app.py#L138-L493))<br>`app.js`: `pollLiveOnce`, `handleControlClick`, `handleHmiKeyClick`, `loadHealth`, `loadChartData`, `loadDbOverview`, `loadReadings`, `loadWateringLog`, `runSqlExplorer` | `send_ctrl_cmd`<br>Các hàm Cấp 2 của `ipc_bridge`, `db_repo`, `_parse_json_body`, `_RateLimiter`<br>`Ce224Api.*`, `Ce224Chart` |
| **Cấp 4** | `app.py`, `run_server.py`, `app.js` | **`create_app()`** ([`app.py:127`](./web_flask/app.py#L127)) → **`main()`** ([`run_server.py:34`](./web_flask/run_server.py#L34)); Frontend **`init()`** ([`app.js:792`](./web_flask/static/js/app.js#L792)) | Dựng Flask App, chạy Waitress 4 threads + luồng Watchdog 10s, khởi động polling 2s trên trình duyệt. |

---

## 6. Tóm Tắt Nhanh `hmi_lvgl/`, `Database_manager.py` & `web_flask/` Để Đối Chiếu Chéo

- **Luồng nút nhấn vật lý (`hmi_lvgl/src/btn_irq.c` → `main.c` → `ui_screens.c`)**:
  - Thread 2 (`btn_irq_thread_fn`) ngủ 0% CPU trên `poll()` nghe `/dev/input/eventX` (nếu truyền `--evdev`) hoặc `/dev/gpiochip0` (`libgpiod v2`, 4 chân `PD1..PD4` = GPIO `97..100`, pull-up nội, debounce 20 ms + cooldown 80 ms) → đẩy vào ring buffer tĩnh `g_btn.queue[32]` có mutex.
  - Thread 1 (`main.c`, chu kỳ 5 ms) rút tối đa 16 sự kiện bằng `btn_irq_pop()` → đưa vào `ui_screens_handle_button()` chuyển 10 màn hình LVGL tạo sẵn và vẽ vùng thay đổi ra `/dev/spidev3.0` qua `ili9341_dma_lvgl_flush_cb()` (xoay trục Y `239 - y` + đảo byte `__builtin_bswap16` từ Little-Endian sang Big-Endian).
- **Bảo vệ Flash & SQLite (`Database_manager.py` & `web_flask/db_repo.py`)**:
  - Trạng thái 2s nằm trên RAM (`/dev/shm/ce224_shm` + `/run/ce224/live_state.json`); SQLite chỉ ghi `sensor_readings` 5 phút/lần (~288 lượt/ngày, giảm **99.33%** lượt ghi Flash) + cạnh đổi bơm `watering_log`, tự dọn dữ liệu cũ hơn 90 ngày + `incremental_vacuum` + `wal_checkpoint(TRUNCATE)` mỗi 24 giờ.
  - Tính năng SQL Explorer trên Web đi qua **5 lớp khóa cứng chỉ-đọc**: (1) chặn dấu `;` stacked query, (2) allowlist từ khóa đầu `SELECT/WITH/EXPLAIN/PRAGMA`, (3) URI `?mode=ro` + `PRAGMA query_only=ON`, (4) `conn.set_authorizer()` từ chối mọi thao tác ghi ở nhân C SQLite, (5) `conn.set_progress_handler()` cắt cưỡng bức nếu quá 50.000 bước VM.
- **Lệnh kiểm tra sống trực tiếp toàn bộ Socket & SQLite trên Orange Pi Zero 3W**:
  ```bash
  # 1. Xem toàn bộ socket TCP/UDP và Unix đang mở của 4 tiến trình CE224
  ss -tulnp | grep -E '5000|5007|8080'
  ss -xlp   | grep '/run/ce224'

  # 2. Kiểm tra file SQLite WAL và các file RAM tmpfs
  ls -lh /var/lib/ce224/ /run/ce224/ /dev/shm/ce224_shm

  # 3. Kiểm tra 4 dịch vụ systemd & log thời gian thực
  systemctl status ce224-tcp ce224-db ce224-hmi ce224-web --no-pager
  journalctl -u ce224-tcp -u ce224-db -u ce224-hmi -u ce224-web -f
  ```
