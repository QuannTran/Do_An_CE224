# BÁO CÁO ĐỒ ÁN MÔN HỌC CE224 — HỆ THỐNG TƯỚI CÂY THÔNG MINH TRÊN ORANGE PI ZERO 3W

> **Mục đích tài liệu**: Bản README chuẩn mực dùng trực tiếp để **viết báo cáo đồ án, làm slide thuyết trình và ôn luyện bảo vệ trước hội đồng kỹ thuật** cho khối trung tâm **Orange Pi Zero 3W** (`Allwinner A733 / sun60iw2`, ARM64, Embedded Linux Kernel `6.6.98`, Debian Trixie).
>
> **Tài liệu bổ trợ trong cùng thư mục**:
> - [`README.md`](./README.md): Sổ tay kiến trúc, pinout phần cứng, Device Tree & CI/CD.
> - [`README_CODE_DEEPDIVE.md`](./README_CODE_DEEPDIVE.md): Giải phẫu chi tiết từng hàm (Cấp 1 → Cấp 4), kiểm kê toàn bộ 8 nhóm Socket & bản chất SQLite WAL.
> - [`change_log.md`](./change_log.md): Nhật ký nâng cấp & xử lý 10 lỗi kỹ thuật từ v1 lên v2.

---

## Mục Lục Báo Cáo

