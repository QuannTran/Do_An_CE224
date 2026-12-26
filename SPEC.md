# SPEC — Đặc Tả Kỹ Thuật Toàn Diện & Lộ Trình Đọc Mã Nguồn `Do_An_CE224`

> **Tài liệu đặc tả kỹ thuật chuẩn (Master Technical Specification)** cho toàn bộ kho mã nguồn **`Do_An_CE224`** — Hệ thống Giám sát & Tưới Cây Thông Minh 2 tầng (**ESP32-CH340** ↔ **Orange Pi Zero 3W**).
>
> **Mục tiêu của file này**: Giúp một kỹ sư hoàn toàn mới lần đầu mở repo có thể **đọc theo đúng thứ tự**, hiểu trọn vẹn kiến trúc, từng giao thức dây (wire protocol), hợp đồng nhị phân (binary ABI), lược đồ SQLite, máy trạng thái giao diện, bảo mật và **làm chủ code ngang bằng tác giả gốc**.

---

## Mục Lục

1. [Bản Đồ Kho Mã Nguồn: Code Đang Chạy vs Thư Mục Cũ (Legacy) vs File Tự Sinh](#1-bản-đồ-kho-mã-nguồn-code-đang-chạy-vs-thư-mục-cũ-legacy-vs-file-tự-sinh)
2. [Lộ Trình Đọc File Tối Ưu Nhất (47 File — 8 Giai Đoạn Từ Con Số 0)](#2-lộ-trình-đọc-file-tối-ưu-nhất-47-file--8-giai-đoạn-từ-con-số-0)
3. [Đặc Tả Kiến Trúc Hệ Thống Tổng Thể](#3-đặc-tả-kiến-trúc-hệ-thống-tổng-thể)
4. [Đặc Tả Phần Cứng & Ánh Xạ Chân (ESP32 + Orange Pi Zero 3W)](#4-đặc-tả-phần-cứng--ánh-xạ-chân-esp32--orange-pi-zero-3w)
5. [Đặc Tả Firmware ESP32 (`ESP32CH340/ESP_SIDE/`)](#5-đặc-tả-firmware-esp32-esp32ch340esp_side)
6. [Đặc Tả Giao Thức Mạng LAN (UDP Discovery, TCP Telemetry, JSON & HMAC-SHA256)](#6-đặc-tả-giao-thức-mạng-lan-udp-discovery-tcp-telemetry-json--hmac-sha256)
7. [Đặc Tả Hợp Đồng IPC Nhị Phân ABI v2 & Toàn Bộ 8 Nhóm Socket](#7-đặc-tả-hợp-đồng-ipc-nhị-phân-abi-v2--toàn-bộ-8-nhóm-socket)
8. [Đặc Tả Cơ Sở Dữ Liệu SQLite WAL & Chiến Lược Bảo Vệ Flash (`Database_manager.py`)](#8-đặc-tả-cơ-sở-dữ-liệu-sqlite-wal--chiến-lược-bảo-vệ-flash-database_managerpy)
9. [Đặc Tả Giao Diện HMI Cục Bộ LVGL v9.2.2 (`Orangepizero3w/hmi_lvgl/`)](#9-đặc-tả-giao-diện-hmi-cục-bộ-lvgl-v922-orangepizero3whmi_lvgl)
10. [Đặc Tả Web HMI Flask/Waitress & 14 REST API (`Orangepizero3w/web_flask/`)](#10-đặc-tả-web-hmi-flaskwaitress--14-rest-api-orangepizero3wweb_flask)
11. [Đặc Tả Linux BSP, Systemd CIS Hardening, Provisioning & CI/CD](#11-đặc-tả-linux-bsp-systemd-cis-hardening-provisioning--cicd)
12. [Các Điểm Lệch Thực Tế & Hạng Mục Cần Lưu Ý Khi Bảo Trì (Known Gaps)](#12-các-điểm-lệch-thực-tế--hạng-mục-cần-lưu-ý-khi-bảo-trì-known-gaps)

---

## 1. Bản Đồ Kho Mã Nguồn: Code Đang Chạy vs Thư Mục Cũ (Legacy) vs File Tự Sinh

> **ĐỌC MỤC NÀY TRƯỚC TIÊN** để không mất thời gian đọc nhầm code cũ từ phiên bản v1!

Repo `Do_An_CE224` trải qua 2 giai đoạn tiến hóa:
- **Phiên bản v1 (Legacy / Bản nháp lịch sử)**: Dự định dùng 3 bo mạch (`ESP32 → LicheeRV Nano → STM32F103C8T6`, mô tả trong [`Architect.md`](./Architect.md)).
- **Phiên bản v2 (Production thực tế đang chạy)**: Gộp LicheeRV Nano + STM32 thành duy nhất **Orange Pi Zero 3W** chạy 4 dịch vụ Linux độc lập, kết nối mạng LAN với **ESP32-CH340**.

| Thư mục / File | Trạng thái | Vai trò trong repo | Đã comment chi tiết? |
| :--- | :--- | :--- | :---: |
| **`ESP32CH340/ESP_SIDE/`** (8 file) | **ACTIVE (Production)** | Firmware Arduino/FreeRTOS chạy thật trên ESP32: đọc DHT22 & LM393, UDP Discovery 5000, TCP 5007, vòng tưới `AUTO`/`MANUAL` & điều khiển Relay bơm. | Có (toàn bộ 8 file) |
| **`Orangepizero3w/tcp/`** (6 file chính + test) | **ACTIVE (Production)** | Dịch vụ 1 (`ce224-tcp.service`): C11 Zero-Alloc Edge Gateway (`poll()`), UDP 5000, TCP 5007/8080, HMAC-SHA256, Plausibility, Single-Writer SHM 128 B, `ctrl.sock`, `live_state.json`. | Có (6 file sản phẩm) |
| **`Orangepizero3w/Database_manager.py`** | **ACTIVE (Production)** | Dịch vụ 2 (`ce224-db.service`): Single-Writer SQLite WAL (`5p/lần` + cạnh bơm), `db.sock`, đóng gói `chart.bin` 600 B + CRC32, bảo trì Retention 90 ngày. | Có |
| **`Orangepizero3w/hmi_lvgl/`** (10 file chính) | **ACTIVE (Production)** | Dịch vụ 3 (`ce224-hmi.service`): C11 + LVGL v9.2.2, 10 màn hình Tiếng Việt, SPI LCD ILI9341/ILI9342, Dual-Backend nút nhấn (`evdev` + `libgpiod v2`), IPC client. | Có (10 file sản phẩm) |
| **`Orangepizero3w/web_flask/`** (11 file chính) | **ACTIVE (Production)** | Dịch vụ 4 (`ce224-web.service`): Waitress WSGI + Flask 14 routes + SQLite RO 5 lớp + Frontend Offline SVG (0 CDN, 0 `innerHTML`). | Có (toàn bộ 11 file) |
| **`Orangepizero3w/dts/`**, **`systemd/`**, **`deploy/`** (11 file) | **ACTIVE (Infra/BSP)** | 3 Device Tree Overlays A733, 4 unit systemd chuẩn CIS Hardening, udev rules, tmpfiles.d, script provisioning & CI/CD auto-rollback. | Có (toàn bộ 11 file) |
| **`.github/workflows/ce224-ci-cd.yml`**, **`Makefile`s**, **`*test*.py`**, **`ili9341_demo/`**, **`tools/gen_vn_font.c`** | **ACTIVE (Build/Test/Tool)** | Kiểm thử tự động 6 tầng, công cụ bring-up LCD độc lập và công cụ sinh font Tiếng Việt từ FreeType2. | Giữ nguyên gọn sạch |
| **`Hardware/ESP32/Schematic_*.png`** | **REFERENCE (Phần cứng)** | Sơ đồ nguyên lý đấu nối mạch ESP32-CH340 + DHT22 + LM393 + Relay bơm. | Ảnh nhị phân |
| **`Orangepizero3w/hmi_lvgl/ui/ui_font_vn_*.c`**, **`lv_conf.h`**, **`sun60i-a733-orangepi-zero3w.dts`** | **GENERATED / VENDOR** | File sinh tự động bằng `gen_vn_font.c`, template cấu hình LVGL, và DTS decompile gốc 10,368 dòng của bo mạch. | Không chèn comment tay |
| **`LicheeRV_Nano/`**, **`ESP32CH340/tcp_truyen_nhan/`**, **`ESP32CH340/irrigation_logic/`**, **`Architect.md`**, **`note_sensor.txt`** | **LEGACY / ARCHIVE** | Bản nháp v1 ban đầu (một số file trong `LicheeRV_Nano/` còn lỗi cú pháp dở dang). **KHÔNG biên dịch hay chạy trong bản v2.** | Giữ nguyên làm tư liệu |

---

## 2. Lộ Trình Đọc File Tối Ưu Nhất (47 File — 8 Giai Đoạn Từ Con Số 0)

> **Nguyên tắc đọc code nhanh nhất**: Đọc **từ Hợp đồng Dữ liệu (Header/Schema) → Nguồn phát dữ liệu (ESP32) → Bộ định tuyến trung tâm (TCP Gateway) → Lưu trữ (Database) → Các đầu hiển thị (LCD HMI → Web HMI) → Hạ tầng triển khai (DTS/Systemd/Deploy)**.
> Ở mỗi file sản phẩm bên dưới, **từng hàm và từng dòng lệnh quan trọng đều đã được chú thích tiếng Việt chi tiết** trực tiếp trong mã nguồn.

```mermaid
flowchart LR
    G1["Giai doan 1\nHop dong ABI\n(1 file)"]
    G2["Giai doan 2\nFirmware ESP32\n(8 file)"]
    G3["Giai doan 3\nTCP Gateway C11\n(6 file)"]
    G4["Giai doan 4\nSQLite & Chart\n(1 file)"]
    G5["Giai doan 5\nHMI Drivers & Main\n(6 file)"]
    G6["Giai doan 6\nHMI 10 Man Hinh\n(3 file)"]
    G7["Giai doan 7\nWeb Backend + UI\n(11 file)"]
    G8["Giai doan 8\nBSP, Systemd & CD\n(11 file)"]

    G1 --> G2 --> G3 --> G4 --> G5 --> G6 --> G7 --> G8
```

### Giai đoạn 1 — Nắm "Ngôn Ngữ Chung" Của Toàn Hệ Thống (Đọc đầu tiên!)
| Thứ tự | Đường dẫn file | Đọc file này để hiểu cái gì? |
| :---: | :--- | :--- |
| **01** | [`Orangepizero3w/hmi_lvgl/inc/ce224_ipc.h`](./Orangepizero3w/hmi_lvgl/inc/ce224_ipc.h) | **File quan trọng nhất repo**: định nghĩa toàn bộ đường dẫn `/run/ce224/*`, `/dev/shm/ce224_shm`, struct 128 B Seqlock (`ce224_shm_t`), struct 600 B biểu đồ (`ce224_chart_blob_t`), cờ lỗi `CE224_FLAG_*`, `ce224_crc32()` và `_Static_assert`. |

### Giai đoạn 2 — Đọc Tầng Cảm Biến & Chấp Hành (ESP32-CH340)
| Thứ tự | Đường dẫn file | Đọc file này để hiểu cái gì? |
| :---: | :--- | :--- |
| **02** | [`ESP32CH340/ESP_SIDE/secrets.h`](./ESP32CH340/ESP_SIDE/secrets.h) | Cấu hình `WIFI_SSID` / `WIFI_PASS` kết nối LAN/Hotspot. |
| **03** | [`ESP32CH340/ESP_SIDE/dht22_sensor.h`](./ESP32CH340/ESP_SIDE/dht22_sensor.h) | Giao diện đọc nhiệt độ & độ ẩm không khí DHT22 (mã lỗi `DHT_OK/TIMEOUT/CHECKSUM/TOO_FAST`). |
| **04** | [`ESP32CH340/ESP_SIDE/dht22_sensor.cpp`](./ESP32CH340/ESP_SIDE/dht22_sensor.cpp) | Giao thức 1-Wire bit-banging (`noInterrupts()`, đo xung 26–70 µs, giải mã 40 bit & checksum). |
| **05** | [`ESP32CH340/ESP_SIDE/lm393_soil_sensor.h`](./ESP32CH340/ESP_SIDE/lm393_soil_sensor.h) | Giao diện cảm biến độ ẩm đất Analog LM393 (hiệu chuẩn khô `3200` / ướt `1200`). |
| **06** | [`ESP32CH340/ESP_SIDE/lm393_soil_sensor.cpp`](./ESP32CH340/ESP_SIDE/lm393_soil_sensor.cpp) | Lấy mẫu trung bình 15 lần khử nhiễu ADC & nội suy nghịch đảo ra `%` (`0..100%`). |
| **07** | [`ESP32CH340/ESP_SIDE/client_protocol.h`](./ESP32CH340/ESP_SIDE/client_protocol.h) | Hằng số `BROADCAST_ADDR`, `UDP_PORT=5000`, `TCP_PORT=5007` và API mạng ESP32. |
| **08** | [`ESP32CH340/ESP_SIDE/client_protocol.cpp`](./ESP32CH340/ESP_SIDE/client_protocol.cpp) | Cơ chế tìm IP Orange Pi bằng **2 task FreeRTOS** (`UDP_SEND` bắn `HELLO_RX` + `UDP_RECV` đón `HELLO_ACK`) + TCP non-blocking client. |
| **09** | [`ESP32CH340/ESP_SIDE/ESP_SIDE.ino`](./ESP32CH340/ESP_SIDE/ESP_SIDE.ino) | Chương trình chính ESP32: `setup()` tìm server & nối TCP, `loop()` mỗi 2s đọc cảm biến, chạy tưới `AUTO` (`40%`/`70%`) hoặc `MANUAL`, gửi/nhận JSON. |

### Giai đoạn 3 — Đọc Trái Tim Định Tuyến Thời Gian Thực (`ce224-tcp.service`)
| Thứ tự | Đường dẫn file | Đọc file này để hiểu cái gì? |
| :---: | :--- | :--- |
| **10** | [`Orangepizero3w/tcp/sensor_diag.h`](./Orangepizero3w/tcp/sensor_diag.h) | Struct mẫu cảm biến và kết quả kiểm định `ce224_diag_result_t`. |
| **11** | [`Orangepizero3w/tcp/sensor_diag.c`](./Orangepizero3w/tcp/sensor_diag.c) | Kiểm định tính hợp lệ vật lý (NaN/Inf, biên nhiệt/ẩm, tuột dây `<=0.1%`/`>=99.9%`) & phân loại biểu cảm khuôn mặt. |
| **12** | [`Orangepizero3w/tcp/ce224_hmac.h`](./Orangepizero3w/tcp/ce224_hmac.h) | Khai báo SHA-256, HMAC-SHA256 và so sánh hằng thời gian. |
| **13** | [`Orangepizero3w/tcp/ce224_hmac.c`](./Orangepizero3w/tcp/ce224_hmac.c) | Cài đặt thuần C11 FIPS 180-4 / 198-1 (0 `malloc`), xóa khóa khỏi stack & `ce224_ct_hex_equal()`. |
| **14** | [`Orangepizero3w/tcp/jsmn.h`](./Orangepizero3w/tcp/jsmn.h) | Thư viện tách token JSON zero-allocation trên stack (`jsmntok_t toks[64]`). |
| **15** | [`Orangepizero3w/tcp/server_tcp.c`](./Orangepizero3w/tcp/server_tcp.c) | **Lõi trung tâm của Orange Pi**: vòng lặp `poll()` đơn luồng, UDP 5000, TCP 5007/8080 Keep-Alive, tách khung TCP `extract_next_frame_buf()`, Single-Writer SHM (`STLR`), ghi nguyên tử `live_state.json`, kênh điều khiển `ctrl.sock` (`SO_PEERCRED`), quét timeout 15s/30s. |

### Giai đoạn 4 — Đọc Tầng Lưu Trữ Lịch Sử & Sinh Biểu Đồ (`ce224-db.service`)
| Thứ tự | Đường dẫn file | Đọc file này để hiểu cái gì? |
| :---: | :--- | :--- |
| **16** | [`Orangepizero3w/Database_manager.py`](./Orangepizero3w/Database_manager.py) | Single-Writer SQLite WAL (`sensor_readings` 5 phút/lần, chặn năm `< 2026`, `watering_log` theo cạnh bơm), event loop `selectors` trên `db.sock`, đóng gói `chart.bin` 600 B + CRC32 + `os.replace()`, dọn dữ liệu quá 90 ngày mỗi 24h. |

### Giai đoạn 5 — Đọc Tầng Driver Phần Cứng & Vòng Lặp Chính LCD (`ce224-hmi.service`)
| Thứ tự | Đường dẫn file | Đọc file này để hiểu cái gì? |
| :---: | :--- | :--- |
| **17** | [`Orangepizero3w/hmi_lvgl/inc/btn_irq.h`](./Orangepizero3w/hmi_lvgl/inc/btn_irq.h) | Struct cấu hình & sự kiện 4 nút nhấn `UP/DOWN/OK/ESC`. |
| **18** | [`Orangepizero3w/hmi_lvgl/src/btn_irq.c`](./Orangepizero3w/hmi_lvgl/src/btn_irq.c) | Thread 2 ngủ 0% CPU trên `poll()`, Dual-Backend `evdev` + `libgpiod v2`, `stop_pipe` thoát sạch, ring buffer tĩnh `32` phần tử có mutex. |
| **19** | [`Orangepizero3w/hmi_lvgl/inc/ili9341_dma.h`](./Orangepizero3w/hmi_lvgl/inc/ili9341_dma.h) | Cấu hình & thống kê hiệu năng driver màn hình SPI 320×240 RGB565. |
| **20** | [`Orangepizero3w/hmi_lvgl/src/ili9341_dma.c`](./Orangepizero3w/hmi_lvgl/src/ili9341_dma.c) | Khởi tạo ILI9341 chuẩn datasheet (xóa đen GRAM rồi `REG_DISPON` 1 lần), xoay tọa độ `239 - y`, đảo byte `__builtin_bswap16`, chia chunk `4096 B` qua `ioctl(SPI_IOC_MESSAGE)`. |
| **21** | [`Orangepizero3w/hmi_lvgl/src/ipc_client.c`](./Orangepizero3w/hmi_lvgl/src/ipc_client.c) | Reader SHM `O_RDONLY` (`LDAR`) + tự re-attach khi đổi `st_ino`, đọc `chart.bin` kiểm tra CRC32, gọi thẳng `ctrl.sock`/`db.sock`, poll hộp thư `hmi.sock`. |
| **22** | [`Orangepizero3w/hmi_lvgl/src/main.c`](./Orangepizero3w/hmi_lvgl/src/main.c) | Nhạc trưởng HMI: đọc cờ CLI, benchmark SPI `--bench`, khởi tạo LVGL partial render, vòng lặp 5 ms rút nút & IPC, Watchdog systemd. |

### Giai đoạn 6 — Đọc Giao Diện & Máy Trạng Thái 10 Màn Hình LVGL
| Thứ tự | Đường dẫn file | Đọc file này để hiểu cái gì? |
| :---: | :--- | :--- |
| **23** | [`Orangepizero3w/hmi_lvgl/ui/ui_theme.h`](./Orangepizero3w/hmi_lvgl/ui/ui_theme.h) | Toàn bộ Design Tokens LCD: màu sắc, cỡ font VN 14/18/22, tọa độ layout 320×240. |
| **24** | [`Orangepizero3w/hmi_lvgl/ui/ui_screens.h`](./Orangepizero3w/hmi_lvgl/ui/ui_screens.h) | Enum 10 trạng thái màn hình (`UI_STATE_IDLE` → `UI_STATE_WATERING_CONTROL`) và 5 hàm API. |
| **25** | [`Orangepizero3w/hmi_lvgl/ui/ui_screens.c`](./Orangepizero3w/hmi_lvgl/ui/ui_screens.c) | Dựng sẵn 10 màn hình tĩnh 1 lần lúc boot, máy trạng thái điều hướng nút bấm, hiển thị khuôn mặt cảnh báo `FACE_FAULT` khi lỗi/mất ESP32 > 15s, vẽ `lv_chart`. |

### Giai đoạn 7 — Đọc Toàn Bộ Web HMI (`ce224-web.service`: Backend → Frontend)
| Thứ tự | Đường dẫn file | Đọc file này để hiểu cái gì? |
| :---: | :--- | :--- |
| **26** | [`Orangepizero3w/web_flask/config.py`](./Orangepizero3w/web_flask/config.py) | `WebConfig` dataclass bất biến đọc từ biến môi trường `CE224_*`. |
| **27** | [`Orangepizero3w/web_flask/ipc_bridge.py`](./Orangepizero3w/web_flask/ipc_bridge.py) | Đọc `live_state.json` (tính `stale > 15s`), gửi lệnh điều khiển tới `ctrl.sock` (đo `latency_ms`), bơm phím ảo vào `hmi.sock`, đồng bộ biểu đồ LCD qua `db.sock`. |
| **28** | [`Orangepizero3w/web_flask/db_repo.py`](./Orangepizero3w/web_flask/db_repo.py) | Kho đọc SQLite WAL chỉ-đọc (`_open_readonly` đóng conn trong `finally`), bucket downsampling, chống CSV Formula Injection, **5 lớp bảo vệ Read-Only SQL Explorer**. |
| **29** | [`Orangepizero3w/web_flask/app.py`](./Orangepizero3w/web_flask/app.py) | Flask App Factory: CSP, Same-Origin CSRF, Sliding-Window Rate Limiter, 14 routes (đặc biệt E-Stop bỏ qua rate limit). |
| **30** | [`Orangepizero3w/web_flask/run_server.py`](./Orangepizero3w/web_flask/run_server.py) | Waitress WSGI 4 worker threads cổng `5000` + luồng Watchdog 10s cho `systemd`. |
| **31** | [`Orangepizero3w/web_flask/templates/index.html`](./Orangepizero3w/web_flask/templates/index.html) | Khung HTML5 4 tab (100% SVG nội bộ, 0 CDN, ánh xạ `id`/`data-*` với JS). |
| **32** | [`Orangepizero3w/web_flask/static/css/tokens.css`](./Orangepizero3w/web_flask/static/css/tokens.css) | Hệ thống Design Tokens 3 lớp Dark/Light đạt tương phản WCAG AA. |
| **33** | [`Orangepizero3w/web_flask/static/css/app.css`](./Orangepizero3w/web_flask/static/css/app.css) | Style component, `[hidden] { display: none !important; }`, responsive 375px → 1440px. |
| **34** | [`Orangepizero3w/web_flask/static/js/api.js`](./Orangepizero3w/web_flask/static/js/api.js) | Client `fetch()` mỏng có `AbortController` timeout 6s, `same-origin`, bọc 12 hàm API. |
| **35** | [`Orangepizero3w/web_flask/static/js/chart.js`](./Orangepizero3w/web_flask/static/js/chart.js) | Bộ vẽ biểu đồ SVG thuần offline: 1 hoặc 3 đường, đường ngưỡng `30%`/`35°C`, Zoom & Crosshair. |
| **36** | [`Orangepizero3w/web_flask/static/js/app.js`](./Orangepizero3w/web_flask/static/js/app.js) | Controller giao diện chính: polling 2s tự dừng khi ẩn tab, đồng bộ UI, tạo bảng DOM bằng `textContent` (0 `innerHTML` chống XSS), SQL Explorer presets. |

### Giai đoạn 8 — Đọc Tầng Linux BSP, Systemd & Quy Trình Deploy
| Thứ tự | Đường dẫn file | Đọc file này để hiểu cái gì? |
| :---: | :--- | :--- |
| **37–39** | [`dts/ce224-gpio-keys.dts`](./Orangepizero3w/dts/ce224-gpio-keys.dts), [`dts/ce224-ds3231-rtc.dts`](./Orangepizero3w/dts/ce224-ds3231-rtc.dts), [`dts/ce224-panel-ili9342.dts`](./Orangepizero3w/dts/ce224-panel-ili9342.dts) | 3 Device Tree Overlays cho Allwinner A733 (`&pio`, `&twi0`, `&spi3`). |
| **40–41** | [`deploy/99-ce224.rules`](./Orangepizero3w/deploy/99-ce224.rules), [`deploy/ce224-tmpfiles.conf`](./Orangepizero3w/deploy/ce224-tmpfiles.conf) | Phân quyền thiết bị `/dev/spidev3.0`, `/dev/gpiochip*` cho user `ce224` & tự tạo `/run/ce224`, `/var/lib/ce224` lúc boot. |
| **42–45** | [`systemd/ce224-tcp.service`](./Orangepizero3w/systemd/ce224-tcp.service), [`ce224-db.service`](./Orangepizero3w/systemd/ce224-db.service), [`ce224-hmi.service`](./Orangepizero3w/systemd/ce224-hmi.service), [`ce224-web.service`](./Orangepizero3w/systemd/ce224-web.service) | Thứ tự khởi động, CIS Hardening, `DevicePolicy=closed`, `MemoryMax`, `WatchdogSec=30`. |
| **46–47** | [`deploy/install_board.sh`](./Orangepizero3w/deploy/install_board.sh), [`deploy/deploy_board.sh`](./Orangepizero3w/deploy/deploy_board.sh) | Script cài board 1 lần (7 bước) và script CI/CD `rsync` + build ARM64 + Smoke Test + Auto-Rollback. |

---

## 3. Đặc Tả Kiến Trúc Hệ Thống Tổng Thể

```mermaid
flowchart TB
    subgraph NODE["Tang 1: Node Cam Bien & Chap Hanh (ESP32-CH340)"]
        E_SENS["DHT22 (GPIO33)\nLM393 Soil (GPIO32)"]
        E_FSM["Vong lap 2s (ESP_SIDE.ino)\nAUTO (40%/70%) hoac MANUAL"]
        E_PUMP["Relay May Bom (GPIO4)"]
        E_NET["client_protocol.cpp\nUDP Broadcast 5000 + TCP Client 5007"]
        E_SENS --> E_FSM --> E_PUMP
        E_FSM <--> E_NET
    end

    subgraph OPI["Tang 2: Edge Gateway & HMI (Orange Pi Zero 3W - User=ce224)"]
        S_TCP["1. ce224-tcp.service (C11)\nUDP:5000 | TCP:5007,8080 | ctrl.sock\nSingle-Writer SHM & live_state.json"]
        S_DB["2. ce224-db.service (Python)\ndb.sock -> SQLite WAL (5p/lan)\nchart.bin (600B + CRC32)"]
        S_HMI["3. ce224-hmi.service (C11)\nLVGL v9.2.2 (10 man hinh)\nSPI LCD + IRQ 4 nut + hmi.sock"]
        S_WEB["4. ce224-web.service (Python)\nWaitress :5000 + Flask 14 API\nOffline SVG + SQLite RO 5 lop"]

        subgraph RAM["RAM tmpfs (0 Hao Mon Flash)"]
            SHM["/dev/shm/ce224_shm (128B)"]
            LIVE["/run/ce224/live_state.json"]
            CHART["/run/ce224/chart.bin (600B)"]
            SOCKS["ctrl.sock | db.sock | hmi.sock"]
        end

        DISK[("Flash (/var/lib/ce224/)\nsensor_data.db + -wal + -shm")]
    end

    LCD["LCD 2.4 inch 320x240\n+ 4 Nut Vat Ly"]
    BROWSER["Trinh Duyet LAN\nhttp://IP-OPI:5000"]

    E_NET <-->|"UDP:5000 HELLO_RX/ACK\nTCP:5007 JSON 2s"| S_TCP
    S_TCP --> SHM
    S_TCP --> LIVE
    S_TCP <--> SOCKS
    S_DB <--> SOCKS
    S_DB --> CHART
    S_DB <-->|"Ghi duy nhat"| DISK
    SHM --> S_HMI
    CHART --> S_HMI
    SOCKS <--> S_HMI
    S_HMI <--> LCD
    LIVE --> S_WEB
    SOCKS <--> S_WEB
    DISK -->|"Chi doc ?mode=ro"| S_WEB
    S_WEB <--> BROWSER
```

### 5 Bất Biến Kiến Trúc Bắt Buộc Bảo Toàn Khi Chỉnh Sửa Code
1. **Single-Writer SHM**: Chỉ `ce224_tcp_server` ghi `/dev/shm/ce224_shm` (C11 `memory_order_release`); `ce224_hmi` chỉ mở `O_RDONLY` (`memory_order_acquire`) và tự phát hiện đổi `st_ino`.
2. **Tách Đường Điều Khiển An Toàn (Safety Control Plane)**: Lệnh bơm (`SET_MOTOR`/`SET_MODE`/E-Stop) đi thẳng tới `/run/ce224/ctrl.sock` (< 1–50 ms), **tuyệt đối không đi qua Python DB / SQLite**.
3. **Zero 2s Flash Wear**: Trạng thái 2s nằm hoàn toàn trên RAM `tmpfs` (`/run/ce224/live_state.json`); SQLite Flash chỉ ghi `sensor_readings` 5 phút/lần (~288 lượt/ngày, giảm **99.33%**) và chỉ ghi `watering_log` khi đổi trạng thái bơm.
4. **Zero Dynamic Allocation trên C11**: Cả `ce224_tcp_server` và ứng dụng `ce224_hmi` không dùng `malloc`/`calloc`/`realloc`/`free`; biên dịch với `-std=c11 -Wall -Wextra -Werror -Wconversion -Wshadow -fstack-protector-strong`.
5. **100% Offline & Phòng Thủ Chiều Sâu**: Không phụ thuộc Internet/CDN; chạy dưới `User=ce224` với CIS Systemd sandboxing, `SO_PEERCRED`, HMAC-SHA256, CSRF/CSP và 5 lớp chặn ghi SQLite trên Web.

---

## 4. Đặc Tả Phần Cứng & Ánh Xạ Chân (ESP32 + Orange Pi Zero 3W)

### 4.1. Khối ESP32-CH340 (theo [`ESP_SIDE.ino`](./ESP32CH340/ESP_SIDE/ESP_SIDE.ino) & [`Schematic`](./Hardware/ESP32/Schematic_ch340_tuoi_cay_2026-11-29.png))
| Ngoại vi | Chân ESP32 | Chế độ | Ghi chú kỹ thuật |
| :--- | :--- | :--- | :--- |
| Cảm biến độ ẩm đất **LM393 (AO)** | `GPIO 32` | Analog Input (ADC 12-bit `0..4095`) | Hiệu chuẩn mặc định: khô `3200` → `0%`, ướt `1200` → `100%`, trung bình `15` mẫu (`delay 2 ms`). |
| Cảm biến **DHT22 (DATA)** | `GPIO 33` | Digital 1-Wire (`INPUT_PULLUP`) | Tần số lấy mẫu tối đa `0.5 Hz` (tối thiểu `2000 ms`/lần), khóa ngắt lúc đọc 40 bit. |
| **Relay / MOSFET Máy bơm** | `GPIO 4` | Digital Output (`LOW` khi boot) | `HIGH` = bật bơm, `LOW` = tắt bơm. |

### 4.2. Khối Orange Pi Zero 3W (Allwinner A733 / `sun60iw2` — Header 40-Pin)
> **Cảnh báo phần cứng**: Bank `PC0..PC16` (GPIO `64..80`) nối trực tiếp eMMC nội bộ — tuyệt đối không sử dụng. Công thức chân trên `/dev/gpiochip0` (352 lines): `GPIO = bank * 32 + pin` (`PD=3`, `PE=4`).

| Ngoại vi | Pin 40-pin | Chân SoC | Số GPIO | Device Linux |
| :--- | :---: | :---: | :---: | :--- |
| LCD SPI3 `MOSI / SCK / CS0` | `19 / 23 / 24` | `PE2 / PE1 / PE0` | `130 / 129 / 128` | `/dev/spidev3.0` (`16 MHz` pixel, `2 MHz` cmd, chunk `4096 B`) |
| LCD `DC` / `RESET` | `15 / 22` | `PE11 / PD0` | `139 / 96` | `/dev/gpiochip0` (`libgpiod v2` Output) |
| Nút `UP / DOWN / OK / ESC` | `32 / 36 / 33 / 37` | `PD1 / PD2 / PD3 / PD4` | `97 / 98 / 99 / 100` | `libgpiod v2` IRQ (Pull-Up, Active-Low, 20ms debounce) hoặc `/dev/input/ce224-keys` |
| RTC DS3231 (tùy chọn) | `3 / 5` | `SDA.0 / SCL.0` (`&twi0`) | `35 / 34` | I2C địa chỉ `0x68` ([`dts/ce224-ds3231-rtc.dts`](./Orangepizero3w/dts/ce224-ds3231-rtc.dts)) |

---

## 5. Đặc Tả Firmware ESP32 (`ESP32CH340/ESP_SIDE/`)

1. **Khởi tạo (`setup()`)**:
   - Đặt `PUMP_PIN = LOW` an toàn lúc khởi động, gọi `SoilSens.begin()` & `DHT22.begin()`.
   - Kết nối Wi-Fi theo `secrets.h`.
   - Chạy vòng lặp `find_server(serverIP)` (tạo 2 task FreeRTOS `UDP_SEND` phát `"HELLO_RX"` mỗi `1s` tới `255.255.255.255:5000` và `UDP_RECV` chờ `"HELLO_ACK"` trong tối đa `15s`) → nhận được IP thật của Orange Pi qua `xQueueReceive()`.
   - Gọi `tcp_client_setup(serverIP)` mở socket TCP tới cổng `5007` và bật chế độ `O_NONBLOCK` (`fcntl`).
2. **Vòng lặp chính (`loop()`, chu kỳ `2000 ms`)**:
   - Đọc `DHT22.read()` (chỉ cập nhật khi `DHT_OK`, bỏ qua cảnh báo `DHT_ERR_TOO_FAST`) và `SoilSens.readPercentage()`.
   - Điều khiển máy bơm theo chế độ `ACT.mode`:
     - **`AUTO` (mặc định khi boot)**: Trễ (Hysteresis) — bật bơm khi `soil_moisture < 40.0%`, chỉ tắt khi `soil_moisture >= 70.0%` (tránh bật/tắt rơ-le liên tục quanh ngưỡng).
     - **`MANUAL`**: Làm đúng theo cờ `ACT.is_pump` nhận từ Orange Pi.
   - Đóng gói JSON bằng `ArduinoJson` (`build_json()`) và gửi qua `tcp_send()`.
   - Đọc phản hồi không chặn bằng `tcp_recv()`; nếu có dữ liệu thì gọi `parse_json()` cập nhật `ACT.mode` (`"AUTO"`/`"MANUAL"`) và `ACT.is_pump`.

---

## 6. Đặc Tả Giao Thức Mạng LAN (UDP Discovery, TCP Telemetry, JSON & HMAC-SHA256)

### 6.1. UDP Discovery (`UDP:5000`)
- **ESP32 → Broadcast `255.255.255.255:5000`**: `"HELLO_RX"` (lặp mỗi 1 giây, timeout 15 giây).
- **Orange Pi (`server_tcp.c:handle_udp_discovery`) → Unicast về IP:port của ESP32**: `"HELLO_ACK"`.

### 6.2. TCP Telemetry & Control (`TCP:5007` chính, `TCP:8080` tương thích cũ)
- **Tách khung (Framing)**: `server_tcp.c:extract_next_frame_buf()` đếm độ sâu ngoặc `{`/`}` (bỏ qua ngoặc trong chuỗi `"..."`), xử lý an toàn dính gói / rách gói kể cả khi không có `\n`.
- **Uplink (ESP32 → Orange Pi, mỗi 2s)**:
  ```json
  {"device":"E25","temperature":26.5,"humidity":61.0,"soil_moisture":48.0,"timestamp":12000}
  ```
  - Hỗ trợ cả cấu trúc phẳng lẫn lồng `"sensors": {...}`, bí danh `temperature`/`temp`, `air_humidity`/`humidity`/`hum`, `soil_humidity`/`soil_moisture`/`soil`, tùy chọn `"pump"`/`"motor_state"`, `"persist"`, và `"hmac"`.
- **Xác thực HMAC-SHA256 (`ce224_hmac.c`)**:
  - Chuỗi chuẩn hóa: `"<device>|<temp:.2f>|<hum:.2f>|<soil:.2f>|<timestamp>"`.
  - Khóa bí mật PSK: đọc từ biến môi trường `CE224_PSK` hoặc `/etc/ce224/psk.key` (`0640`).
  - `CE224_AUTH_MODE=compat` (mặc định): kiểm tra nếu gói có `"hmac"`, vẫn cho qua gói chưa ký (log cảnh báo 1 lần/client). `strict`: từ chối mọi gói thiếu hoặc sai chữ ký.
- **Downlink phản hồi & Push tức thì (Orange Pi → ESP32)**:
  ```json
  {"pump":0,"mode":"MANUAL","auto_mode":0,"sensor_ok":1,"max_pump_sec":60,"heartbeat_timeout_sec":15,"interval":2,"face":1,"msg":"Manual mode: pump OFF by user."}
  ```
  Khi có lệnh từ `ctrl.sock`, `push_json_to_all_esp32()` đẩy ngay `{"cmd":"SET_MODE"|"SET_MOTOR",...}\n` xuống tất cả slot ESP32 đang kết nối.

### 6.3. Kiểm định cảm biến (`sensor_diag.c`) & Biểu cảm khuôn mặt
| Điều kiện | `valid` | `fault_code` | `face_state` | Ý nghĩa |
| :--- | :---: | :---: | :---: | :--- |
| `NaN` / `Inf` trên bất kỳ kênh nào | `false` | `1` (`NAN_INF`) | `4` (`FACE_FAULT`) | Lỗi đọc cảm biến |
| `temperature < -10` hoặc `> 80` °C | `false` | `2` (`TEMP_RANGE`) | `4` (`FACE_FAULT`) | Lỗi DHT22 (Temp) |
| `air_humidity < 0` hoặc `> 100` % | `false` | `3` (`HUM_RANGE`) | `4` (`FACE_FAULT`) | Lỗi DHT22 (Hum) |
| `soil_humidity < 0` hoặc `> 100` % | `false` | `4` (`SOIL_RANGE`) | `4` (`FACE_FAULT`) | Ngoài dải vật lý |
| `soil_humidity <= 0.1` hoặc `>= 99.9` % | `false` | `5` (`SOIL_OPEN`) | `4` (`FACE_FAULT`) | Nghi tuột dây / chập cảm biến đất |
| Mất gói ESP32 `> 15s` (`CLOCK_MONOTONIC`) | — | `6` (`ESP_OFFLINE`) | `4` (`FACE_FAULT`) | Mất kết nối ESP32 |
| Hợp lệ & `temperature > 35°C` | `true` | `0` (`NONE`) | `3` (`FACE_HOT`) | Trời nóng |
| Hợp lệ & `soil_humidity < 30%` | `true` | `0` (`NONE`) | `0` (`FACE_SAD`) | Cây khát nước |
| Hợp lệ & `soil_humidity > 60%` | `true` | `0` (`NONE`) | `2` (`FACE_HAPPY`) | Đủ nước |
| Hợp lệ & còn lại (`30..60%`) | `true` | `0` (`NONE`) | `1` (`FACE_NORMAL`) | Bình thường |

---

## 7. Đặc Tả Hợp Đồng IPC Nhị Phân ABI v2 & Toàn Bộ 8 Nhóm Socket

### 7.1. Bố cục nhị phân `ce224_shm_t` (`/dev/shm/ce224_shm` — đúng `128 B`, mode `0640`)
Khớp Python `struct.Struct("<6I 3f 3I 2Q 2I 24s 32s")`:
- `0..3`: `_Atomic uint32_t seq` (Chẵn = ổn định, Lẻ = `ce224_tcp_server` đang ghi; `STLR`/`LDAR` trên ARM64).
- `4..7`: `uint32_t reserved0` (căn lề 8-byte tường minh, 0 padding ẩn).
- `8..23`: `magic=0x43453234 ("CE24")`, `version=2`, `sensor_flags` (`bit0=VALID, bit1=FAULT, bit2=ESP_CONNECTED, bit3=CLOCK_VALID`), `fault_code`.
- `24..47`: `float temperature, air_humidity, soil_humidity`; `uint32_t face_state, motor_state, auto_mode`.
- `48..71`: `uint64_t sensor_epoch_ms` (`CLOCK_REALTIME`), `uint64_t sensor_mono_ms` (`CLOCK_MONOTONIC`), `uint32_t esp_rx_count`, `uint32_t reserved1`.
- `72..127`: `char timestamp_str[24]` (`YYYY-MM-DDTHH:MM:SS`), `char status_text[32]`.

### 7.2. Bố cục nhị phân `ce224_chart_blob_t` (`/run/ce224/chart.bin` — đúng `600 B`, atomic `os.replace`)
Khớp Python `struct.Struct("<6I 2f 32s 120f 48s")` + `struct.Struct("<2I")`:
- `0..31`: `magic=0x43485254 ("CHRT")`, `version=2`, `chart_seq`, `chart_type (0..2)`, `chart_status (0..3)`, `chart_count (0..120)`, `float chart_min, chart_max`.
- `32..63`: `char chart_date[32]`.
- `64..543`: `float chart_values[120]`.
- `544..591`: `char chart_x_ticks[6][8]`.
- `592..599`: `uint32_t crc32` (IEEE 802.3 trên byte `0..591`, vector chuẩn `"123456789" == 0xCBF43926`), `uint32_t reserved=0`.

### 7.3. Danh mục 8 nhóm Socket toàn hệ thống
| # | Địa chỉ / Đường dẫn | Giao thức | Giữ mở (Keep-Alive/Listener) | Tạo tạm rồi đóng (Ephemeral) | Bảo mật / Timeout |
| :---: | :--- | :--- | :--- | :--- | :--- |
| **1** | `0.0.0.0:5000` (UDP) | `AF_INET DGRAM` | `ce224-tcp` giữ mở | ESP32 gửi broadcast `HELLO_RX` | `SO_BROADCAST`, `O_NONBLOCK` |
| **2** | `0.0.0.0:5007`, `:8080` | `AF_INET STREAM` | `ce224-tcp` giữ mở listener | — | `SO_REUSEADDR/PORT`, `listen(8)` |
| **3** | Client ESP32 (max 8) | `AF_INET STREAM` | `ce224-tcp` giữ mở Keep-Alive | — | `SO_KEEPALIVE` (`10s/5s/3`), idle `30s` |
| **4** | `/run/ce224/ctrl.sock` | `AF_UNIX STREAM` | `ce224-tcp` listener (slot idle `5s`) | Client `ce224-hmi` (50ms), `ce224-web` (1.5s) | `0660`, `SO_PEERCRED` |
| **5** | `/run/ce224/db.sock` | `AF_UNIX STREAM` | `ce224-db` listener (`selectors`) | Client `ce224-tcp` (25ms async), `ce224-hmi` (50ms), `ce224-web` (2s) | `0660`, `SO_PEERCRED`, max buf `16 KB` |
| **6** | `/run/ce224/hmi.sock` | `AF_UNIX DGRAM` | Receiver `ce224-hmi`, Sender `ce224-tcp` & `ce224-db` | Sender `ce224-web` (phím ảo) | `0660`, `O_NONBLOCK`, `MSG_DONTWAIT` |
| **7** | `0.0.0.0:5000` (HTTP) | `AF_INET STREAM` | Waitress `ce224-web` (4 threads, HTTP Keep-Alive `30s`) | Kết nối trình duyệt ngắn | Không đụng `UDP:5000`, body `<= 64 KB` |
| **8** | `$NOTIFY_SOCKET` | `AF_UNIX DGRAM` | `systemd` (PID 1) | Cả 4 service gửi `READY/WATCHDOG/STOPPING` | Chu kỳ Watchdog `10s` (`WatchdogSec=30`) |

---

## 8. Đặc Tả Cơ Sở Dữ Liệu SQLite WAL & Chiến Lược Bảo Vệ Flash (`Database_manager.py`)

- **Đường dẫn đĩa**: `/var/lib/ce224/sensor_data.db` (cùng 2 file đi kèm khi chạy WAL: `sensor_data.db-wal` và `sensor_data.db-shm`).
- **Cấu hình PRAGMA (Writer)**: `journal_mode=WAL`, `synchronous=NORMAL`, `busy_timeout=5000`, `auto_vacuum=INCREMENTAL`.
- **2 Bảng duy nhất**:
  1. `sensor_readings(id, timestamp [INDEX idx_timestamp], temperature, air_humidity, soil_humidity, face_state, created_at)` — chỉ `INSERT` tối đa 1 lần mỗi **300 giây** (`~288` dòng/ngày) khi `year >= 2026`.
  2. `watering_log(id, start_time [INDEX idx_watering_start], end_time, mode, source, trigger_humidity)` — chỉ `INSERT` khi bơm chuyển `0 → 1` và `UPDATE end_time` cho dòng `end_time IS NULL` mới nhất khi `1 → 0`.
- **Bảo trì vòng đời đĩa (24h/lần)**: Xóa dữ liệu quá `90` ngày → `PRAGMA incremental_vacuum(64)` → `PRAGMA wal_checkpoint(TRUNCATE)`.

---

## 9. Đặc Tả Giao Diện HMI Cục Bộ LVGL v9.2.2 (`Orangepizero3w/hmi_lvgl/`)

- **Mô hình 2 luồng**:
  - **Main Thread (`main.c`, chu kỳ `5 ms`)**: `lv_tick_inc()` → rút tối đa 16 nút (`btn_irq_pop`) → rút tối đa 16 gói IPC (`ipc_poll_events`) → `ui_screens_tick()` (đồng bộ SHM mỗi 250 ms, kiểm tra timeout loading 5s, cập nhật đồng hồ 1s) → `lv_timer_handler()` → Watchdog 10s.
  - **Button IRQ Thread (`btn_irq.c`)**: `poll()` 0% CPU theo dõi `evdev_fd` (khi có `--evdev`) hoặc `gpio_fd` (`libgpiod v2`, pull-up nội, active-low, debounce 20 ms) + `stop_pipe[0]`; lọc cooldown phần mềm `80 ms`, đẩy vào static ring buffer `32` phần tử bảo vệ bởi `pthread_mutex_t`.
- **Máy trạng thái 10 màn hình tĩnh (`ui_screens.c`)**:
  `IDLE` ↔ `MAIN_MENU` → (`CHART_MENU` → `CHART_RANGE_MENU` → `CHART_TIME_PICK` / `CHART_DAYS_PICK` → `CHART_LOADING` → `CHART_VIEW`) hoặc (`WATERING_MENU` → `WATERING_CONTROL`).
- **SPI Display Pipeline (`ili9341_dma.c`)**: `LV_DISPLAY_RENDER_MODE_PARTIAL` dùng buffer tĩnh `153,600 B`, xoay `phys_p = 239 - y`, đảo endianness `__builtin_bswap16`, đẩy lệnh 2 MHz (DC guard `15 µs`), đẩy pixel `16 MHz` chia chunk `4096 B` (`--speed`/`--chunk` tùy biến).

---

## 10. Đặc Tả Web HMI Flask/Waitress & 14 REST API (`Orangepizero3w/web_flask/`)

- **Máy chủ**: Waitress WSGI (`0.0.0.0:5000`, `4` threads), **100% offline** (CSP `default-src 'self'`, không CDN, không `unsafe-inline`, không `innerHTML`).
- **Bảng 14 endpoints**:
  - `GET /` — Giao diện Web 4 tab (`index.html`).
  - `GET /api/health` — Kiểm tra `ctrl.sock` (`PING`), SQLite (`SELECT 1`), `live_state.json`.
  - `GET /api/live` — Trạng thái cảm biến/bơm thời gian thực từ RAM (`0` Flash I/O).
  - `POST /api/control/mode` — Gửi `SET_MODE` tới `ctrl.sock` (CSRF + Rate limit `40/10s`).
  - `POST /api/control/motor` — Gửi `SET_MOTOR` (`auto_mode=0`) tới `ctrl.sock` (CSRF + Rate limit).
  - `POST /api/control/emergency-stop` — Gửi ngay `SET_MOTOR` (`motor=0, auto=0, source="WEB_ESTOP"`), **không bị giới hạn rate limit**.
  - `POST /api/hmi/button` — Gửi datagram `BTN UP|DOWN|OK|ESC` tới `hmi.sock`.
  - `POST /api/hmi/chart-sync` — Gửi `CHART_REQ` tới `db.sock` đồng bộ biểu đồ lên LCD thật.
  - `GET /api/charts` — Chuỗi thời gian (`metric`, `rangeMode=TIME|DAYS`, bucket downsampling).
  - `GET /api/db/overview`, `GET /api/db/readings`, `GET /api/db/watering-log` — Thống kê & phân trang SQLite RO.
  - `GET /api/db/export` — Xuất CSV có bảo vệ chống *CSV Formula Injection* (`= + - @ \t \r`).
  - `POST /api/db/query` — **Read-Only SQL Explorer 5 lớp bảo vệ**: (1) chặn dấu `;` stacked query, (2) allowlist `SELECT/WITH/EXPLAIN/PRAGMA`, (3) URI `?mode=ro` + `PRAGMA query_only=ON`, (4) `sqlite3.set_authorizer()` chặn mọi ghi/DDL/`ATTACH`, (5) `set_progress_handler()` cắt sau `50,000` bước VM & giới hạn `500` dòng.

---

## 11. Đặc Tả Linux BSP, Systemd CIS Hardening, Provisioning & CI/CD

- **Phân quyền non-root**: Tạo tài khoản `ce224:ce224` (`install_board.sh`), udev `99-ce224.rules` cấp `0660` cho `/dev/spidev3.0`, `/dev/gpiochip0..1` và `0640` cho `/dev/input/ce224-keys`.
- **Systemd Sandboxing (4 service)**: `Type=notify`, `WatchdogSec=30`, `UMask=0027`, `NoNewPrivileges=yes`, `ProtectSystem=strict`, `ProtectHome=yes`, `PrivateTmp=yes`, `MemoryMax=64M` (`128M` cho Web), `DevicePolicy=closed` trên HMI. *(Riêng `ce224-web.service` cấp `ReadWritePaths=/var/lib/ce224` ở tầng OS chỉ để SQLite WAL ánh xạ file `-shm`, còn tầng ứng dụng khóa cứng chỉ-đọc).*
- **CI/CD (`.github/workflows/ce224-ci-cd.yml` & `deploy/deploy_board.sh`)**: `cppcheck` C11 strict → ASan/UBSan → ARM64 cross-compile → biên dịch `.dtbo` → Python unit tests → `rsync` + native build + Smoke Test (`ctrl.sock` + `db.sock`) + **Auto-Rollback** nếu có service không healthy.

---

## 12. Các Điểm Lệch Thực Tế & Hạng Mục Cần Lưu Ý Khi Bảo Trì (Known Gaps)

Ghi nhận trung thực khi đối chiếu chéo toàn bộ code ESP32 và Orange Pi để người bảo trì nắm rõ ngay lập tức:
1. **Chiều đồng bộ trạng thái bơm khi ở chế độ `AUTO`**: Hiện `ESP_SIDE.ino:build_json()` gửi `device`, `temperature`, `humidity`, `soil_moisture`, `timestamp` — **chưa đính kèm trường `"pump": pumpOn ? 1 : 0`**. Phía `server_tcp.c` đã viết sẵn logic đọc `"pump"` khi `AUTO`, nên chỉ cần thêm 1 dòng `doc["pump"] = pumpOn ? 1 : 0;` trong `ESP_SIDE.ino` là LCD/Web sẽ phản ánh trạng thái bơm thực tế khi ESP32 tự chạy `AUTO`.
2. **Tự kết nối lại Wi-Fi/TCP & Dead-Man Switch trên ESP32**: `ESP_SIDE.ino` hiện gọi `find_server()` và `tcp_client_setup()` 1 lần trong `setup()` (đã được ghi chú rõ trong khối `TODO` ở đầu `ESP_SIDE.ino`). Cần bổ sung vòng tự reconnect khi `recv == 0` và timer tự tắt bơm nếu mất heartbeat Orange Pi quá `15s` hoặc bơm chạy liên tục quá `60s`.
3. **Bật HMAC `strict`**: Hiện `ce224.env` để `CE224_AUTH_MODE=compat` để tương thích `ESP_SIDE.ino` chưa ký HMAC. Khi thêm hàm tính HMAC-SHA256 vào `ESP_SIDE.ino`, đổi sang `strict` để khóa chặt xác thực mật mã LAN.
4. **Hàm C wrapper `dht22_c_read()` trong `dht22_sensor.cpp`**: Khởi tạo đối tượng `DHT22Sensor` tạm trên stack mỗi lần gọi (không ảnh hưởng `ESP_SIDE.ino` vì đang dùng C++ class `DHT22Sensor`, nhưng nếu sau này chuyển sang gọi C API thì nên lưu `last_read_time` vào struct `dht22_c_t`).
5. **Thư mục legacy `LicheeRV_Nano/`**: Là bản nháp cũ không còn dùng và chứa lỗi biên dịch dở dang — không nên copy code từ đó sang `Orangepizero3w/`.