1. [Tổng Quan Đề Tài & Mục Tiêu Kỹ Thuật](#1-tổng-quan-đề-tài--mục-tiêu-kỹ-thuật)
2. [Kiến Trúc Tổng Thể Hệ Thống (4 Service Độc Lập & 3 Mặt Phẳng IPC)](#2-kiến-trúc-tổng-thể-hệ-thống-4-service-độc-lập--3-mặt-phẳng-ipc)
3. [Thiết Kế Phần Cứng & Tích Hợp Linux BSP](#3-thiết-kế-phần-cứng--tích-hợp-linux-bsp)
4. [Thiết Kế Chi Tiết 4 Phân Hệ Phần Mềm](#4-thiết-kế-chi-tiết-4-phân-hệ-phần-mềm)
5. [Cơ Sở Dữ Liệu SQLite WAL & Bản Đồ Giao Tiếp Socket/IPC](#5-cơ-sở-dữ-liệu-sqlite-wal--bản-đồ-giao-tiếp-socketipc)
6. [Bảo Mật Hệ Thống, Vận Hành Systemd & Kiểm Thử 6 Tầng](#6-bảo-mật-hệ-thống-vận-hành-systemd--kiểm-thử-6-tầng)
7. [Kết Quả Đạt Được, Hạn Chế & Hướng Phát Triển](#7-kết-quả-đạt-được-hạn-chế--hướng-phát-triển)
8. [Bộ 20 Câu Hỏi Technical Bảo Vệ Đồ Án & Cách Trả Lời Ghi Điểm](#8-bộ-20-câu-hỏi-technical-bảo-vệ-đồ-án--cách-trả-lời-ghi-điểm)
9. [Kịch Bản Demo Trực Tiếp 5 Phút Trước Hội Đồng](#9-kịch-bản-demo-trực-tiếp-5-phút-trước-hội-đồng)

---

## 1. Tổng Quan Đề Tài & Mục Tiêu Kỹ Thuật

### 1.1. Đặt vấn đề & Phạm vi hệ thống
Các mô hình tưới cây tự động mức cơ bản thường mắc 4 điểm yếu khi chạy thực tế dài ngày:
1. **Phụ thuộc Internet/Cloud** — mất mạng là không thể giám sát hoặc điều khiển.
2. **Ghi cơ sở dữ liệu liên tục mỗi 1–2 giây** — gây hao mòn nhanh và hỏng thẻ nhớ microSD/eMMC trên máy tính nhúng Linux.
3. **Trộn lẫn đường điều khiển bơm với lớp lưu trữ** — khi tiến trình Python/DB treo, người dùng không thể tắt máy bơm khẩn cấp.
4. **Thiếu cơ chế an toàn (Fail-Safe)** — cảm biến đứt dây hoặc node Wi-Fi mất kết nối nhưng màn hình vẫn hiển thị số đo cũ.

Đồ án **CE224 v2** giải quyết triệt để 4 vấn đề trên theo kiến trúc **Embedded Linux Industrial Edge** trên **Orange Pi Zero 3W** phối hợp với nút cảm biến/chấp hành **ESP32** trong mạng LAN nội bộ:
- **ESP32 (Tầng Edge Real-time)**: Đọc DHT22 + cảm biến độ ẩm đất, trực tiếp đóng/ngắt Relay máy bơm, tự vận hành vòng lặp tưới `AUTO` cục bộ kèm bộ hẹn giờ an toàn (*Dead-Man Switch*) khi mất Wi-Fi.
- **Orange Pi Zero 3W (Tầng Gateway + HMI + Lưu trữ + Web)**:
  - Tự động phát hiện và kết nối ESP32 trong LAN (`UDP 5000` + `TCP 5007`).
  - Kiểm định tính hợp lệ cảm biến (Plausibility Check) và cảnh báo mất kết nối `> 15 giây`.
  - Hiển thị giao diện Tiếng Việt có dấu trên **LCD 2.4" ILI9341/ILI9342 (320×240)** điều khiển bằng **4 nút nhấn phần cứng**.
  - Cung cấp **Web HMI nội bộ (`:5000`)** hoạt động **100% offline** (không CDN), đồng bộ 2 chiều với LCD và ESP32.
  - Lưu lịch sử đo và nhật ký tưới bằng **SQLite WAL**, bảo vệ thẻ nhớ Flash giảm **> 99.3%** lượt ghi.

### 1.2. Chỉ tiêu kỹ thuật cốt lõi (KPI)

| Hạng mục | Yêu cầu thiết kế | Giải pháp triển khai trong CE224 v2 |
| :--- | :--- | :--- |
| **Độ trễ điều khiển bơm** | `< 50 ms`, không phụ thuộc DB | Kênh trực tiếp C ↔ C / Web → C qua `/run/ce224/ctrl.sock` (ACK thực đo `~1 ms`). |
| **Độ bền bộ nhớ Flash** | Hạn chế tối đa lượt ghi đĩa | Dữ liệu 2s lưu trên RAM `tmpfs`; SQLite chỉ ghi `sensor_readings` **5 phút/lần** (`288` lượt/ngày thay vì `43,200` lượt/ngày — giảm **99.33%**). |
| **Quản lý bộ nhớ C** | Không rò rỉ RAM khi chạy 24/7 | ISO C11 **0 lệnh `malloc`/`free`** trên cả `ce224_tcp_server` và mã ứng dụng `ce224_hmi`. |
| **Độ tin cậy cảm biến** | Cảnh báo đứt dây / mất ESP32 | `sensor_diag.c` kiểm tra `NaN/Inf`, biên vật lý, tuột dây (`<=0.1%` / `>=99.9%`); timeout `15s` bằng `CLOCK_MONOTONIC`. |
| **Tự phục hồi & Bảo mật** | Non-root, tự hồi khi lỗi | 4 service `systemd` chạy dưới `User=ce224`, CIS sandboxing, `WatchdogSec=30`, `SO_PEERCRED`, HMAC-SHA256, 5 lớp chặn ghi SQL Web. |

---

## 2. Kiến Trúc Tổng Thể Hệ Thống (4 Service Độc Lập & 3 Mặt Phẳng IPC)

Thay vì gom tất cả vào một chương trình đơn khối (monolith), hệ thống được tách thành **4 tiến trình độc lập** có phân quyền, giới hạn RAM/CPU riêng và giao tiếp qua **3 mặt phẳng IPC rạch ròi** trên RAM `tmpfs`:

```mermaid
flowchart TB
    ESP["ESP32 Node\nDHT22 + Am Dat + Relay\nLocal AUTO FSM + Dead-Man Switch"]
    LCD["LCD 2.4 inch ILI9341/ILI9342\n320x240 RGB565 (SPI3)"]
    BTN["4 Nut Nhan Vat Ly\nUP / DOWN / OK / ESC (PD1..PD4)"]
    WEBCLIENT["Trinh Duyet Mang LAN\nhttp://IP-OrangePi:5000 (Offline)"]

    subgraph OPI["Orange Pi Zero 3W (User=ce224, Systemd Type=notify, Watchdog 30s)"]
        S1["1. ce224-tcp.service (ISO C11)\ntcp/ce224_tcp_server\nSingle-Thread poll(), 0 malloc"]
        S2["2. ce224-db.service (Python)\nDatabase_manager.py\nselectors/epoll, SQLite Single-Writer"]
        S3["3. ce224-hmi.service (ISO C11)\nhmi_lvgl/ce224_hmi\nLVGL v9.2.2 + Thread IRQ 0% CPU"]
        S4["4. ce224-web.service (Python)\nweb_flask/run_server.py\nWaitress 4 threads + Flask + SQLite RO"]

        subgraph RAM["Tang RAM tmpfs (0 Hao Mon Flash)"]
            P1["Mat phang 1 - Telemetry\n/dev/shm/ce224_shm (128 B Atomic)\n/run/ce224/live_state.json (2s)"]
            P2["Mat phang 2 - Safety Control\n/run/ce224/ctrl.sock\nAF_UNIX SOCK_STREAM + SO_PEERCRED"]
            P3["Mat phang 3 - History & Wakeup\n/run/ce224/db.sock (SOCK_STREAM)\n/run/ce224/chart.bin (600 B + CRC32)\n/run/ce224/hmi.sock (SOCK_DGRAM)"]
        end

        DB[("Flash ben vung (/var/lib/ce224/)\nsensor_data.db + -wal + -shm\nGhi 5p/lan + canh bom, Retention 90d")]
    end

    ESP <-->|"UDP:5000 Discovery\nTCP:5007/8080 JSON 2s + HMAC"| S1
    LCD <-->|"SPI 16MHz chunk 4096B + DC/RST"| S3
    BTN -->|"evdev / libgpiod v2 IRQ"| S3
    WEBCLIENT <-->|"HTTP TCP:5000 (Offline SVG)"| S4

    S1 -->|"Single-Writer STLR + rename"| P1
    P2 -->|"SET_MODE / SET_MOTOR / PING"| S1
    S1 -->|"Async 25ms + SENSOR_UPD"| P3

    P1 -->|"O_RDONLY LDAR"| S3
    S3 -->|"Direct C-to-C ACK <50ms"| P2
    S3 <-->|"CHART_REQ / chart.bin / Wakeup"| P3

    P3 <-->|"selectors + atomic chart.bin"| S2
    S2 <-->|"DUY NHAT GHI"| DB

    P1 -->|"Doc live_state.json"| S4
    S4 -->|"Direct Control & E-Stop"| P2
    S4 -->|"Phim ao LCD + Chart Sync"| P3
    DB -->|"CHI DOC (?mode=ro + 5 lop)"| S4
```

### Ý nghĩa của 3 mặt phẳng phân tách (Design Rationale)
1. **Mặt phẳng 1 — Real-Time Telemetry (RAM)**: Duy nhất `ce224_tcp_server` (C11) ghi `/dev/shm/ce224_shm` (128 B) và `/run/ce224/live_state.json` mỗi 2 giây. Loại bỏ hoàn toàn tranh chấp nhiều tiến trình ghi và giữ 0 lượt ghi Flash.
2. **Mặt phẳng 2 — Safety-Critical Control (`/run/ce224/ctrl.sock`)**: Cả LCD và Web gọi **trực tiếp** tới `ce224_tcp_server`, nhận ACK `< 1 ms` và đẩy ngay xuống ESP32. Nếu `ce224-db.service` dừng hoặc bận, nút tắt bơm khẩn cấp vẫn hoạt động 100%.
3. **Mặt phẳng 3 — History & Chart (`/run/ce224/db.sock` + `chart.bin` + `hmi.sock`)**: Tách riêng toàn bộ việc truy vấn/lưu trữ SQLite chậm (hàng chục ms) ra khỏi đường nóng; biểu đồ 120 điểm được ghi bằng `os.replace()` nguyên tử kèm mã kiểm tra **IEEE 802.3 CRC32**.

---

## 3. Thiết Kế Phần Cứng & Tích Hợp Linux BSP

### 3.1. Sơ đồ đấu nối 40-Pin Header (Allwinner A733 / `sun60iw2`)

Bộ điều khiển chân vật lý `&pio` (`pinctrl@2000000`) ánh xạ 352 chân trên `/dev/gpiochip0` theo công thức `GPIO = bank * 32 + pin` (`PA=0, PB=1, PC=2, PD=3, PE=4`). Hệ thống **tránh tuyệt đối bank `PC0..PC16` (GPIO 64..80)** do cụm chân này nối trực tiếp bus eMMC nội bộ.

| Chức năng | Pin 40-pin | Chân SoC | Số GPIO (`/dev/gpiochip0`) | Giao diện Linux |
| :--- | :---: | :---: | :---: | :--- |
| LCD SPI3 `MOSI` / `SCK` / `CS0` | 19 / 23 / 24 | `PE2 / PE1 / PE0` | `130 / 129 / 128` | `/dev/spidev3.0` (`16 MHz` pixel, `2 MHz` lệnh) |
| LCD `DC` / `RESET` | 15 / 22 | `PE11 / PD0` | **`139` / `96`** | `libgpiod v2` Output |
| 4 Nút `UP` / `DOWN` / `OK` / `ESC` | 32 / 36 / 33 / 37 | `PD1 / PD2 / PD3 / PD4` | **`97 / 98 / 99 / 100`** | `libgpiod v2` IRQ (Pull-Up, Active-Low) hoặc `/dev/input/eventX` |
| I2C0 `SDA` / `SCL` (RTC DS3231 tùy chọn) | 3 / 5 | `SDA.0 / SCL.0` | `35 / 34` | `&twi0`, địa chỉ I2C `0x68` |

### 3.2. Tầng Linux BSP & Device Tree Overlays (`dts/`)
Dự án xây dựng đầy đủ 3 Device Tree Overlays chuẩn kernel Linux trong [`dts/`](./dts/):
- [`dts/ce224-gpio-keys.dts`](./dts/ce224-gpio-keys.dts): Gắn 4 nút `PD1..PD4` vào driver kernel `gpio-keys` (xuất ra `/dev/input/ce224-keys` qua udev rule [`deploy/99-ce224.rules`](./deploy/99-ce224.rules)).
- [`dts/ce224-ds3231-rtc.dts`](./dts/ce224-ds3231-rtc.dts): Gắn chip RTC pin dự phòng `maxim,ds3231` giữ giờ khi nhà kính mất Internet.
- [`dts/ce224-panel-ili9342.dts`](./dts/ce224-panel-ili9342.dts): Khai báo `panel-mipi-dbi-spi` cho custom kernel DRM/KMS.
- **Tính thực tiễn trên Kernel Stock**: Vì kernel mặc định `6.6.98-sun60iw2` của hãng tắt `CONFIG_KEYBOARD_GPIO` và `CONFIG_DRM_PANEL_MIPI_DBI`, phần mềm thiết kế kiến trúc **Dual-Backend** (`btn_irq.c` hỗ trợ `--evdev` khi nạp overlay và tự động chạy bằng `libgpiod v2` trên kernel stock) để chạy ổn định ngay trên board thật.

---

## 4. Thiết Kế Chi Tiết 4 Phân Hệ Phần Mềm

### 4.1. Phân hệ 1 — Edge TCP/UDP Gateway C11 (`tcp/` — `ce224-tcp.service`)
- **Kiến trúc**: Đơn luồng sự kiện dùng `poll()` ([`tcp/server_tcp.c`](./tcp/server_tcp.c)), 0 cấp phát động `malloc`.
- **Chức năng chính**:
  - **UDP Discovery (Cổng 5000)**: Nhận `"HELLO_RX"` từ ESP32 → trả `"HELLO_ACK"` giúp ESP32 tự tìm IP Orange Pi không cần hardcode.
  - **TCP Telemetry & Control (Cổng 5007, giữ legacy 8080)**: Tối đa 8 kết nối đồng thời, bật `SO_KEEPALIVE` (`10s/5s/3`) + Idle Timeout `30s` chống Slowloris. Bộ tách khung `extract_next_frame_buf()` xử lý triệt để dính/rách gói TCP; parse JSON bằng [`tcp/jsmn.h`](./tcp/jsmn.h) (`64` token trên stack).
  - **Bảo mật mật mã**: Tự cài đặt **FIPS 180-4 SHA-256 & FIPS 198-1 HMAC-SHA256** trong [`tcp/ce224_hmac.c`](./tcp/ce224_hmac.c) (xóa sạch khóa trên stack, so sánh hằng thời gian `ce224_ct_hex_equal()`), hỗ trợ 2 chế độ `CE224_AUTH_MODE=compat|strict`.
  - **Kiểm định cảm biến**: [`tcp/sensor_diag.c`](./tcp/sensor_diag.c) phát hiện `NaN/Inf`, nhiệt độ ngoài `[-10..80°C]`, độ ẩm ngoài `[0..100%]`, tuột/chập đầu dò đất (`<=0.1%` / `>=99.9%`).
  - **Ủy quyền `AUTO` cho ESP32**: Khi chọn `AUTO`, đẩy lệnh `SET_MODE` kèm tham số Dead-Man Switch (`max_pump_sec=60`, `heartbeat_timeout_sec=15`) xuống ESP32 tự điều khiển bơm cục bộ.
  - **Single-Writer SHM & Direct Control**: Ghi `/dev/shm/ce224_shm` (128 B) bằng C11 `memory_order_release` (`STLR`), ghi `/run/ce224/live_state.json` bằng `rename()` nguyên tử, và nhận lệnh `SET_MODE`/`SET_MOTOR`/`GET_STATE`/`PING` qua `/run/ce224/ctrl.sock` có xác thực `SO_PEERCRED`.

### 4.2. Phân hệ 2 — Lưu Trữ Lịch Sử SQLite WAL & Atomic Chart (`Database_manager.py` — `ce224-db.service`)
- **Kiến trúc**: Vòng lặp bất đồng bộ đơn luồng `selectors.DefaultSelector` (`epoll`) trên `/run/ce224/db.sock` có kiểm tra `SO_PEERCRED`.
- **Chức năng chính**:
  - **Tác giả ghi duy nhất** vào `/var/lib/ce224/sensor_data.db` (`PRAGMA journal_mode=WAL`, `synchronous=NORMAL`, `busy_timeout=5000`, `auto_vacuum=INCREMENTAL`).
  - **2 bảng chuẩn hóa**: `sensor_readings` (chỉ `INSERT` tối đa 1 lần / **5 phút**, chặn ghi nếu năm đồng hồ `< 2026`) và `watering_log` (chỉ ghi đúng lúc bơm chuyển cạnh `OFF→ON` và cập nhật `end_time` khi `ON→OFF`).
  - **Bảo trì vòng đời đĩa tự động**: Mỗi 24 giờ tự xóa dữ liệu quá **90 ngày**, chạy `PRAGMA incremental_vacuum(64)` và `PRAGMA wal_checkpoint(TRUNCATE)` chống tràn phân vùng Flash (`ENOSPC`).
  - **Xuất biểu đồ LCD nguyên tử**: Nhận `CHART_REQ`, truy vấn SQLite, lấy mẫu xuống tối đa `120` điểm + `6` mốc trục X, đóng gói đúng `600 B` kèm `zlib.crc32`, ghi vào `chart.bin.tmp` rồi `os.replace()` → `/run/ce224/chart.bin` và gửi `CHART_READY` sang `/run/ce224/hmi.sock`.

### 4.3. Phân hệ 3 — Local LCD HMI LVGL v9.2.2 (`hmi_lvgl/` — `ce224-hmi.service`)
- **Kiến trúc 2 luồng C11**:
  - **Thread 1 ([`main.c`](./hmi_lvgl/src/main.c))**: Chu kỳ `5 ms` — rút tối đa `16` nút từ hàng đợi, rút tối đa `16` gói IPC từ `/run/ce224/hmi.sock`, đồng bộ SHM mỗi `250 ms` (tự phát hiện đổi `st_ino` chống orphan inode), cập nhật đồng hồ và gọi `lv_timer_handler()`.
  - **Thread 2 ([`btn_irq.c`](./hmi_lvgl/src/btn_irq.c))**: Ngủ **0% CPU** trên `poll()` chờ ngắt nút phần cứng + `stop_pipe` để thoát sạch; lọc dội 2 tầng (`20 ms` kernel debounce + `80 ms` software cooldown) rồi đẩy vào ring buffer tĩnh `32` phần tử bảo vệ bằng mutex.
- **Giao diện 10 màn hình tạo sẵn ([`ui_screens.c`](./hmi_lvgl/ui/ui_screens.c))**: `IDLE` (3 thẻ cảm biến + khuôn mặt biểu cảm + ngày giờ + cảnh báo đỏ khi lỗi/mất ESP32) → `MAIN_MENU` → nhánh `Xem Data` (`CHART_MENU` → `RANGE_MENU` → `TIME_PICK`/`DAYS_PICK` → `LOADING` → `CHART_VIEW`) và nhánh `Tưới Cây` (`WATERING_MENU` → `WATERING_CONTROL`). Dùng bộ 3 font Tiếng Việt có dấu sinh từ `FreeType2` (`ui_font_vn_14/18/22.c`).
- **Driver SPI ([`ili9341_dma.c`](./hmi_lvgl/src/ili9341_dma.c))**: Chế độ `LV_DISPLAY_RENDER_MODE_PARTIAL` (chỉ vẽ vùng thay đổi), xoay tọa độ Landscape (`phys_p = 239 - y`), đảo endianness (`__builtin_bswap16`), xóa đen 100% GRAM trước rồi gọi `REG_DISPON` đúng 1 lần, chia gói chunk an toàn `4096 B @ 16 MHz` (có cờ `--speed` / `--chunk` nâng lên `24 MHz` khi lên PCB).

### 4.4. Phân hệ 4 — Web HMI & Read-Only SQLite Explorer (`web_flask/` — `ce224-web.service`)
- **Kiến trúc**: Máy chủ WSGI sản xuất **Waitress** (`4` worker threads, cổng `5000`, [`run_server.py`](./web_flask/run_server.py)) + Flask Application Factory ([`app.py`](./web_flask/app.py), 14 routes) + kho đọc SQLite ([`db_repo.py`](./web_flask/db_repo.py)) + cầu nối IPC ([`ipc_bridge.py`](./web_flask/ipc_bridge.py)).
- **Frontend 100% Offline**: HTML5 ngữ nghĩa + CSS 3 lớp Dark/Light đạt chuẩn tương phản WCAG AA + JS thuần **0 lệnh `innerHTML`** (chống XSS tuyệt đối) + bộ vẽ biểu đồ **SVG thuần** có đường ngưỡng `30%`/`35°C`, Zoom & Crosshair.
- **Tính năng nổi bật**:
  - Cập nhật trực tiếp mỗi 2s từ `/run/ce224/live_state.json` (tự dừng khi ẩn tab).
  - Nút **Dừng Khẩn Cấp (E-Stop)** bỏ qua rate-limit, gọi thẳng `ctrl.sock` ép tắt bơm & chuyển `MANUAL`.
  - **Điều khiển LCD ảo** (bấm 4 phím `UP/DOWN/OK/ESC` từ trình duyệt qua `hmi.sock`, đồng bộ biểu đồ Web lên màn hình LCD thật qua `db.sock`).
  - **SQLite Explorer Chỉ Đọc** có phân trang, xuất CSV chống *Formula Injection* và **5 lớp phòng thủ** chặn mọi truy vấn ghi/độc hại.

---

## 5. Cơ Sở Dữ Liệu SQLite WAL & Bản Đồ Giao Tiếp Socket/IPC

### 5.1. Cơ sở dữ liệu SQLite WAL (`/var/lib/ce224/sensor_data.db`)
- **Bản chất**: SQLite là thư viện nhúng chạy trong tiến trình, lưu toàn bộ dữ liệu trong **1 file nhị phân B-Tree** `/var/lib/ce224/sensor_data.db` trên Flash. Khi chạy chế độ `WAL`, xuất hiện thêm 2 file đi kèm trong `/var/lib/ce224/`: `sensor_data.db-wal` (nhật ký ghi trước) và `sensor_data.db-shm` (chỉ mục ánh xạ `mmap` chia sẻ giữa Reader và Writer).
- **Lược đồ 2 bảng**:
  - `sensor_readings(id, timestamp [INDEX], temperature, air_humidity, soil_humidity, face_state, created_at)`
  - `watering_log(id, start_time [INDEX], end_time, mode, source, trigger_humidity)`

### 5.2. Bảng tóm tắt toàn bộ 8 nhóm Socket hoạt động trong hệ thống

| # | Địa chỉ / Cổng / Đường dẫn | Giao thức | Vòng đời (Keep-Alive vs Tạm thời) | Mục đích |
| :--- | :--- | :--- | :--- | :--- |
| **1** | `UDP 0.0.0.0:5000` | `AF_INET / DGRAM` | `ce224-tcp` giữ mở suốt vòng đời (`SO_BROADCAST`) | Discovery IP tự động (`HELLO_RX` ↔ `HELLO_ACK`). |
| **2** | `TCP 0.0.0.0:5007` & `:8080` | `AF_INET / STREAM` | `ce224-tcp` giữ mở listener (`listen(8)`) | Chấp nhận kết nối từ ESP32. |
| **3** | Kết nối ESP32 (`max 8 slot`) | `AF_INET / STREAM` | **Keep-Alive** (`10s/5s/3`, idle timeout `30s`) | Telemetry 2s (ESP32→OPI) & push lệnh tức thì (OPI→ESP32). |
| **4** | `/run/ce224/ctrl.sock` | `AF_UNIX / STREAM` | Server `ce224-tcp` giữ listener (`SO_PEERCRED`, slot idle `5s`); Client HMI/Web **tạo tạm → nhận ACK → đóng ngay** | Đường điều khiển an toàn (`SET_MODE`, `SET_MOTOR`, `PING`). |
| **5** | `/run/ce224/db.sock` | `AF_UNIX / STREAM` | Server `ce224-db` giữ listener (`SO_PEERCRED`); Client TCP/HMI/Web **tạo tạm → gửi → đóng ngay** | Gửi `sensor_live`, `pump_event` & yêu cầu `CHART_REQ`. |
| **6** | `/run/ce224/hmi.sock` | `AF_UNIX / DGRAM` | Receiver `ce224-hmi` + Sender `ce224-tcp` & `ce224-db` **giữ mở**; Sender Web **tạo tạm rồi đóng** | Đánh thức LCD (`SENSOR_UPD`, `CHART_READY/ERR`) & phím ảo `BTN`. |
| **7** | `TCP 0.0.0.0:5000` (Waitress) | `AF_INET / STREAM` | Listener giữ mở (`4` threads, HTTP Keep-Alive `30s`) | Giao diện Web HMI & 13 API REST (không đụng `UDP:5000`). |
| **8** | `$NOTIFY_SOCKET` | `AF_UNIX / DGRAM` | Cả 4 service **tạo tạm rồi đóng** mỗi 10s | Báo `READY=1`, `WATCHDOG=1`, `STOPPING=1` tới `systemd`. |

---

## 6. Bảo Mật Hệ Thống, Vận Hành Systemd & Kiểm Thử 6 Tầng

1. **Nguyên tắc đặc quyền tối thiểu (CIS Hardening)**: Cả 4 service chạy dưới `User=ce224`, `UMask=0027`, `NoNewPrivileges=yes`, `ProtectSystem=strict`, `ProtectHome=yes`, `PrivateTmp=yes`, giới hạn `MemoryMax` (`64M`–`128M`) và `CPUQuota` (`50%`–`60%`). Riêng `ce224-hmi.service` bật `DevicePolicy=closed` chỉ mở đúng `/dev/spidev3.0`, `/dev/gpiochip0..1`, `char-input`.
2. **Bảo mật đa tầng**:
   - Mạng LAN TCP: HMAC-SHA256 + Anti-Slowloris idle timeout.
   - IPC nội bộ: quyền `0660`/`0640` + xác thực `SO_PEERCRED` từ nhân Linux.
   - Web HTTP: Same-Origin CSRF guard (`403`), Sliding-Window Rate Limiter (`429`), CSP không `unsafe-inline`, 5 lớp chỉ-đọc SQLite Explorer.
3. **Chất lượng & CI/CD Auto-Rollback**:
   - 6 tầng kiểm thử: C11 Unit (`tcp/test_tcp_unit.c`, RFC 4231 HMAC + 7 ca plausibility) → ABI Layout (`test_shm_layout.c`: `128 B` / `600 B` / `CRC32`) → Web TDD (15 ca test kèm `-W error::ResourceWarning`) → Board IPC E2E (`test_ce224_hmi.py`) → Stress tải 200 luồng đọc WAL & 200 đọc tmpfs đồng thời (`test_team_integration.py`) → Kiểm chứng sau reboot (`manual_verify_after_reboot.py`).
   - CI/CD qua `make check` (`cppcheck` + `py_compile`), `make asan` (ASan/UBSan), ARM64 cross-compile, và script `deploy/deploy_board.sh` có **Smoke Test + Auto-Rollback** nếu deploy lỗi.

---

## 7. Kết Quả Đạt Được, Hạn Chế & Hướng Phát Triển

### 7.1. Kết quả đạt được
- 4 dịch vụ tự khởi động song song sau reboot, chạy ổn định dưới `User=ce224` không có lỗi rò rỉ bộ nhớ hoặc rò rỉ file descriptor.
- Đồng bộ 2 chiều theo thời gian thực giữa **ESP32 ↔ LCD 2.4" ↔ Web HMI**: bấm nút trên LCD hoặc Web đều cập nhật tức thì trên đầu còn lại với độ trễ IPC `< 1–5 ms`.
- Giảm **99.33%** tần suất ghi thẻ nhớ Flash so với thiết kế ghi 2 giây/lần; vượt qua kiểm thử 200 truy vấn đọc WAL song song với **0 lỗi `database is locked`**.
- Toàn bộ hệ thống vận hành hoàn chỉnh 100% trong mạng LAN không cần Internet.

### 7.2. Hạn chế hiện tại & Hướng phát triển
- **Phần cứng đấu nối**: Đang nối dây DuPont nên giữ SPI ở `16 MHz / chunk 4096 B`; khi chuyển sang PCB có dây ngắn `< 10 cm`, trở `33 Ω` và tụ bypass `100 nF // 10 µF` có thể nâng ngay `--speed 24000000 --chunk 163840` mà không sửa code.
- **Kernel BSP**: Kernel stock hãng tắt `CONFIG_KEYBOARD_GPIO` và `CONFIG_DRM_PANEL_MIPI_DBI`; hướng phát triển tiếp theo là biên dịch Custom Kernel nạp 3 file `.dtbo` sẵn có trong `dts/` để đẩy nút nhấn lên `evdev` và LCD lên DRM/KMS.
- **Bảo mật sản xuất**: Khi firmware ESP32 nâng cấp gửi kèm trường `"hmac"`, chỉ cần đổi `CE224_AUTH_MODE=strict` trong `/etc/ce224/ce224.env` và bổ sung HTTPS Reverse Proxy (Nginx/Caddy) + đăng nhập xác thực người dùng cho Web HMI.

---

## 8. Bộ 20 Câu Hỏi Technical Bảo Vệ Đồ Án & Cách Trả Lời Ghi Điểm

> **Mẹo bảo vệ**: Trả lời theo công thức **3 ý ngắn (Kết luận trực tiếp → Cơ chế kỹ thuật + tên file/hàm → Cách chứng minh sống trên board)**.

### Nhóm A — Kiến trúc hệ thống, IPC & Bộ nhớ ARM64

**Câu 1: Tại sao nhóm tách thành 4 tiến trình độc lập thay vì viết gom tất cả vào 1 chương trình Python hoặc C duy nhất?**
- **Trả lời**:
  - **Cô lập lỗi (Fault Isolation)**: Nếu tiến trình Python (`ce224-db` hoặc `ce224-web`) bị lỗi/treo/GC pause, tiến trình C `ce224-tcp` và `ce224-hmi` vẫn chạy và người dùng vẫn tắt được máy bơm khẩn cấp trong `< 1 ms`.
  - **Tận dụng điểm mạnh từng ngôn ngữ**: C11 cho phần thời gian thực/driver phần cứng (SPI, GPIO IRQ, TCP/SHM zero-alloc); Python cho SQLite và Web Flask phát triển nhanh, dễ bảo trì.
  - **Bảo mật theo nguyên tắc đặc quyền tối thiểu**: Chỉ duy nhất `ce224-hmi` được quyền mở `/dev/spidev3.0` và `/dev/gpiochip0`; chỉ duy nhất `ce224-db` được ghi SQLite; chỉ duy nhất `ce224-tcp` được ghi `/dev/shm/ce224_shm`.

**Câu 2: Giải thích cơ chế Single-Writer C11 Atomic Seqlock trên `/dev/shm/ce224_shm` (128 B). Tại sao trên ARM64 phải dùng `memory_order_release` / `memory_order_acquire` và có trường `reserved0`?**
- **Trả lời**:
  - **Cơ chế Seqlock**: Writer (`server_tcp.c:shm_publish_state`) tăng `seq` thành số **lẻ** → ghi 120 B payload → tăng `seq` thành số **chẵn**. Reader (`ipc_client.c:ipc_read_shm_snapshot`) đọc `seq1` (nếu lẻ thì đợi `50 µs` thử lại), copy 120 B payload, rồi đọc `seq2`; chỉ nhận dữ liệu khi `seq1 == seq2`. Nhờ đó Reader chỉ cần mở `O_RDONLY`, **lock-free** và không bao giờ làm chết Writer (khác với mutex đặt trong SHM).
  - **Tại sao cần memory barrier trên ARM64**: Khác với x86, ARM64 (Allwinner A733) có *Weakly-Ordered Memory Model* cho phép CPU đảo thứ tự lệnh ghi/đọc RAM. `memory_order_release` phát lệnh `STLR` đảm bảo toàn bộ 120 B payload xong trước khi `seq` thành chẵn; `memory_order_acquire` phát lệnh `LDAR` đảm bảo đọc payload không trôi lên trước `seq1`.
  - **Tại sao có `reserved0` (offset 4..7)**: Vì bên trong `payload` có biến `uint64_t` yêu cầu căn lề 8 byte; nếu không khai báo tường minh `reserved0`, trình biên dịch C sẽ tự chèn 4 byte padding ẩn làm lệch bố cục so với Python. Dự án khóa cứng bằng `_Static_assert(sizeof(ce224_shm_t) == 128U)` và kiểm chứng bằng `./hmi_lvgl/build/test_shm_layout`.

**Câu 3: Nếu `ce224-tcp.service` bị crash và `systemd` tự khởi động lại, màn hình LCD có bị đọc nhầm vùng nhớ cũ (orphan inode) không?**
- **Trả lời**: **Không**. Khi `mmap()` thành công, `ipc_client.c:try_attach_shm()` lưu lại mã định danh file `g_shm_ino = st.st_ino`. Cứ mỗi `8` lần đọc (`INODE_CHECK_STRIDE`), hàm gọi `stat("/dev/shm/ce224_shm")` đối chiếu `st_ino`; nếu phát hiện inode mới thì tự gọi `detach_shm()` (`munmap` + `close`) rồi gắn lại vùng nhớ mới ngay lập tức.

**Câu 4: Tại sao cổng `5000` vừa dùng cho `ce224-tcp` vừa dùng cho `ce224-web` mà không xung đột? Và tại sao `ctrl.sock` dùng `SOCK_STREAM` còn `hmi.sock` dùng `SOCK_DGRAM`?**
- **Trả lời**:
  - `ce224-tcp` mở **`UDP:5000`** (Discovery ESP32), còn `ce224-web` mở **`TCP:5000`** (HTTP Waitress). Trong nhân Linux, bảng cổng UDP và TCP độc lập nhau nên chạy song song hoàn toàn bình thường.
  - **`ctrl.sock` dùng `SOCK_STREAM`** vì lệnh bật/tắt bơm là lệnh quan trọng (safety-critical), bắt buộc có kết nối tin cậy, xác thực `SO_PEERCRED` và nhận phản hồi **ACK/NACK** (`< 50 ms`) để báo lỗi lên màn hình nếu gửi thất bại.
  - **`hmi.sock` dùng `SOCK_DGRAM`** vì chỉ mang tín hiệu "đánh thức" ngắn (`SENSOR_UPD`, `CHART_READY`, `BTN OK`), gửi 1 chiều không chặn (`MSG_DONTWAIT`) để bên gửi (`ce224-tcp`/`ce224-db`) không bao giờ bị treo nếu `ce224-hmi` đang bận hoặc tắt.

---

### Nhóm B — Mạng TCP/UDP, ESP32 & Lập trình C Nhúng

**Câu 5: Tại sao trong `server_tcp.c` phải viết hàm `extract_next_frame_buf()` thay vì nhận 1 lần `recv()` là parse JSON luôn?**
- **Trả lời**: Vì **TCP là giao thức hướng luồng byte (byte-stream)**, không bảo toàn ranh giới gói tin như UDP. Một lần `recv()` có thể nhận **nửa gói JSON** (rách gói) hoặc **2 gói dính liền** `{...}{...}` (dính gói). `extract_next_frame_buf()` đếm độ sâu cặp ngoặc `{`/`}` (có bỏ qua ngoặc nằm trong chuỗi `"..."`) để tách chính xác từng JSON object trọn vẹn, rồi dùng `memmove()` giữ lại các byte dư cho lần đọc sau.

**Câu 6: Tại sao không dùng `cJSON` mà dùng `jsmn.h`, và tại sao code C trong đồ án cấm dùng `malloc`/`free`?**
- **Trả lời**:
  - Thiết bị nhúng chạy 24/7 trên giới hạn `MemoryMax=64M`: gọi `malloc`/`free` lặp lại mỗi 2 giây dễ gây rò rỉ bộ nhớ (memory leak) hoặc phân mảnh heap dẫn tới crash sau nhiều ngày chạy (tuân thủ quy chuẩn MISRA C / Embedded C safety).
  - `cJSON` cấp phát động hàng chục node trên heap cho mỗi gói JSON. Ngược lại, `jsmn.h` là bộ tokenizer **zero-allocation**: chỉ cấp sẵn mảng tĩnh `jsmntok_t toks[64]` trên stack và lưu vị trí `[start, end)` trên chuỗi gốc — tốc độ nhanh hơn và tuyệt đối không rò rỉ bộ nhớ.

**Câu 7: Nếu ESP32 bị rút điện đột ngột (không kịp gửi gói đóng TCP FIN), hệ thống phát hiện bằng cách nào? Tại sao dùng `CLOCK_MONOTONIC` thay vì `CLOCK_REALTIME`?**
- **Trả lời**: Hệ thống phòng thủ **3 tầng**:
  1. **Tầng ứng dụng (15 giây)**: `sweep_idle_and_stale()` và `ui_screens.c:compute_esp_stale()` so sánh thời gian hiện tại với `sensor_mono_ms`; quá `15s` tự đổi LCD và Web sang mặt đỏ `MẤT KẾT NỐI ESP32` và ẩn số đo thành `--.-`.
  2. **Tầng đóng slot chống Slowloris (30 giây)**: `sweep_idle_and_stale()` tự `close()` socket TCP im lặng `>= 30s`.
  3. **Tầng Kernel TCP Keep-Alive (~25 giây)**: `enable_tcp_keepalive()` đặt `TCP_KEEPIDLE=10s`, `TCP_KEEPINTVL=5s`, `TCP_KEEPCNT=3`.
  - Dùng **`CLOCK_MONOTONIC`** vì nó chỉ đếm tiến đều từ lúc bật nguồn — nếu đồng hồ hệ thống (`CLOCK_REALTIME`) nhảy từ năm 1970 lên năm 2026 khi có NTP, bộ đếm 15s không bị báo mất kết nối giả.

**Câu 8: Tại sao chuyển logic tưới `AUTO` xuống ESP32 thay vì để Orange Pi tính toán rồi gửi lệnh bơm?**
- **Trả lời**: Nếu để Orange Pi chạy `AUTO` từ xa, khi Wi-Fi bị đứt đúng lúc máy bơm đang bật, ESP32 sẽ không nhận được lệnh tắt gây tràn nước hoặc cháy bơm. Khi ủy quyền `AUTO` xuống ESP32, node ESP32 tự đóng ngắt Relay theo cảm biến tại chỗ kèm **Dead-Man Switch** (`max_pump_sec=60`, `heartbeat_timeout_sec=15`); Orange Pi giữ vai trò giám sát, kiểm định cảm biến bất thường, lưu lịch sử và cho phép con người can thiệp `MANUAL` bất cứ lúc nào.

---

### Nhóm C — Cơ sở dữ liệu SQLite WAL & Bảo vệ thẻ nhớ Flash

**Câu 9: SQLite là file hay server? Khi chạy chế độ WAL có những file nào, và tại sao Web đọc đồng thời lúc `Database_manager.py` ghi không bị `database is locked`?**
- **Trả lời**:
  - SQLite là thư viện nhúng chạy trong tiến trình, không có server riêng; lưu thành **1 file nhị phân B-Tree** `/var/lib/ce224/sensor_data.db`. Khi bật `PRAGMA journal_mode=WAL`, có thêm file `-wal` (nhật ký ghi nối tiếp) và `-shm` (chỉ mục chia sẻ `mmap`).
  - Ở chế độ rollback journal mặc định, lúc ghi phải khóa cả người đọc. Còn ở chế độ **WAL**, Writer chỉ nối vào cuối file `-wal` trong khi nhiều Reader vẫn đọc bản chụp nhất quán đồng thời mà không chặn nhau (kèm `busy_timeout=5000`). Thực tế nhóm đã chạy stress test **200 luồng đọc WAL đồng thời** (`test_team_integration.py`) đạt **0 lỗi**.

**Câu 10: Nhóm nói bảo vệ thẻ nhớ Flash giảm >99% lượt ghi, vậy tại sao Web vẫn nhảy số cảm biến mỗi 2 giây?**
- **Trả lời**: Vì dữ liệu 2 giây đi qua **RAM `tmpfs`**, **0 byte ghi xuống Flash**:
  - `server_tcp.c:publish_live_state_tmpfs()` ghi ra `/run/ce224/live_state.json.tmp` rồi `rename()` nguyên tử sang `/run/ce224/live_state.json` (thư mục `/run` là `tmpfs` trên RAM).
  - File SQLite trên Flash (`/var/lib/ce224/sensor_data.db`) chỉ ghi `sensor_readings` **5 phút/lần** (`288` lượt/ngày so với `43,200` lượt/ngày → giảm **99.33%**) và chỉ ghi `watering_log` đúng lúc bơm đổi `ON ↔ OFF`.

**Câu 11: Tại sao `ce224-web.service` chỉ đọc SQLite nhưng trong systemd lại cấp `ReadWritePaths=/var/lib/ce224`?**
- **Trả lời**: Do đặc thù của SQLite chế độ WAL trên Linux: kể cả khi mở URI `?mode=ro`, thư viện SQLite vẫn cần ánh xạ `mmap(PROT_READ|PROT_WRITE)` lên file chỉ mục **`sensor_data.db-shm`** trong `/var/lib/ce224`. Nếu systemd chặn ghi thư mục này bằng `ReadOnlyPaths`, kernel sẽ báo lỗi `attempt to write a readonly database`. Vì vậy cấp `ReadWritePaths` ở mức OS cho `-shm`, còn việc khóa cứng không cho sửa bảng dữ liệu được chặn tuyệt đối bởi **5 lớp bảo vệ** trong `db_repo.py`.

**Câu 12: Chuyện gì xảy ra nếu nhà kính mất Internet khiến board khởi động về năm 1970, hoặc hệ thống chạy 2 năm làm đầy thẻ nhớ?**
- **Trả lời**:
  - **Chống rác mốc 1970**: `Database_manager.py:is_clock_valid()` chặn không `INSERT sensor_readings` nếu `year < 2026`. Đồng thời `install_board.sh` cài sẵn `fake-hwclock` + `systemd-timesyncd` và dự án có sẵn overlay `dts/ce224-ds3231-rtc.dts` cho module RTC pin cứng.
  - **Chống tràn thẻ nhớ (`ENOSPC`)**: Cứ mỗi 24 giờ, `DatabaseManager.run_maintenance()` tự động `DELETE` bản ghi cũ quá **90 ngày**, chạy `PRAGMA incremental_vacuum(64)` thu hồi trang đĩa trống, và `PRAGMA wal_checkpoint(TRUNCATE)` cắt gọn file `-wal`.

---

### Nhóm D — Phần cứng LCD SPI, Nút nhấn GPIO/evdev & LVGL

**Câu 13: Driver LCD qua `/dev/spidev3.0` có phải Zero-Copy không? Tại sao chọn 16 MHz + chunk 4096 B, và làm sao hết lỗi màn hình trắng sau reboot?**
- **Trả lời**:
  - **Không phải Zero-Copy**: Trong nhân Linux `drivers/spi/spidev.c`, lệnh `ioctl(SPI_IOC_MESSAGE)` luôn gọi `copy_from_user()` chép từ bộ nhớ ứng dụng vào kernel bounce buffer trước khi giao DMA phần cứng — đúng thuật ngữ là **Buffered/Chunked Userspace SPI Transfer**.
  - **Lý do 16 MHz / 4096 B**: Trên dây DuPont thực tế chưa có trở phối hợp trở kháng `33 Ω`, chạy `24 MHz` dễ bị dội sóng làm trượt bit lệnh gây màn trắng. Để mặc định an toàn `16 MHz / 4096 B / DC guard 15 µs` và mở cờ `--speed`/`--chunk` để nâng lên `24 MHz` khi có PCB.
  - **Sửa màn trắng sau reboot**: Trong `ili9341_dma.c:init_panel_hw()`, tuân thủ đúng datasheet ILI9341 §8.2.19: reset cứng → `SWRESET` → `SLPOUT` → nạp thanh ghi → **xóa đen sạch 153,600 B GRAM trước** → rồi mới gọi `REG_DISPON (0x29)` đúng **1 lần duy nhất**.

**Câu 14: Tại sao `ili9341_dma_flush_rect()` phải lật trục Y (`239 - y`) và gọi `__builtin_bswap16()`?**
- **Trả lời**:
  - Màn hình lắp ngang 320×240 với dây cáp 14-pin nằm bên trái khiến thứ tự hàng GRAM vật lý ngược chiều trục Y của LVGL, nên phải ánh xạ `phys_p = 239 - y` và chép ngược thứ tự hàng.
  - CPU ARM64 lưu màu RGB565 (16-bit) dạng **Little-Endian** (byte thấp ở địa chỉ thấp), trong khi chip ILI9341 yêu cầu nhận qua SPI dạng **Big-Endian** (byte cao gửi trước). `__builtin_bswap16()` biên dịch thẳng thành 1 lệnh phần cứng ARM64 (`REV16`) đổi byte cực nhanh để hiển thị đúng màu.

**Câu 15: 4 nút nhấn dùng Polling hay Interrupt? Làm sao Thread 2 tốn 0% CPU và thoát sạch khi dừng service? Khác nhau giữa `evdev` và `libgpiod v2`?**
- **Trả lời**:
  - Dùng **Hardware Edge Interrupt**, không polling vòng lặp tốn CPU. Thread 2 (`btn_irq.c:btn_irq_thread_fn`) gọi `poll(fds, 2, 1000)` để **ngủ hoàn toàn trong kernel (0% CPU)** chờ 2 file descriptor: `fds[0]` là nút nhấn và `fds[1]` là đầu đọc của `stop_pipe`.
  - Khi tắt chương trình, `btn_irq_deinit()` ghi 1 byte vào đầu ghi `stop_pipe[1]` đánh thức `poll()` thoát ngay lập tức rồi `pthread_join()` — không bao giờ phải chờ hết timeout hay kill cưỡng bức.
  - **So sánh 2 backend**: `evdev` (`/dev/input/eventX`) do driver kernel `gpio-keys` quản lý (chuẩn Linux Input Subsystem, cần nạp DT overlay `ce224-gpio-keys.dtbo`); còn `libgpiod v2` (`/dev/gpiochip0`) dùng trực tiếp character device GPIO v2 của kernel stock (có pull-up nội + 20 ms kernel debounce). Hỗ trợ cả hai giúp code chạy tốt trên mọi bản kernel.

---

### Nhóm E — Bảo mật, Web Flask & Systemd

**Câu 16: Nếu `ce224-db.service` chết hoặc bị treo, bấm nút tắt bơm khẩn cấp trên Web và LCD có chạy không?**
- **Trả lời**: **Hoạt động 100% với độ trễ ~1 ms**. Cả nút tắt bơm trên LCD (`ipc_client.c`) lẫn nút Dừng Khẩn Cấp trên Web (`app.py:api_emergency_stop`, đặc biệt **không bị giới hạn rate-limit**) đều đi thẳng vào `/run/ce224/ctrl.sock` của `ce224-tcp` (C11), hoàn toàn bỏ qua `Database_manager.py` và SQLite.

**Câu 17: Trình bày 5 lớp bảo vệ của tính năng SQL Explorer trên Web và các cơ chế bảo mật khác trong hệ thống?**
- **Trả lời**:
  - **5 lớp khóa cứng chỉ-đọc trong `web_flask/db_repo.py:execute_readonly_sql()`**:
    1. `_strip_single_statement()`: quét từng ký tự (có xử lý chuỗi `'...'`/`"..."`) chặn dấu `;` ở giữa (chặn stacked queries như `SELECT 1; DROP TABLE...`).
    2. Regex allowlist từ khóa mở đầu: chỉ chấp nhận `SELECT`, `WITH`, `EXPLAIN`, `PRAGMA`.
    3. Mở kết nối bằng URI `?mode=ro` + `PRAGMA query_only = ON`.
    4. `conn.set_authorizer(_readonly_authorizer)`: chặn mọi lệnh `INSERT/UPDATE/DELETE/DROP/ATTACH/PRAGMA ghi` ngay trong nhân C của SQLite.
    5. `conn.set_progress_handler(_progress_guard, 1000)`: ngắt cưỡng bức sau `50,000` lệnh máy ảo VM (chống câu `WITH RECURSIVE` vô hạn làm treo CPU), kèm cắt tối đa `500` dòng.
  - **Bảo mật khác**: Same-Origin CSRF check (`403`), Sliding-Window Rate Limiter (`429`), CSP không `unsafe-inline`, 0 `innerHTML` (chống XSS), CSV Formula Injection escaping (`= + - @`), Unix socket `SO_PEERCRED`, HMAC-SHA256 constant-time (`ce224_ct_hex_equal`).

**Câu 18: Giải thích `Type=notify` và `WatchdogSec=30` trong 4 file `systemd/*.service`. Chuyện gì xảy ra nếu 1 tiến trình bị deadlock?**
- **Trả lời**:
  - `Type=notify`: `systemd` chỉ coi service đã khởi động xong (để cho service phụ thuộc chạy tiếp) sau khi nhận gói `"READY=1"` qua `$NOTIFY_SOCKET` — đảm bảo `/dev/shm/ce224_shm` và `/run/ce224/ctrl.sock` đã thực sự sẵn sàng trước khi `ce224-hmi` và `ce224-web` chạy.
  - `WatchdogSec=30`: Cả 4 tiến trình đều gửi nhịp tim `"WATCHDOG=1"` mỗi **10 giây**. Nếu một tiến trình bị deadlock hoặc treo vòng lặp quá 30 giây, `systemd` sẽ tự động gửi tín hiệu khởi động lại (`Restart=always`, `RestartSec=2`), đảm bảo hệ thống tự phục hồi không cần con người rút nguồn.

### Nhóm F — Câu hỏi tình huống & thiết kế mở rộng

**Câu 19: Vì sao phải có mã kiểm lỗi `CRC32` cho file `/run/ce224/chart.bin` mặc dù đã ghi nguyên tử bằng `os.replace()`?**
- **Trả lời**: `os.replace()` bảo vệ khỏi lỗi *torn read* (đọc nửa cũ nửa mới) ở tầng hệ thống file, còn **IEEE 802.3 CRC32** (khớp 100% giữa `ce224_crc32()` trong C và `zlib.crc32()` trong Python) bảo vệ tính toàn vẹn dữ liệu đầu cuối (*end-to-end integrity*) — phát hiện ngay nếu file bị sửa sai định dạng, sai phiên bản ABI, hoặc hỏng bộ nhớ, ngăn LVGL vẽ rác hoặc tràn mảng.

**Câu 20: Tại sao trong `web_flask/db_repo.py` phải tự viết context manager `_open_readonly()` gọi `conn.close()` trong `finally:` thay vì dùng trực tiếp `with sqlite3.connect(...) as conn:`?**
- **Trả lời**: Trong thư viện chuẩn Python, `with sqlite3.connect(...) as conn:` **chỉ tự động `commit()` hoặc `rollback()` giao dịch chứ KHÔNG hề gọi `conn.close()`**! Nếu mở kết nối theo từng HTTP request mà không gọi `conn.close()`, tiến trình Web sẽ bị rò rỉ File Descriptor cho đến khi chạm giới hạn `EMFILE` và sập server. Nhóm đã dùng `@contextlib.contextmanager` đảm bảo `conn.close()` trong `finally:` và khóa kiểm thử tự động bằng cờ `python3 -W error::ResourceWarning`.

---

## 9. Kịch Bản Demo Trực Tiếp 5 Phút Trước Hội Đồng

| Phút | Nội dung trình diễn | Thao tác / Lệnh chạy trực tiếp trên Orange Pi | Điểm cộng hội đồng |
| :---: | :--- | :--- | :--- |
| **0:00 – 1:00** | **Chứng minh hệ thống chạy 4 service chuẩn non-root & 0 ghi Flash 2s** | `systemctl status ce224-tcp ce224-db ce224-hmi ce224-web --no-pager`<br>`df -T /run/ce224 /dev/shm`<br>`ss -tulnp \| grep -E '5000\|5007'` | Thấy rõ 4 service `active`, `User=ce224`, RAM `tmpfs`, `UDP:5000` & `TCP:5000` chạy song song. |
| **1:00 – 2:30** | **Demo đồng bộ 2 chiều ESP32 ↔ LCD 2.4" ↔ Web HMI (`:5000`)** | 1. Bấm nút thật `OK` → `Tưới Cây` trên LCD, chỉ màn Web cập nhật trạng thái bơm tức thì.<br>2. Bấm phím ảo `UP/DOWN/OK/ESC` trên Web để điều khiển menu LCD thật từ xa. | Chứng minh đồng bộ 2 chiều `< 5 ms` & 100% offline. |
| **2:30 – 3:30** | **Demo kịch bản Fail-Safe "Giết Database vẫn tắt được bơm"** | `sudo systemctl stop ce224-db.service`<br>Bấm **Dừng Khẩn Cấp** trên Web (hoặc nút `OK` trên LCD) → vẫn nhận **ACK ~1 ms**!<br>`sudo systemctl start ce224-db.service` | **Điểm nhấn ăn điểm tuyệt đối**: chứng minh tách biệt Safety Control Plane khỏi Python/SQLite. |
| **3:30 – 4:15** | **Demo Biểu đồ lịch sử & Bảo mật SQL Explorer 5 lớp** | Trên Tab 4 Web gõ `DROP TABLE sensor_readings;` → nhận ngay `403 FORBIDDEN_SQL`. Sau đó chọn preset thống kê theo ngày (`SELECT`) → ra bảng trong `< 5 ms` và bấm **Đẩy biểu đồ lên LCD**. | Chứng minh bảo mật sâu thực chất, không nói suông. |
| **4:15 – 5:00** | **Demo kiểm thử tự động & ABI C11** | `cd /opt/ce224 && make test` | Cho thấy unit test HMAC RFC 4231, Plausibility, ABI 128 B/600 B, CRC32 & 15 ca test Web đều PASS 100%. |
