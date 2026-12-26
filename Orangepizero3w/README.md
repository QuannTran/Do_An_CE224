# CE224 v2 — Sổ Tay Kiến Trúc & Nguyên Lý Hệ Thống Nhúng Toàn Diện (Orange Pi Zero 3W)

> **Tài liệu nguồn sự thật duy nhất (Single Source of Truth — SSOT)** cho toàn bộ phần mềm, phần cứng, giao thức liên tiến trình (IPC), cơ sở dữ liệu, Web HMI, bảo mật và CI/CD chạy trên **Orange Pi Zero 3W** (`Allwinner A733 / sun60iw2`, ARM64 39-bit VA, Kernel `6.6.98-sun60iw2`, Debian Trixie).
>
> Tài liệu này được biên soạn dựa trên việc **đọc toàn bộ mã nguồn thực tế** và đối chiếu cấu trúc phụ thuộc từ **đồ thị tri thức `graphify`** ([`graphify-out/GRAPH_REPORT.md`](./graphify-out/GRAPH_REPORT.md), [`graphify-out/graph.html`](./graphify-out/graph.html): `59` file · `600` node · `1,407` cạnh · `29` community · `0` vòng phụ thuộc) để sinh viên nắm chắc từng ngách kỹ thuật và có thể **tự code tay lại toàn bộ hệ thống từ con số 0**.

---

## Mục Lục Nhanh

1. [Kiến Trúc Tổng Thể & Bản Đồ Tri Thức (`graphify`)](#1-kiến-trúc-tổng-thể--bản-đồ-tri-thức-graphify)
2. [Tầng 0: Phần Cứng 40-Pin Allwinner A733 & Device Tree Overlays (`dts/`)](#2-tầng-0-phần-cứng-40-pin-allwinner-a733--device-tree-overlays-dts)
3. [Tầng 1: Hợp Đồng Nhị Phân IPC ABI v2 (`hmi_lvgl/inc/ce224_ipc.h`)](#3-tầng-1-hợp-đồng-nhị-phân-ipc-abi-v2-hmi_lvglincce224_ipch)
4. [Module 1: Edge TCP/UDP Gateway C11 (`tcp/` — `ce224-tcp.service`)](#4-module-1-edge-tcpudp-gateway-c11-tcp--ce224-tcpservice)
5. [Module 2: SQLite WAL History & Atomic Chart Engine (`Database_manager.py` — `ce224-db.service`)](#5-module-2-sqlite-wal-history--atomic-chart-engine-database_managerpy--ce224-dbservice)
6. [Module 3: Local LCD HMI LVGL v9.2.2 & Driver SPI/GPIO (`hmi_lvgl/` & `ili9341_demo/` — `ce224-hmi.service`)](#6-module-3-local-lcd-hmi-lvgl-v922--driver-spigpio-hmi_lvgl--ili9341_demo--ce224-hmiservice)
7. [Module 4: Flask Web HMI & Read-Only SQLite Explorer (`web_flask/` — `ce224-web.service`)](#7-module-4-flask-web-hmi--read-only-sqlite-explorer-web_flask--ce224-webservice)
8. [Module 5: Systemd CIS Hardening, Provisioning & CI/CD Auto-Rollback (`systemd/`, `deploy/`, `Makefile`)](#8-module-5-systemd-cis-hardening-provisioning--cicd-auto-rollback-systemd-deploy-makefile)
9. [Module 6: Chiến Lược Kiểm Thử & 7 Cạm Bẫy Thực Chiến Trên Board Thật](#9-module-6-chiến-lược-kiểm-thử--7-cạm-bẫy-thực-chiến-trên-board-thật)
10. [Lộ Trình Tự Code Tay Lại Toàn Bộ Hệ Thống Từ Con Số 0 (8 Giai Đoạn)](#10-lộ-trình-tự-code-tay-lại-toàn-bộ-hệ-thống-từ-con-số-0-8-giai-đoạn)
11. [Phụ Lục Phản Biện Hội Đồng & Phỏng Vấn Kỹ Sư Nhúng (Q&A Kèm Lệnh Chứng Minh Sống)](#11-phụ-lục-phản-biện-hội-đồng--phỏng-vấn-kỹ-sư-nhúng-qa-kèm-lệnh-chứng-minh-sống)

---

## 1. Kiến Trúc Tổng Thể & Bản Đồ Tri Thức (`graphify`)

### 1.1. Sơ Đồ Kiến Trúc Toàn Hệ Thống (4 Service Độc Lập, 6 Kênh IPC, Phân Tách RAM/Flash)

Toàn bộ phần mềm trên Orange Pi Zero 3W được cài đặt theo chuẩn FHS tại `/opt/ce224`, dữ liệu bền vững tại `/var/lib/ce224`, cấu hình bí mật tại `/etc/ce224`, và toàn bộ trạng thái nóng nằm trên **RAM tmpfs** (`/run/ce224` và `/dev/shm`). Cả 4 tiến trình đều chạy dưới tài khoản hệ thống không đặc quyền **`User=ce224` (`Group=ce224`)**.

```mermaid
flowchart TB
    ESP["ESP32 Node\nDHT22 + LM393 + Relay\nLocal AUTO FSM + Dead-Man Switch"]
    BROWSER["Trình Duyệt Windows / Điện Thoại\nhttp://IP-OrangePi:5000"]
    LCD["Màn Hình LCD 2.4 inch ILI9341/ILI9342\n320x240 RGB565 qua /dev/spidev3.0"]
    BTNS["4 Nút Nhấn Vật Lý\nUP/DOWN/OK/ESC: PD1..PD4"]

    subgraph OPI["Orange Pi Zero 3W (/opt/ce224, User=ce224)"]
        subgraph SERVICES["4 Systemd Services (Type=notify, WatchdogSec=30)"]
            TCP["Service 1: ce224-tcp.service\ntcp/ce224_tcp_server\nISO C11, Zero-Alloc, poll()"]
            DB["Service 2: ce224-db.service\nDatabase_manager.py\nPython selectors, SQLite WAL"]
            HMI["Service 3: ce224-hmi.service\nhmi_lvgl/ce224_hmi\nC11 + LVGL v9.2.2"]
            WEB["Service 4: ce224-web.service\nweb_flask/run_server.py\nFlask + Waitress WSGI :5000"]
        end

        subgraph RAM["Mặt Phẳng RAM tmpfs (0 Hao Mòn Flash)"]
            SHM["/dev/shm/ce224_shm\n128 B, 0640, Single-Writer C11 Atomic"]
            LIVE["/run/ce224/live_state.json\nAtomic rename mỗi 2s"]
            CHART["/run/ce224/chart.bin\n600 B + IEEE 802.3 CRC32"]
            CTRL["/run/ce224/ctrl.sock\nAF_UNIX SOCK_STREAM + SO_PEERCRED"]
            DBSOCK["/run/ce224/db.sock\nAF_UNIX SOCK_STREAM + SO_PEERCRED"]
            HMISOCK["/run/ce224/hmi.sock\nAF_UNIX SOCK_DGRAM"]
        end

        SQL[("/var/lib/ce224/sensor_data.db\nSQLite WAL\nsensor_readings 5p/lần + watering_log\nRetention 90 ngày")]
    end

    ESP <-->|"UDP 5000 Discovery\nTCP 5007/8080 JSON 2s + HMAC"| TCP
    BROWSER <-->|"HTTP :5000\nREST JSON + Offline SVG"| WEB

    TCP -->|"C11 Release STLR"| SHM
    TCP -->|"Atomic rename"| LIVE
    TCP -->|"DGRAM SENSOR_UPD"| HMISOCK
    TCP -->|"Async sensor_live / pump_event"| DBSOCK
    CTRL -->|"SET_MODE / SET_MOTOR / PING\nACK < 1 ms"| TCP

    HMI -->|"C11 Acquire LDAR O_RDONLY"| SHM
    HMI -->|"Direct Control C-to-C"| CTRL
    HMI -->|"CHART_REQ"| DBSOCK
    HMISOCK -->|"Wakeup & BTN UP/DOWN/OK/ESC"| HMI
    CHART -->|"Đọc & xác thực CRC32"| HMI
    HMI -->|"SPI 16 MHz chunk 4096 B"| LCD
    BTNS -->|"evdev / libgpiod v2 IRQ 0% CPU"| HMI

    DBSOCK -->|"selectors event loop"| DB
    DB -->|"Atomic rename + CRC32"| CHART
    DB -->|"DGRAM CHART_READY / ERR"| HMISOCK
    DB <-->|"Ghi 5p/lần + ON/OFF bơm"| SQL

    WEB -->|"Đọc RAM 2s"| LIVE
    WEB -->|"Direct Control & E-Stop"| CTRL
    WEB -->|"Phím ảo LCD"| HMISOCK
    WEB -->|"Đồng bộ Chart lên LCD"| DBSOCK
    SQL -->|"Read-Only ?mode=ro\nquery_only=ON + authorizer"| WEB
```

### 1.2. 6 Bất Biến Kỹ Thuật (Vì Sao Thiết Kế Như Vậy?)

Mọi quyết định thiết kế trong cây mã nguồn `Orangepizero3w/` đều xuất phát từ **6 bất biến sản xuất thực tế** (chi tiết lịch sử khắc phục 10 lỗi pháp y nằm trong [`change_log.md`](./change_log.md)):

| # | Bất biến kỹ thuật | Vấn đề nếu làm theo cách sinh viên thông thường | Cách giải quyết chuẩn công nghiệp trong CE224 v2 |
|---|---|---|---|
| **1** | **Single-Writer C11 Atomic SHM** | Cho cả C và Python cùng tăng chung 1 biến `seq` trong `/dev/shm` gây race condition kẹt `seq` lẻ vĩnh viễn và lỗi đảo lệnh bộ nhớ trên ARM64 (Weakly-Ordered). | Duy nhất `ce224_tcp_server` (C11) ghi `/dev/shm/ce224_shm` (128 B) bằng `memory_order_release` (`STLR`); `ce224_hmi` chỉ đọc `O_RDONLY` bằng `memory_order_acquire` (`LDAR`) và tự phát hiện orphan `st_ino`. |
| **2** | **Đường điều khiển an toàn tách khỏi Python/SQLite** | Bấm tắt bơm trên LCD/Web phải đi vòng qua Python `Database_manager.py` và bảng `command_queue` trên đĩa Flash; nếu DB treo/chết thì không tắt được bơm. | Cả `ce224_hmi` và `ce224-web` gọi **thẳng** tới `ce224_tcp_server` qua `/run/ce224/ctrl.sock` (`SOCK_STREAM` + `SO_PEERCRED`), nhận ACK `< 1 ms` kể cả khi `ce224-db.service` đã dừng hoàn toàn. |
| **3** | **Ủy quyền vòng tưới AUTO cho ESP32** | Orange Pi chạy thuật toán tưới AUTO từ xa: nếu mất Wi-Fi đúng lúc bơm đang bật thì tràn nước/cháy bơm. | Khi chọn `AUTO`, Orange Pi push `{"cmd":"SET_MODE","mode":"AUTO",...}` xuống ESP32 tự chạy vòng tưới cục bộ kèm Dead-Man Switch (`max_pump_sec=60`, `heartbeat_timeout_sec=15`); Orange Pi vẫn chạy kiểm định cảm biến (`sensor_diag.c`) & phát hiện `ESP32 OFFLINE > 15s`. |
| **4** | **Bảo vệ độ bền thẻ nhớ Flash thực sự (>99.3%)** | Ghi bảng `system_state` mỗi 2 giây xuống SQLite WAL tạo `43,200` lượt ghi trang 4 KB/ngày làm hỏng thẻ nhớ/eMMC. | Đã xóa `system_state` & `command_queue` khỏi luồng ghi. Trạng thái 2s nằm trên RAM tmpfs (`/run/ce224/live_state.json`). SQLite chỉ ghi `sensor_readings` **5 phút/lần** (`~288` lượt/ngày) + cạnh đổi bơm `ON↔OFF` + tự dọn Retention 90 ngày. |
| **5** | **Trung thực thông số SPI & Signal Integrity** | Gọi `spidev` `ioctl()` là "Zero-Copy" là sai bản chất nhân Linux (`copy_from_user()` vào kernel bounce buffer); ép `24 MHz` trên dây DuPont gây màn hình trắng sau reboot. | Đặt tên đúng bản chất **Buffered/Chunked Userspace SPI Transfer**; mặc định an toàn `16 MHz`, chunk `4096 B`, `DC guard 15 µs`, xóa GRAM trước rồi gọi `REG_DISPON` đúng **1 lần**; hỗ trợ nâng `--speed 24000000 --chunk 163840` khi có mạch chuẩn SI (`33 Ω` + tụ `100 nF/10 µF`). |
| **6** | **CIS Non-Root Sandboxing & Phòng Thủ Chiều Sâu** | Chạy toàn bộ tiến trình bằng `root`, dùng `cJSON` cấp phát `malloc`, tin tuyệt đối JSON/SQL đầu vào. | 4 service chạy dưới `User=ce224`, `ProtectSystem=strict`, `NoNewPrivileges=yes`, `DevicePolicy=closed` trên HMI; C11 `0 malloc` dùng `jsmn` + HMAC-SHA256; Web Flask có CSP không `unsafe-inline`, CSRF Origin guard, và 5 lớp chặn ghi trên SQLite Read-Only Explorer. |

### 1.3. Bản Đồ Mô-đun & Chỉ Số Từ Đồ Thị Tri Thức `graphify`

Phân tích toàn thư mục `Orangepizero3w/` bằng `graphify` ([`graphify-out/GRAPH_REPORT.md`](./graphify-out/GRAPH_REPORT.md)) xác nhận **0 vòng phụ thuộc (import cycles)**, **600 thực thể**, **1,407 liên kết** gom thành **29 cụm chức năng**, với **6 Hyperedges kiến trúc chính** và **Top God Nodes** (`create_app()`, `main()`, `DatabaseManager`, `handle_esp_json_frame()`, `ui_screens_handle_button()`, `jsmntok_t`):

| Thư mục / File gốc | Số file mã & tài liệu chính | Vai trò cốt lõi | Tài liệu flow-work chi tiết |
|---|---|---|---|
| **`dts/`** + `sun60i-a733-orangepi-zero3w.dts` | 5 file (`.dts`, `Makefile`) | Device Tree gốc A733 & 3 Overlay chuẩn BSP (`gpio-keys`, `ds3231`, `panel-mipi-dbi`) | [`dts/flow-work.md`](./dts/flow-work.md) |
| **`tcp/`** | 9 file C11 (`server_tcp.c`, `jsmn.h`, `ce224_hmac.*`, `sensor_diag.*`, `test_tcp_unit.c`) | Edge Gateway UDP 5000 / TCP 5007, Single-Writer SHM 128 B, `ctrl.sock`, HMAC-SHA256 | [`tcp/flow-work.md`](./tcp/flow-work.md) |
| **`Database_manager.py`** & **`SQLite/`** | 2 file (`Database_manager.py`, docs) | Tiến trình SQLite WAL 5p/lần, `watering_log`, `db.sock`, đóng gói `chart.bin` + CRC32 | [`SQLite/flow-work.md`](./SQLite/flow-work.md) |
| **`hmi_lvgl/`** | 17 file C11 (`ce224_ipc.h`, `ili9341_dma.*`, `btn_irq.*`, `ipc_client.c`, `ui_screens.*`, `main.c`, font VN) | Ứng dụng LVGL v9.2.2 10 màn hình, SPI Buffered Driver, Dual `evdev`/`libgpiod v2` IRQ | [`hmi_lvgl/flow-work.md`](./hmi_lvgl/flow-work.md) |
| **`ili9341_demo/`** | 6 file C99 (`ili9341.c/.h`, `main.c`, `ili9431_work.md`) | Công cụ độc lập bring-up & cách ly lỗi phần cứng LCD không phụ thuộc LVGL/IPC | [`ili9341_demo/flow-work.md`](./ili9341_demo/flow-work.md) |
| **`web_flask/`** & **`design-system/`** | 14 file (`app.py`, `ipc_bridge.py`, `db_repo.py`, `run_server.py`, HTML/CSS/JS, TDD tests, `MASTER.md`) | Web HMI Flask + Waitress (`:5000`), đồng bộ 2 chiều LCD/ESP32, biểu đồ SVG offline, SQLite RO Explorer | [`web_flask/flow-work.md`](./web_flask/flow-work.md) |
| **`systemd/`** | 5 file (4 `.service` + docs) | 4 unit file chuẩn CIS Linux Benchmark, Watchdog 30s, tự khởi động sau reboot | [`systemd/flow-work.md`](./systemd/flow-work.md) |
| **`deploy/`** + `Makefile` + `.github/workflows/` | 7 file (`99-ce224.rules`, `ce224-tmpfiles.conf`, `install_board.sh`, `deploy_board.sh`) | Provisioning 1 lần, phân quyền `udev`, CI/CD build/test/deploy có tự động rollback | [`deploy/flow-work.md`](./deploy/flow-work.md) |
| **Root Tests & Docs** | `test_ce224_hmi.py`, `test_team_integration.py`, `manual_verify_after_reboot.py`, `change_log.md`, `flow-work.md` | Bộ kiểm thử tích hợp E2E, nhật ký pháp y v2 và đồ thị `graphify-out/` | [`flow-work.md`](./flow-work.md) · [`change_log.md`](./change_log.md) |

---

## 2. Tầng 0: Phần Cứng 40-Pin Allwinner A733 & Device Tree Overlays (`dts/`)

### 2.1. Cảnh Báo Sống Còn Về SoC Allwinner A733 (`sun60iw2`)

Trên Orange Pi Zero 3W, bộ điều khiển chân vật lý nằm tại `pinctrl@2000000` (`&pio` trong [`sun60i-a733-orangepi-zero3w.dts`](./sun60i-a733-orangepi-zero3w.dts)) với **352 line trên `/dev/gpiochip0`** (mỗi bank 32 chân: `PA=0`, `PB=1`, `PC=2`, `PD=3`, `PE=4`, công thức: `GPIO = bank * 32 + pin`).

> **CẢNH BÁO PHẦN CỨNG**: Tuyệt đối **KHÔNG** chạm vào bank **`PC0..PC16` (GPIO `64..80`)** — nhóm chân này nối trực tiếp tới bus eMMC nội bộ (`4022000.sdmmc`). Đấu nhầm hoặc cấu hình output lên `PC` sẽ làm treo hoặc hỏng phân vùng hệ điều hành ngay lập tức.

### 2.2. Sơ Đồ Đấu Nối Phần Cứng & Bảng Pinout Chuẩn

```mermaid
flowchart LR
    subgraph A733["Orange Pi Zero 3W (Header 40-Pin, Allwinner A733)"]
        SPI3["&spi3 (/dev/spidev3.0)\nPin 19 MOSI: PE2 (130)\nPin 23 SCK: PE1 (129)\nPin 24 CS0: PE0 (128)"]
        LCDGPIO["LCD Control GPIO\nPin 15 DC: PE11 (139)\nPin 22 RST: PD0 (96)"]
        BTN["4 Button GPIO (Pull-Up)\nPin 32 UP: PD1 (97)\nPin 36 DOWN: PD2 (98)\nPin 33 OK: PD3 (99)\nPin 37 ESC: PD4 (100)"]
        I2C0["&twi0 (I2C0, tùy chọn)\nPin 3 SDA.0 (35)\nPin 5 SCL.0 (34)"]
        PWR["Nguồn 3.3V (Pin 1/17)\nGND (Pin 6/9/20/25/39)"]
    end

    LCD["Màn hình 2.4 inch\nILI9341 / ILI9342\n320x240 RGB565"]
    KEYPAD["4 Nút Nhấn Cơ\nNối xuống GND (Active-Low)"]
    RTC["Module DS3231 RTC\nĐịa chỉ I2C 0x68"]

    SPI3 -->|"16 MHz pixel / 2 MHz cmd\nKhuyến nghị trở 33 Ohm + dây <10cm"| LCD
    LCDGPIO -->|"libgpiod v2"| LCD
    PWR -->|"Tụ 100nF // 10uF sát LCD"| LCD
    KEYPAD -->|"Internal Pull-Up + 20ms Debounce"| BTN
    I2C0 <-->|"Giữ giờ khi mất NTP"| RTC
```

| Chức năng | Chân 40-pin | Tên chân SoC | Bank / Pin | Số GPIO (`/dev/gpiochip0`) | File sử dụng trực tiếp |
|---|---:|---|---:|---:|---|
| SPI3 MOSI / SCK / CS0 | 19 / 23 / 24 | `PE2 / PE1 / PE0` | `4/2, 4/1, 4/0` | `130 / 129 / 128` | [`hmi_lvgl/src/ili9341_dma.c`](./hmi_lvgl/src/ili9341_dma.c) (`/dev/spidev3.0`) |
| LCD `DC` (Data/Command) | 15 | `PE11` | `4 / 11` | **`139`** | [`hmi_lvgl/src/main.c`](./hmi_lvgl/src/main.c#L210) (`--dc 139`) |
| LCD `RESET` | 22 | `PD0` | `3 / 0` | **`96`** | [`hmi_lvgl/src/main.c`](./hmi_lvgl/src/main.c#L211) (`--rst 96`) |
| Nút `UP` | 32 | `PD1` | `3 / 1` | **`97`** | [`hmi_lvgl/src/main.c`](./hmi_lvgl/src/main.c#L220), [`dts/ce224-gpio-keys.dts`](./dts/ce224-gpio-keys.dts#L48) |
| Nút `DOWN` | 36 | `PD2` | `3 / 2` | **`98`** | [`hmi_lvgl/src/main.c`](./hmi_lvgl/src/main.c#L221), [`dts/ce224-gpio-keys.dts`](./dts/ce224-gpio-keys.dts#L55) |
| Nút `OK` | 33 | `PD3` | `3 / 3` | **`99`** | [`hmi_lvgl/src/main.c`](./hmi_lvgl/src/main.c#L222), [`dts/ce224-gpio-keys.dts`](./dts/ce224-gpio-keys.dts#L62) |
| Nút `ESC` | 37 | `PD4` | `3 / 4` | **`100`** | [`hmi_lvgl/src/main.c`](./hmi_lvgl/src/main.c#L223), [`dts/ce224-gpio-keys.dts`](./dts/ce224-gpio-keys.dts#L69) |
| I2C0 `SDA` / `SCL` (RTC) | 3 / 5 | `SDA.0 / SCL.0` (`&twi0`) | — | `35 / 34` | [`dts/ce224-ds3231-rtc.dts`](./dts/ce224-ds3231-rtc.dts) |

### 2.3. Nguyên Lý 3 Device Tree Overlays (`dts/`) & Tính Trung Thực Về Kernel Stock

Thư mục [`dts/`](./dts/) chứa 3 overlay chuẩn Linux BSP được biên dịch bằng `dtc -@ -I dts -O dtb` (xem [`dts/Makefile`](./dts/Makefile)):
1. **[`dts/ce224-gpio-keys.dts`](./dts/ce224-gpio-keys.dts)**: Gắn 4 chân `PD1..PD4` (`<&pio 3 1..4 1>`, `GPIO_ACTIVE_LOW`, `bias-pull-up`, `debounce-interval = <20>`) vào driver nhân `gpio-keys` để xuất ra `/dev/input/eventX` (được [`deploy/99-ce224.rules`](./deploy/99-ce224.rules#L6) tạo symlink `/dev/input/ce224-keys`).
2. **[`dts/ce224-ds3231-rtc.dts`](./dts/ce224-ds3231-rtc.dts)**: Khai báo chip đồng hồ pin dự phòng `maxim,ds3231` địa chỉ `0x68` trên `&twi0`, giữ giờ chính xác khi nhà kính mất Internet (tránh việc đồng hồ lùi về năm 1970 làm sai mốc truy vấn SQLite).
3. **[`dts/ce224-panel-ili9342.dts`](./dts/ce224-panel-ili9342.dts)**: Tắt `spidev@0` và gắn `panel-mipi-dbi-spi` lên `&spi3` (`24 MHz`, `DC=PE11`, `RST=PD0`) cho phiên bản Custom Kernel DRM/KMS (`/dev/dri/card0`).

**Điểm trung thực kỹ thuật cần nhớ khi bảo vệ**: Kernel stock `6.6.98-sun60iw2` của hãng Orange Pi mặc định tắt `CONFIG_KEYBOARD_GPIO` và `CONFIG_DRM_PANEL_MIPI_DBI`. Vì vậy, trên kernel stock hiện tại hệ thống chạy **`/dev/spidev3.0`** + **`libgpiod v2` Hardware Edge IRQ** trong userspace; khi chuyển sang Custom Kernel/BSP, chỉ cần nạp `.dtbo` và truyền thêm `--evdev /dev/input/ce224-keys` cho `ce224_hmi` mà không phải viết lại code.

---

## 3. Tầng 1: Hợp Đồng Nhị Phân IPC ABI v2 (`hmi_lvgl/inc/ce224_ipc.h`)

Mọi tiến trình C11 (`ce224_tcp_server`, `ce224_hmi`) và Python (`Database_manager.py`, `web_flask`) nói chuyện với nhau qua **một hợp đồng duy nhất** định nghĩa trong [`hmi_lvgl/inc/ce224_ipc.h`](./hmi_lvgl/inc/ce224_ipc.h) và được khóa chặt ở thời điểm biên dịch bằng `_Static_assert` (dòng 155–162) + kiểm thử runtime tại [`hmi_lvgl/tests/test_shm_layout.c`](./hmi_lvgl/tests/test_shm_layout.c).

### 3.1. Nguyên Lý Single-Writer C11 Atomic Seqlock Trên ARM64

Khác với kiến trúc x86 (TSO — bảo toàn thứ tự Store-Store), CPU **ARM64 (Allwinner A733)** có **Weakly-Ordered Memory Model**: phần cứng và trình biên dịch được phép sắp xếp lại lệnh ghi/đọc RAM nếu không có memory barrier.
- **Tác giả duy nhất (Writer)**: `ce224_tcp_server` ([`tcp/server_tcp.c`](./tcp/server_tcp.c#L257-L282)) tăng `seq` lên số **lẻ**, gọi `atomic_thread_fence(memory_order_release)`, chép 120 byte payload, rồi ghi `seq` sang số **chẵn** bằng `atomic_store_explicit(&g_shm->seq, base + 2U, memory_order_release)` (phát lệnh hợp ngữ ARM64 **`STLR`** — bảo đảm toàn bộ 120 B payload đã hiện diện với mọi nhân CPU trước khi `seq` thành chẵn).
- **Người đọc (Reader)**: `ce224_hmi` ([`hmi_lvgl/src/ipc_client.c`](./hmi_lvgl/src/ipc_client.c#L152-L189)) mở `/dev/shm/ce224_shm` với `O_RDONLY`, đọc `seq1` bằng `memory_order_acquire` (**`LDAR`**); nếu lẻ thì ngủ `50 µs` và thử lại (tối đa `64` lần); chép payload ra bản chụp cục bộ `ce224_shm_snapshot_t`, đặt `atomic_thread_fence(memory_order_acquire)`, rồi đọc lại `seq2`. Chỉ chấp nhận khi `seq1 == seq2 && magic == 0x43453234 && version == 2`.
- **Chống Orphan Inode**: mỗi `8` lần đọc (`INODE_CHECK_STRIDE`), [`try_attach_shm()`](./hmi_lvgl/src/ipc_client.c#L52-L95) gọi `stat("/dev/shm/ce224_shm")` so sánh `st.st_ino` với `g_shm_ino`; nếu `ce224-tcp` vừa restart tạo inode mới thì `ce224_hmi` tự `munmap` và gắn lại ngay mà không mất liên lạc.

```mermaid
sequenceDiagram
    participant TCP as ce224_tcp_server (Single Writer)
    participant SHM as /dev/shm/ce224_shm (128 B)
    participant HMI as ce224_hmi (O_RDONLY Reader)

    Note over TCP,SHM: Có gói cảm biến mới hoặc lệnh ctrl.sock
    TCP->>SHM: 1. atomic_store(seq = base+1 [LẺ], relaxed)
    TCP->>SHM: 2. atomic_thread_fence(release)
    TCP->>SHM: 3. memcpy(payload, 120 B)
    TCP->>SHM: 4. atomic_store(seq = base+2 [CHẴN], release -> ARM64 STLR)
    TCP-->>HMI: 5. DGRAM "SENSOR_UPD" qua /run/ce224/hmi.sock

    HMI->>SHM: 6. Kiểm tra st_ino định kỳ (tự re-mmap nếu đổi inode)
    HMI->>SHM: 7. seq1 = atomic_load(seq, acquire -> ARM64 LDAR)
    alt seq1 là số LẺ (Writer đang ghi)
        HMI->>HMI: usleep(50 us) và retry (tối đa 64 lần)
    else seq1 là số CHẴN
        HMI->>SHM: 8. memcpy(snapshot.payload, 120 B)
        HMI->>HMI: 9. atomic_thread_fence(acquire)
        HMI->>SHM: 10. seq2 = atomic_load(seq, relaxed)
        Note over HMI: Hợp lệ nếu seq1 == seq2 && magic == "CE24" && version == 2
    end
```

### 3.2. Bảng Bố Cục Từng Byte Của `ce224_shm_t` (Đúng 128 B = 2 Cache Line ARM64)

Khớp 100% giữa C11 ([`ce224_ipc.h`](./hmi_lvgl/inc/ce224_ipc.h#L96-L133)) và Python `struct.Struct("<6I 3f 3I 2Q 2I 24s 32s")`:

| Offset (Byte) | Kích thước | Kiểu C11 | Tên trường | Ý nghĩa & Giải thích thiết kế |
|---:|---:|---|---|---|
| `0..3` | 4 B | `_Atomic uint32_t` | `seq` | Bộ đếm Seqlock (`Chẵn` = ổn định, `Lẻ` = đang ghi). Lock-free kiểm chứng qua `atomic_is_lock_free`. |
| `4..7` | 4 B | `uint32_t` | `reserved0` | **Căn lề 8-byte tường minh** vì trong `payload` có `uint64_t`; tránh 4 B padding ẩn làm lệch ABI với Python! |
| `8..11` | 4 B | `uint32_t` | `payload.magic` | `0x43453234U` (`"CE24"`). |
| `12..15` | 4 B | `uint32_t` | `payload.version` | `2U` (ABI v2). |
| `16..19` | 4 B | `uint32_t` | `payload.sensor_flags` | Bitmask: `bit0=SENSOR_VALID`, `bit1=SENSOR_FAULT`, `bit2=ESP_CONNECTED`, `bit3=CLOCK_VALID`. |
| `20..23` | 4 B | `uint32_t` | `payload.fault_code` | `0=NONE`, `1=NAN_INF`, `2=TEMP_RANGE`, `3=HUM_RANGE`, `4=SOIL_RANGE`, `5=SOIL_OPEN`, `6=ESP_OFFLINE`. |
| `24..35` | 12 B | `float[3]` | `temperature`, `air_humidity`, `soil_humidity` | Nhiệt độ (`°C`), độ ẩm KK (`%`), độ ẩm đất (`%`). |
| `36..47` | 12 B | `uint32_t[3]` | `face_state`, `motor_state`, `auto_mode` | `face`: `0=SAD, 1=NORMAL, 2=HAPPY, 3=HOT, 4=FAULT`; `motor`: `0/1`; `auto`: `0=MANUAL, 1=AUTO`. |
| `48..55` | 8 B | `uint64_t` | `sensor_epoch_ms` | Mốc thời gian `CLOCK_REALTIME` (ms) để hiển thị giờ thực. |
| `56..63` | 8 B | `uint64_t` | `sensor_mono_ms` | Mốc `CLOCK_MONOTONIC` (ms) — **dùng để tính timeout 15s ESP32 OFFLINE**, miễn nhiễm khi NTP nhảy giờ! |
| `64..71` | 8 B | `uint32_t[2]` | `esp_rx_count`, `reserved1` | Tổng gói hợp lệ ESP32 đã gửi (`0` = vừa boot, đang chờ gói đầu); `reserved1` giữ căn lề 8 byte. |
| `72..95` | 24 B | `char[24]` | `timestamp_str` | Chuỗi ISO `"YYYY-MM-DDTHH:MM:SS"`. |
| `96..127` | 32 B | `char[32]` | `status_text` | Chuỗi trạng thái ngắn (ví dụ `"OK"`, `"MAT KET NOI ESP32"`, `"TUOT/CHAP CAM BIEN DAT"`). |

### 3.3. Bố Cục `ce224_chart_blob_t` (600 B + IEEE 802.3 CRC32) Trên `/run/ce224/chart.bin`

Khớp 100% giữa C11 ([`ce224_ipc.h`](./hmi_lvgl/inc/ce224_ipc.h#L139-L153)) và Python `struct.Struct("<6I 2f 32s 120f 48s")` + `struct.Struct("<2I")` ([`Database_manager.py`](./Database_manager.py#L65-L68)):
- `0..23` (`6 × uint32_t`): `magic=0x43485254 ("CHRT")`, `version=2`, `chart_seq`, `chart_type (0=Temp, 1=Air, 2=Soil)`, `chart_status (0..3)`, `chart_count (0..120)`.
- `24..31` (`2 × float`): `chart_min`, `chart_max`.
- `32..63` (`char[32]`): `chart_date` (nhãn khoảng thời gian).
- `64..543` (`float[120]` = 480 B): tối đa 120 điểm dữ liệu biểu đồ.
- `544..591` (`char[6][8]` = 48 B): 6 mốc nhãn trục X.
- `592..599` (`2 × uint32_t`): **`crc32`** = IEEE 802.3 CRC32 (đa thức `0xEDB88320`, kiểm chứng vector chuẩn `"123456789" -> 0xCBF43926` trong [`ce224_crc32()`](./hmi_lvgl/inc/ce224_ipc.h#L165-L182) khớp `zlib.crc32()` của Python) + `reserved=0`.

---

## 4. Module 1: Edge TCP/UDP Gateway C11 (`tcp/` — `ce224-tcp.service`)

**Trách nhiệm**: Là trung tâm thời gian thực (Real-Time Hub) của toàn hệ thống — giao tiếp trực tiếp với ESP32 qua LAN, làm **Single-Writer** cho `/dev/shm/ce224_shm` và `/run/ce224/live_state.json`, đồng thời làm máy chủ điều khiển an toàn trên `/run/ce224/ctrl.sock`. Viết hoàn toàn bằng **ISO C11, 0 lệnh `malloc`/`calloc`/`free`**, chạy đơn luồng bằng `poll()`.

### 4.1. Danh Sách File & Vai Trò Trong `tcp/`
- [`tcp/server_tcp.c`](./tcp/server_tcp.c) (1,588 dòng): Vòng lặp `poll()`, socket UDP 5000, TCP 5007/8080, Unix `/run/ce224/ctrl.sock`, quản lý tối đa `8` slot ESP32 (`g_esp_clients[8]`) + `8` slot điều khiển (`g_ctrl_clients[8]`), khung tách JSON, SHM writer, tmpfs JSON writer, DB async forwarder.
- [`tcp/jsmn.h`](./tcp/jsmn.h): Bộ tách token JSON zero-allocation (`jsmntok_t toks[64]` trên stack, không tạo cây cấp phát động như `cJSON`).
- [`tcp/ce224_hmac.h`](./tcp/ce224_hmac.h) & [`tcp/ce224_hmac.c`](./tcp/ce224_hmac.c): Cài đặt thuần C11 chuẩn **FIPS 198-1 HMAC-SHA256** (không phụ thuộc OpenSSL), xóa sạch `k_block`/`ipad`/`opad` khỏi stack sau khi băm, so sánh chữ ký hằng thời gian `ce224_ct_hex_equal()` chống tấn công timing side-channel.
- [`tcp/sensor_diag.h`](./tcp/sensor_diag.h) & [`tcp/sensor_diag.c`](./tcp/sensor_diag.c): Bộ kiểm định vật lý cảm biến (`ce224_validate_sensor`) & phân loại biểu cảm (`ce224_compute_face_state`).
- [`tcp/test_tcp_unit.c`](./tcp/test_tcp_unit.c) & [`tcp/Makefile`](./tcp/Makefile): Unit test RFC 4231 HMAC, 7 ca plausibility, `jsmn` flat/nested/malformed, ABI/CRC32; biên dịch với `-Wall -Wextra -Werror -Wconversion -Wshadow -Wformat=2 -fstack-protector-strong -D_FORTIFY_SOURCE=2`.

### 4.2. Sơ Đồ Nguyên Lý & Flow-Work Của `ce224_tcp_server`

```mermaid
flowchart TB
    START["main() khởi động\numask 0027 -> load_psk -> init_shm_single_writer\nMở UDP 5000, TCP 5007, TCP 8080, Unix ctrl.sock\nsystemd_notify READY=1"]
    POLL["poll(fds, nfds, 1000 ms)\nKhông block, 0% CPU khi rảnh"]

    UDP["UDP 5000 readable\nhandle_udp_discovery()\nHELLO_RX -> trả HELLO_ACK"]
    ESP_ACC["TCP 5007/8080 readable\naccept_esp_client()\nBật TCP Keepalive, slot max 8"]
    CTRL_ACC["Unix ctrl.sock readable\naccept_ctrl_client()\nKiểm tra SO_PEERCRED:\nuid==0 || uid==ce224 || gid==ce224"]

    ESP_RX["process_esp_read()\nextract_next_frame_buf() tách dính/rách gói\nTối đa 8 frame/tick"]
    JSON_P["jsmn_parse() 64 token trên stack\nHỗ trợ JSON phẳng và lồng sensors:{}"]
    HMAC_CHK{"Chế độ HMAC\ncompat / strict\nce224_verify_sensor_hmac()"}
    DIAG["ce224_validate_sensor()\nCheck NaN/Inf, Temp -10..80\nHum/Soil 0..100, Soil Open <=0.1 / >=99.9"]
    MODE_SYNC{"g_state.auto_mode ?"}
    AUTO_B["AUTO: nhận trạng thái pump\nESP32 báo lên"]
    MAN_B["MANUAL: giữ lệnh bơm\nngười dùng đã chọn"]
    PUB_ALL["1. shm_publish_state() (C11 STLR)\n2. publish_live_state_tmpfs() (rename)\n3. notify_hmi_dgram SENSOR_UPD\n4. Nếu valid -> send_db_event_async()\n5. Trả JSON + Dead-Man Switch về ESP32"]

    CTRL_RX["handle_ctrl_json_frame()\nSET_MODE / SET_MOTOR / GET_STATE / PING"]
    CTRL_ACT["Cập nhật g_state -> SHM + tmpfs + HMI\npush_json_to_all_esp32()\nTrả ACK JSON < 1 ms\nGửi async pump_event sang db.sock"]

    SWEEP["sweep_idle_and_stale() mỗi 1s\n- Đóng TCP idle > 30s (chống Slowloris)\n- Đóng ctrl idle > 5s\n- CLOCK_MONOTONIC > 15s -> FACE_FAULT\n  status = MAT KET NOI ESP32\n- Watchdog 10s -> WATCHDOG=1"]

    START --> POLL
    POLL --> UDP --> POLL
    POLL --> ESP_ACC --> POLL
    POLL --> CTRL_ACC --> POLL
    POLL --> ESP_RX --> JSON_P --> HMAC_CHK
    HMAC_CHK -->|"Sai / thiếu khi strict"| POLL
    HMAC_CHK -->|"Hợp lệ"| DIAG --> MODE_SYNC
    MODE_SYNC -->|"1 (AUTO)"| AUTO_B --> PUB_ALL
    MODE_SYNC -->|"0 (MANUAL)"| MAN_B --> PUB_ALL
    PUB_ALL --> POLL
    POLL --> CTRL_RX --> CTRL_ACT --> POLL
    POLL -->|"Mỗi chu kỳ 1s"| SWEEP --> POLL
```

### 4.3. Chi Tiết Giao Thức & Hợp Đồng JSON Với ESP32

1. **Khám phá IP tự động (UDP 5000)**: ESP32 broadcast `"HELLO_RX"` → `ce224_tcp_server` trả `"HELLO_ACK"` ([`server_tcp.c`](./tcp/server_tcp.c#L820-L846)). ESP32 tự lấy IP nguồn của gói ACK nên **không cần hardcode IP Orange Pi** kể cả khi hotspot đổi subnet.
2. **ESP32 gửi lên Orange Pi (TCP 5007 persistent, chu kỳ 2 giây)**:
   ```json
   {"device":"esp32-01","temperature":25.5,"humidity":60.0,"soil_moisture":45.0,"pump":0,"timestamp":6000}
   ```
   - Chấp nhận linh hoạt các bí danh (`temperature`/`temp`, `air_humidity`/`humidity`/`hum`, `soil_humidity`/`soil_moisture`/`soil`, phẳng hoặc lồng trong `"sensors":{...}`).
   - Khi bật `CE224_AUTH_MODE=strict` trong `/etc/ce224/ce224.env`, bắt buộc kèm `"hmac":"<64-hex>"` tính từ `HMAC-SHA256(PSK, "<device>|<temp:.2f>|<hum:.2f>|<soil:.2f>|<timestamp>")` ([`ce224_hmac.c`](./tcp/ce224_hmac.c#L256-L282)).
3. **Orange Pi trả về / push tức thì xuống ESP32**:
   ```json
   {"pump":0,"mode":"MANUAL","auto_mode":0,"sensor_ok":1,"max_pump_sec":60,"heartbeat_timeout_sec":15,"interval":2,"face":1,"msg":"Manual mode: pump OFF by user."}
   ```
   Khi người dùng bấm nút trên LCD hoặc Web, `handle_ctrl_json_frame()` gọi ngay `push_json_to_all_esp32()` đẩy `{"cmd":"SET_MODE",...}\n` hoặc `{"cmd":"SET_MOTOR",...}\n` thẳng xuống socket TCP đang giữ kết nối mà không đợi hết chu kỳ 2 giây!

---

## 5. Module 2: SQLite WAL History & Atomic Chart Engine (`Database_manager.py` — `ce224-db.service`)

**Trách nhiệm**: Là **tác giả ghi duy nhất** xuống file cơ sở dữ liệu bền vững `/var/lib/ce224/sensor_data.db` (SQLite chế độ `WAL`) và là bộ truy vấn sinh khối nhị phân `/run/ce224/chart.bin` cho màn hình LCD. **Tuyệt đối KHÔNG ghi vào `/dev/shm/ce224_shm`** và **KHÔNG nằm trên đường tắt bơm khẩn cấp**.

### 5.1. Lược Đồ Cơ Sở Dữ Liệu SQLite WAL (`_init_schema`, dòng 240–270)

```mermaid
erDiagram
    sensor_readings {
        INTEGER id PK "AUTOINCREMENT"
        TEXT timestamp "ISO YYYY-MM-DDTHH:MM:SS (INDEX idx_timestamp)"
        REAL temperature "Nhiệt độ (C)"
        REAL air_humidity "Độ ẩm không khí (%)"
        REAL soil_humidity "Độ ẩm đất (%)"
        INTEGER face_state "0=SAD, 1=NORMAL, 2=HAPPY, 3=HOT"
        DATETIME created_at "DEFAULT CURRENT_TIMESTAMP"
    }
    watering_log {
        INTEGER id PK "AUTOINCREMENT"
        TEXT start_time "Thời điểm bơm chuyển OFF -> ON (INDEX idx_watering_start)"
        TEXT end_time "NULL khi đang tưới; cập nhật khi ON -> OFF"
        TEXT mode "AUTO hoặc MANUAL"
        TEXT source "HMI, WEB, WEB_ESTOP, TCP"
        REAL trigger_humidity "Độ ẩm đất tại thời điểm bật bơm (%)"
    }
```

### 5.2. Flow-Work Event Loop `selectors` Trong `Database_manager.py`

```mermaid
flowchart TB
    INIT["DatabaseManager.__init__()\nPRAGMA journal_mode=WAL\nPRAGMA synchronous=NORMAL\nPRAGMA busy_timeout=5000\nPRAGMA auto_vacuum=INCREMENTAL"]
    SEL["selectors.DefaultSelector\nLắng nghe /run/ce224/db.sock (0660)\nKiểm tra SO_PEERCRED cho mỗi client"]

    MSG{"Phân loại lệnh\nprocess_message()"}

    LIVE["JSON action=sensor_live\nhandle_sensor_live()"]
    PUMP_CHK{"motor_state đổi\nON <-> OFF?"}
    WLOG["record_pump_transition()\nON -> INSERT watering_log\nOFF -> UPDATE end_time"]
    THROT{"Đủ 300s (5 phút)\nCLOCK_MONOTONIC\nhoặc persist=true?"}
    CLK{"is_clock_valid()\nyear >= 2026?"}
    INS["INSERT sensor_readings\n(~288 lượt ghi/ngày)"]
    SKIP["Bỏ qua ghi Flash\n(chống sai mốc năm 1970)"]

    PEV["JSON action=pump_event\nTừ ctrl.sock HMI/Web"]
    CHART["CHART_REQ type TIME|DAYS val\nhandle_chart_req()"]
    DSAMP["Query SQLite -> Downsample max 120 điểm\nTính 6 nhãn trục X + min/max"]
    PACK["pack_chart_blob() 600 B + zlib.crc32\nwrite_chart_blob_atomic()\nchart.bin.tmp -> os.replace() -> chart.bin"]
    WAKE["notify_hmi()\nDGRAM CHART_READY seq tới hmi.sock"]

    MAINT["Bảo trì mỗi 24 giờ\nrun_maintenance()\nDELETE > 90 ngày\nincremental_vacuum(64)\nwal_checkpoint(TRUNCATE)"]

    INIT --> SEL --> MSG
    MSG -->|"sensor_live"| LIVE --> PUMP_CHK
    PUMP_CHK -->|"Có đổi cạnh"| WLOG --> THROT
    PUMP_CHK -->|"Không đổi"| THROT
    THROT -->|"Chưa đủ 5p"| SEL
    THROT -->|"Đủ 5p"| CLK
    CLK -->|"Hợp lệ"| INS --> SEL
    CLK -->|"Chưa có NTP/RTC"| SKIP --> SEL
    MSG -->|"pump_event"| PEV --> WLOG
    MSG -->|"CHART_REQ"| CHART --> DSAMP --> PACK --> WAKE --> SEL
    SEL -->|"Mỗi 86400s"| MAINT --> SEL
```

### 5.3. Các Cơ Chế Chống Lỗi Quan Trọng Trong `Database_manager.py`
- **Tính toán tiết kiệm Flash thực tế**: `2s/lần` = `43,200` giao dịch WAL/ngày; sau khi đưa trạng thái 2s lên RAM tmpfs (`live_state.json`) và giới hạn SQLite `300s/lần` (`DEFAULT_DB_INTERVAL_SEC = 300.0`), số lượt ghi giảm còn `288` lượt/ngày (**giảm 99.33%**).
- **Ghi nguyên tử `chart.bin` ([`write_chart_blob_atomic()`](./Database_manager.py#L151-L167))**: Ghi trọn 600 byte ra `/run/ce224/chart.bin.tmp` rồi gọi `os.replace()` (syscall `rename()` nguyên tử trên tmpfs POSIX), giúp `ce224_hmi` không bao giờ đọc phải nửa cũ nửa mới.
- **Bảo vệ chống đầy đĩa `ENOSPC` ([`run_maintenance()`](./Database_manager.py#L405-L420))**: Định kỳ 24 giờ tự động xóa bản ghi cũ hơn `90` ngày, thu hồi trang trống (`PRAGMA incremental_vacuum(64)`), và cắt gọn file `-wal` (`PRAGMA wal_checkpoint(TRUNCATE)`).

---

## 6. Module 3: Local LCD HMI LVGL v9.2.2 & Driver SPI/GPIO (`hmi_lvgl/` & `ili9341_demo/` — `ce224-hmi.service`)

**Trách nhiệm**: Hiển thị giao diện Tiếng Việt có dấu trên màn hình LCD 2.4" `320×240` bằng **LVGL v9.2.2** và nhận thao tác từ 4 nút nhấn vật lý (hoặc 4 nút ảo gửi từ Web Flask). Chạy bằng 2 luồng C11 tĩnh không `malloc` trên ứng dụng.

### 6.1. Kiến Trúc Đa Luồng & Vòng Lặp Chính ([`hmi_lvgl/src/main.c`](./hmi_lvgl/src/main.c))
- **Luồng 1 — Main Thread (`while (g_running)`, chu kỳ `5 ms`)**:
  1. Cập nhật đồng hồ LVGL `lv_tick_inc(delta)` theo `CLOCK_MONOTONIC`.
  2. Rút tối đa `16` sự kiện nút từ hàng đợi vòng (`btn_irq_pop()`) → đưa vào máy trạng thái `ui_screens_handle_button()`.
  3. Rút tối đa `16` gói DGRAM non-blocking từ `/run/ce224/hmi.sock` (`ipc_poll_events()`: `SENSOR_UPD`, `CHART_READY`, `CHART_ERR`, `BTN UP/DOWN/OK/ESC`) → `ui_screens_handle_ipc()`.
  4. Gọi `ui_screens_tick(now_ms)` (đồng bộ SHM mỗi `250 ms`, kiểm tra timeout ESP32 `> 15s`, timeout chờ SQLite `5s`, cập nhật đồng hồ mỗi `1s`).
  5. Gọi `lv_timer_handler()` để LVGL vẽ các vùng thay đổi (dirty rectangle) lên `g_lv_draw_buf[153600]` rồi gọi callback `ili9341_dma_lvgl_flush_cb()`.
  6. Gửi `WATCHDOG=1` mỗi `10s` tới systemd.
- **Luồng 2 — Button IRQ Thread ([`hmi_lvgl/src/btn_irq.c`](./hmi_lvgl/src/btn_irq.c#L164-L204))**:
  - Ngủ **0% CPU** trên `poll(fds, 2, 1000)` lắng nghe song song file descriptor phần cứng (`evdev_fd` nếu có `--evdev`, ngược lại tự fallback sang `gpiod_line_request_get_fd()`) và `stop_pipe[0]` để thoát sạch không treo khi nhận `SIGTERM`.
  - Lọc dội cơ khí 2 tầng: hardware debounce `20 ms` trong kernel (`gpiod_line_settings_set_debounce_period_us`) + software cooldown `80 ms`, đẩy vào static ring buffer `32` phần tử bảo vệ bằng `pthread_mutex_t`.

### 6.2. Máy Trạng Thái 10 Màn Hình LVGL ([`hmi_lvgl/ui/ui_screens.c`](./hmi_lvgl/ui/ui_screens.c#L946-L1133))

Toàn bộ 10 màn hình được tạo **1 lần duy nhất lúc khởi động** (`ui_screens_init()`), chuyển màn tức thì bằng `lv_screen_load()` không cấp phát/giải phóng widget động gây phân mảnh RAM:

```mermaid
stateDiagram-v2
    [*] --> IDLE: ui_screens_init()
    IDLE --> MAIN_MENU: OK

    MAIN_MENU --> IDLE: ESC
    MAIN_MENU --> CHART_MENU: OK (Mục 0: Xem Data)
    MAIN_MENU --> WATERING_MENU: OK (Mục 1: Tưới Cây)

    CHART_MENU --> MAIN_MENU: ESC
    CHART_MENU --> CHART_RANGE_MENU: OK (Chọn Temp / Air / Soil)

    CHART_RANGE_MENU --> CHART_MENU: ESC
    CHART_RANGE_MENU --> CHART_TIME_PICK: OK (Mục 0: Từ mốc giờ hôm nay)
    CHART_RANGE_MENU --> CHART_DAYS_PICK: OK (Mục 1: Theo số ngày 1..30)

    CHART_TIME_PICK --> CHART_RANGE_MENU: ESC (khi field == 0)
    CHART_TIME_PICK --> CHART_LOADING: OK lần 3 (Giờ->Phút->Giây)\nGửi CHART_REQ TIME tới db.sock

    CHART_DAYS_PICK --> CHART_RANGE_MENU: ESC
    CHART_DAYS_PICK --> CHART_LOADING: OK\nGửi CHART_REQ DAYS tới db.sock

    CHART_LOADING --> CHART_VIEW: IPC CHART_READY + CRC32 OK
    CHART_LOADING --> CHART_TIME_PICK: ESC (nếu đi từ TIME)
    CHART_LOADING --> CHART_DAYS_PICK: ESC (nếu đi từ DAYS)

    CHART_VIEW --> CHART_RANGE_MENU: ESC

    WATERING_MENU --> MAIN_MENU: ESC
    WATERING_MENU --> WATERING_CONTROL: OK -> Gửi SET_MODE tới ctrl.sock

    WATERING_CONTROL --> WATERING_CONTROL: UP/DOWN -> Đảo AUTO/MANUAL (ctrl.sock)\nOK -> Bật/Tắt bơm MANUAL (ctrl.sock)
    WATERING_CONTROL --> WATERING_MENU: ESC
```

### 6.3. Pipeline Hiển Thị SPI Buffered Transfer ([`hmi_lvgl/src/ili9341_dma.c`](./hmi_lvgl/src/ili9341_dma.c))

```mermaid
flowchart LR
    LV["LVGL v9.2.2\nLV_DISPLAY_RENDER_MODE_PARTIAL\ng_lv_draw_buf (153,600 B tĩnh)\nRGB565 Little-Endian"]
    ROT["ili9341_dma_flush_rect()\nXoay Landscape 320x240:\nphys_c = x, phys_p = 239 - y\n__builtin_bswap16 -> Big-Endian\nvào g_dma_tx_buf tĩnh"]
    WIN["set_window_raw() @ 2 MHz\nDC=0 (15 us) -> CASET (0x2A)\nDC=1 (15 us) -> c0..c1\nPASET (0x2B) -> phys_p0..phys_p1\nRAMWR (0x2C)"]
    SPI["spi_send_buf() @ 16 MHz\nDC=1 (15 us)\nChia chunk 4096 B (tối đa spidev.bufsiz)\nioctl(SPI_IOC_MESSAGE)"]
    KERN["Linux Kernel spidev.c\ncopy_from_user() -> bounce buffer\n-> sunxi-spi-v1.3 DMA -> LCD GRAM"]

    LV --> ROT --> WIN --> SPI --> KERN
```

- **Tại sao khởi tạo LCD không còn bị màn hình trắng sau reboot?** Trong [`init_panel_hw()`](./hmi_lvgl/src/ili9341_dma.c#L307-L388): reset cứng (`RST` thấp `50 ms`, cao `150 ms`) → `SWRESET (0x01)` → `SLPOUT (0x11)` → nạp thanh ghi nguồn/gamma/MADCTL → **xóa đen 100% 153,600 byte GRAM trước** → rồi mới gọi **`REG_DISPON (0x29)` đúng 1 lần duy nhất** (đúng datasheet ILI9341 §8.2.19).
- **Font Tiếng Việt & hiển thị số thực**: [`hmi_lvgl/tools/gen_vn_font.c`](./hmi_lvgl/tools/gen_vn_font.c) dùng `FreeType2` rasterize toàn bộ bảng chữ cái Tiếng Việt từ `DejaVuSans` thành 3 mảng C tĩnh `ui_font_vn_14/18/22.c` (`make -C hmi_lvgl fonts`). Trong [`hmi_lvgl/inc/lv_conf.h`](./hmi_lvgl/inc/lv_conf.h), **bắt buộc bật `#define LV_USE_FLOAT 1`** để `lv_label_set_text_fmt("%.1f°C", ...)` in đúng số thực thay vì chữ `f°C`.
- **Công cụ độc lập [`ili9341_demo/`](./ili9341_demo/)**: Chương trình C99 tối giản chỉ test SPI + GPIO vẽ màu/chữ lên LCD. Khi phần cứng nghi hỏng (màn trắng, tuột dây GND), chạy `ili9341_demo` giúp **tách biệt lỗi dây/màn hình khỏi lỗi LVGL/IPC** trong 5 giây.

---

## 7. Module 4: Flask Web HMI & Read-Only SQLite Explorer (`web_flask/` — `ce224-web.service`)

**Trách nhiệm**: Cung cấp giao diện Web điều khiển & giám sát chạy trực tiếp trên Orange Pi tại **`http://<IP-OrangePi>:5000`** (mặc định đang chạy tại `http://10.79.56.1:5000`), sở hữu đầy đủ chức năng của màn hình LCD 2.4" (đồng bộ 2 chiều thời gian thực) và mở rộng thêm khả năng tra cứu/xuất/truy vấn cơ sở dữ liệu SQLite an toàn.

### 7.1. Kiến Trúc Request & Bảo Mật Chiều Sâu (`web_flask/`)

```mermaid
sequenceDiagram
    participant UI as Browser (index.html + app.js + chart.js)
    participant WSGI as Waitress WSGI (run_server.py, 4 threads)
    participant APP as Flask App (app.py: CSP + CSRF + RateLimit)
    participant IPC as ipc_bridge.py
    participant REPO as db_repo.py (SQLite RO)
    participant TCP as ce224_tcp_server
    participant DB as /var/lib/ce224/sensor_data.db

    Note over UI,TCP: 1. Luồng Live Telemetry (mỗi 2s, tự dừng khi ẩn tab)
    UI->>WSGI: GET /api/live
    WSGI->>APP: Route api_live()
    APP->>IPC: read_live_state("/run/ce224/live_state.json")
    IPC-->>UI: JSON cảm biến + face_key + stale (>15s) (0 Flash I/O)

    Note over UI,TCP: 2. Luồng Điều Khiển Bơm / Chế Độ / Dừng Khẩn Cấp
    UI->>WSGI: POST /api/control/motor {motor_state: 1}
    WSGI->>APP: Kiểm tra Same-Origin CSRF + RateLimiter + Schema
    APP->>IPC: send_ctrl_cmd("/run/ce224/ctrl.sock", SET_MOTOR, source="WEB")
    IPC->>TCP: AF_UNIX SOCK_STREAM (SO_PEERCRED verified)
    TCP-->>IPC: ACK JSON (~1 ms) + push ngay xuống ESP32 + cập nhật LCD
    IPC-->>UI: 200 OK {motor_state:1, auto_mode:0, latency_ms:1.03}

    Note over UI,DB: 3. Luồng Tra Cứu & SQL Explorer Chỉ Đọc
    UI->>WSGI: POST /api/db/query {sql: "SELECT ..."}
    WSGI->>APP: Kiểm tra CSRF + SQL RateLimiter
    APP->>REPO: execute_readonly_sql() (5 lớp bảo vệ)
    REPO->>DB: URI ?mode=ro + query_only=ON + authorizer + progress_guard
    DB-->>REPO: Tối đa 500 dòng (đóng conn trong finally:)
    REPO-->>UI: 200 OK {columns, rows, elapsedMs} hoặc 403 FORBIDDEN_SQL
```

### 7.2. Cấu Trúc Mã Nguồn `web_flask/` & Hệ Thống Thiết Kế `design-system/`

| File | Vai trò cụ thể | Điểm kỹ thuật cốt lõi |
|---|---|---|
| [`web_flask/config.py`](./web_flask/config.py) | `WebConfig` dataclass | Đọc đường dẫn IPC/DB/Port từ biến môi trường (`CE224_WEB_PORT`, `CE224_DB_PATH`...). |
| [`web_flask/ipc_bridge.py`](./web_flask/ipc_bridge.py) | Cầu nối RAM tmpfs & Unix Socket | `read_live_state()` phát hiện `stale > 15s` & `waiting_first`; `send_ctrl_cmd()` đo `latency_ms`; `send_hmi_button()` bơm `BTN UP/DOWN/OK/ESC` vào `/run/ce224/hmi.sock`; `send_db_chart_sync()` gửi `CHART_REQ` sang `/run/ce224/db.sock`. |
| [`web_flask/db_repo.py`](./web_flask/db_repo.py) | Kho đọc SQLite WAL chỉ đọc | `@contextlib.contextmanager _open_readonly()` bảo đảm `conn.close()` mọi đường thoát (0 rò rỉ FD); `_downsample_rows()`; `_sanitize_csv_cell()` chặn CSV Formula Injection (`= + - @`); 5 lớp bảo vệ SQL Explorer (`_strip_single_statement`, regex leading allowlist, `?mode=ro` + `PRAGMA query_only=ON`, `_readonly_authorizer`, `_progress_guard` cắt sau 50,000 bước VM). |
| [`web_flask/app.py`](./web_flask/app.py) | Flask App Factory (`create_app()`) | Gắn headers bảo mật trên mọi response (`Content-Security-Policy: default-src 'self'; script-src 'self'; style-src 'self'`, `X-Frame-Options: DENY`, `X-Content-Type-Options: nosniff`, `Cache-Control: no-store` trên `/api/*`); `_check_same_origin()` chống LAN CSRF; `_RateLimiter`; định dạng lỗi nhất quán `{"ok":false,"error":{"code":...,"message":...}}`. |
| [`web_flask/run_server.py`](./web_flask/run_server.py) | Production WSGI runner | Khởi tạo `waitress.create_server` (không dùng Flask dev server), gọi `sd_notify("READY=1")` ngay sau khi bind cổng `5000`, luồng daemon gửi `WATCHDOG=1` mỗi 10s, xử lý `SIGTERM` sạch sẽ. |
| [`design-system/ce224-smart-irrigation/MASTER.md`](./design-system/ce224-smart-irrigation/MASTER.md) | Design System gốc (`ui-ux-pro-max`) | Sinh bộ token nền tối công nghiệp (`#0F172A`, `#1B2336`, `#22C55E`) và danh mục chống AI-slop. |
| [`web_flask/static/css/tokens.css`](./web_flask/static/css/tokens.css) & [`app.css`](./web_flask/static/css/app.css) | CSS 3 lớp (Primitives → Semantic → Component) | Dark/Light theme đạt WCAG 2.1 AA (`>= 4.5:1`), 0 giá trị hex cứng trong component, `[hidden] { display: none !important; }`, mobile-first (`375px` → `1440px`), hỗ trợ `prefers-reduced-motion`. |
| [`web_flask/templates/index.html`](./web_flask/templates/index.html) | Giao diện 4 Tab HTML5 ngữ nghĩa | 100% SVG icon nội bộ (0 emoji, 0 inline style/script, 0 CDN ngoài — chạy mượt 100% offline trên hotspot). |
| [`web_flask/static/js/api.js`](./web_flask/static/js/api.js), [`chart.js`](./web_flask/static/js/chart.js), [`app.js`](./web_flask/static/js/app.js) | Logic Frontend tách mô-đun | **0 lệnh `innerHTML`** (chống XSS tuyệt đối bằng `createElement`/`textContent`); `chart.js` vẽ SVG độ phân giải cao hỗ trợ 1 hoặc 3 đường, đường ngưỡng `30%`/`35°C`, hover + phím mũi tên `←`/`→`, zoom `+`/`-`/`0`; `app.js` đồng bộ hash `#overview`/`#control`/`#charts`/`#database`, giới hạn tối đa 2 toast. |

### 7.3. Bảng Đầy Đủ 13 API Endpoints (`web_flask/app.py`)

| Phương thức & Đường dẫn | Mục đích | Kênh nền / Cơ chế |
|---|---|---|
| `GET /` | Trang Web HMI chính (`index.html`) | Jinja2 + CSP không `unsafe-inline` |
| `GET /api/health` | Kiểm tra sức khỏe `ce224-tcp`, `SQLite RO`, `live_state.json` | `PING` qua `ctrl.sock` + `SELECT 1` |
| `GET /api/live` | Dữ liệu cảm biến & bơm thời gian thực (2s) | Đọc RAM `/run/ce224/live_state.json` |
| `POST /api/control/mode` | Chuyển `AUTO` (`1`) / `MANUAL` (`0`) | Trực tiếp `SET_MODE` → `ctrl.sock` |
| `POST /api/control/motor` | Bật/Tắt bơm (`motor_state: 0\|1`, tự ép `MANUAL`) | Trực tiếp `SET_MOTOR` → `ctrl.sock` |
| `POST /api/control/emergency-stop` | Dừng khẩn cấp (`motor=0, auto=0, source=WEB_ESTOP`) | Trực tiếp `SET_MOTOR` → `ctrl.sock` |
| `POST /api/hmi/button` | Bơm phím ảo `UP` / `DOWN` / `OK` / `ESC` lên LCD 2.4" | DGRAM `BTN <KEY>` → `hmi.sock` |
| `POST /api/hmi/chart-sync` | Đẩy yêu cầu biểu đồ từ Web sang màn hình LCD | `CHART_REQ` → `db.sock` |
| `GET /api/charts` | Dữ liệu chuỗi thời gian (`metric`, `rangeMode=TIME\|DAYS`, `days`, `startTime`) | SQLite RO + bucket downsampling |
| `GET /api/db/overview` | Dung lượng DB/WAL, số dòng 2 bảng, schema | SQLite RO (`PRAGMA journal_mode`) |
| `GET /api/db/readings` | Phân trang + lọc bảng `sensor_readings` (`from`, `to`, `faceState`) | SQLite RO parameterized query |
| `GET /api/db/watering-log` | Phân trang + lọc `watering_log` (`mode`, `source`) + tính `duration_sec` | SQLite RO parameterized query |
| `GET /api/db/export` | Tải xuống CSV (`table=sensor_readings\|watering_log`) | Escaping chống CSV Formula Injection |
| `POST /api/db/query` | Chạy câu lệnh SQL chỉ đọc tùy biến (`max 500` dòng) | 5 lớp bảo vệ RO (`403 FORBIDDEN_SQL`) |

---

## 8. Module 5: Systemd CIS Hardening, Provisioning & CI/CD Auto-Rollback (`systemd/`, `deploy/`, `Makefile`)

### 8.1. Thứ Tự Khởi Động Sau Reboot & Cô Lập Lỗi (Boot Dependency Graph)

```mermaid
flowchart LR
    TMP["systemd-tmpfiles\ndeploy/ce224-tmpfiles.conf\nTạo /run/ce224, /var/lib/ce224"]
    UDEV["udev\ndeploy/99-ce224.rules\nspidev3.0 & gpiochip0..1\nGROUP=ce224 MODE=0660"]
    TCP["1. ce224-tcp.service\nTạo /dev/shm/ce224_shm\n& /run/ce224/ctrl.sock\nREADY=1"]
    DB["2. ce224-db.service\nMở /var/lib/ce224/sensor_data.db\n& /run/ce224/db.sock"]
    HMI["3. ce224-hmi.service\nDevicePolicy=closed\nChỉ mở spidev3.0 + gpiochip0..1\n(Cô lập lỗi khỏi ce224-db!)"]
    WEB["4. ce224-web.service\nWaitress 0.0.0.0:5000\nTự khởi động multi-user.target"]

    TMP --> TCP
    UDEV --> HMI
    TCP -->|"After= / Wants="| DB
    TCP -->|"After= / Wants="| HMI
    TCP -->|"After= / Wants="| WEB
    DB -.->|"Wants= (không PartOf)"| HMI
    DB -.->|"Wants= (không PartOf)"| WEB
```

### 8.2. So Sánh Ma Trận Hardening CIS Của 4 Service

| Thuộc tính Systemd | [`ce224-tcp.service`](./systemd/ce224-tcp.service) | [`ce224-db.service`](./systemd/ce224-db.service) | [`ce224-hmi.service`](./systemd/ce224-hmi.service) | [`ce224-web.service`](./systemd/ce224-web.service) |
|---|---|---|---|---|
| `User` / `Group` / `UMask` | `ce224 / ce224 / 0027` | `ce224 / ce224 / 0027` | `ce224 / ce224 / 0027` (+ `spi gpio input`) | `ce224 / ce224 / 0027` |
| `Type` / `WatchdogSec` | `notify` / `30s` | `notify` / `30s` | `notify` / `30s` | `notify` / `30s` |
| `ReadWritePaths` | `/run/ce224 /dev/shm` | `/var/lib/ce224 /run/ce224` | `/run/ce224` | `/run/ce224 /var/lib/ce224` (*) |
| `ReadOnlyPaths` | `/etc/ce224 /opt/ce224` | `/opt/ce224` | `/dev/shm /opt/ce224` | `/opt/ce224` |
| `DevicePolicy` | Mặc định sandbox | Mặc định sandbox | **`closed`** (chỉ cấp `spidev3.0`, `gpiochip0..1`, `char-input`) | Mặc định sandbox |
| `MemoryMax` / `CPUQuota` | `64M` / `50%` | `64M` / `50%` | `64M` / `50%` | `128M` / `60%` |
| Sandboxing chung | `NoNewPrivileges=yes`, `ProtectSystem=strict`, `ProtectHome=yes`, `PrivateTmp=yes`, `ProtectKernelTunables=yes`, `ProtectKernelModules=yes`, `ProtectControlGroups=yes`, `RestrictSUIDSGID=yes`, `LockPersonality=yes` |

> **(*) Chi tiết chuyên sâu về SQLite WAL dưới `ProtectSystem=strict`**: Khi một tiến trình mở cơ sở dữ liệu SQLite đang ở chế độ WAL với URI `?mode=ro`, nhân SQLite vẫn phải `mmap(PROT_READ|PROT_WRITE)` tệp chỉ mục chia sẻ **`sensor_data.db-shm`** trong `/var/lib/ce224`. Nếu đặt `/var/lib/ce224` là `ReadOnlyPaths`, SQLite sẽ báo `attempt to write a readonly database`. Do đó `ce224-web.service` cấp `ReadWritePaths=/var/lib/ce224` ở tầng OS và khóa chặt quyền chỉ đọc ở tầng SQLite bằng `?mode=ro` + `PRAGMA query_only=ON` + `sqlite3.set_authorizer`.

### 8.3. Pipeline CI/CD Tự Động & Auto-Rollback ([`.github/workflows/ce224-ci-cd.yml`](../.github/workflows/ce224-ci-cd.yml) & [`deploy/deploy_board.sh`](./deploy/deploy_board.sh))

```mermaid
flowchart LR
    PUSH["Git Push / PR\nOrangepizero3w/**"]
    CI1["1. Static Analysis\ncppcheck --std=c11 --error-exitcode=1"]
    CI2["2. Memory Sanitizers\nASan + UBSan (x86_64)\ntcp + test_shm_layout"]
    CI3["3. ARM64 Cross-Compile\naarch64-linux-gnu-gcc\nce224_tcp_server"]
    CI4["4. DTS & Python Gate\nmake -C dts all\npy_compile + unit tests"]
    CD1["5. deploy_board.sh\nrsync -> /tmp/ce224_stage\nBackup binary cũ -> /tmp/ce224_rollback"]
    CD2["6. Native ARM64 Build\nmake tcp + hmi_lvgl\nRestart 4 systemd services"]
    SMOKE{"7. Post-Deploy Smoke Test\nsystemctl is-active (4 services)\nPING ctrl.sock & db.sock"}
    OK["DEPLOY THÀNH CÔNG"]
    RB["AUTO-ROLLBACK!\nKhôi phục binary cũ\nRestart lại service cũ"]

    PUSH --> CI1 --> CI2 --> CI3 --> CI4 --> CD1 --> CD2 --> SMOKE
    SMOKE -->|"Tất cả OK"| OK
    SMOKE -->|"Bất kỳ lỗi nào"| RB
```

---

## 9. Module 6: Chiến Lược Kiểm Thử & 7 Cạm Bẫy Thực Chiến Trên Board Thật

### 9.1. Ma Trận 6 Tầng Kiểm Thử Trong Dự Án

| Tầng | File kiểm thử | Phạm vi kiểm chứng | Lệnh chạy |
|---|---|---|---|
| **1. C11 Unit & Sanitizer** | [`tcp/test_tcp_unit.c`](./tcp/test_tcp_unit.c) | RFC 4231 HMAC-SHA256, 7 ca `sensor_diag`, `jsmn` flat/nested/malformed, ABI 128 B + CRC32 | `make -C tcp test` / `make -C tcp asan` |
| **2. ABI Binary Layout** | [`hmi_lvgl/tests/test_shm_layout.c`](./hmi_lvgl/tests/test_shm_layout.c) | Kích thước chính xác `128 B` & `600 B`, từng `offsetof`, `atomic_is_lock_free`, CRC32 `"123456789"==0xCBF43926` | `./hmi_lvgl/build/test_shm_layout` |
| **3. Flask Web TDD Suite** | [`web_flask/tests/test_web_flask.py`](./web_flask/tests/test_web_flask.py) | 15 ca test: live/stale/missing tmpfs, fake `ctrl.sock` & `hmi.sock`, CSRF `403`, CSV Formula Injection, SQL Explorer chặn `DROP/DELETE/INSERT/ATTACH/PRAGMA`, `-W error::ResourceWarning` | `python3 -W error::ResourceWarning -m unittest discover -s web_flask/tests -v` |
| **4. Board IPC & DB E2E** | [`test_ce224_hmi.py`](./test_ce224_hmi.py) | 5 ca E2E trên board thật: SHM Seqlock, `ctrl.sock` ACK (`~0.44 ms`), `chart.bin` CRC32, `hmi.sock` | `python3 test_ce224_hmi.py` |
| **5. Team Integration & Load** | [`test_team_integration.py`](./test_team_integration.py) | T1..T5: UDP 5000 Discovery + TCP 5007 + Plausibility Fault + ESP32 AUTO Delegation + 200 đọc WAL đồng thời + 200 đọc tmpfs đồng thời | `python3 test_team_integration.py` |
| **6. Post-Reboot & Live Browser QA** | [`manual_verify_after_reboot.py`](./manual_verify_after_reboot.py) + trình duyệt thật | Kiểm tra 4 service sau reboot, đồng hồ, SHM sống; kiểm thử bấm trực tiếp toàn bộ nút trên `http://10.79.56.1:5000` (0 lỗi console, 0 lỗi CSP, 0 tràn ngang 375px/1440px) | `python3 manual_verify_after_reboot.py` |

### 9.2. 7 Cạm Bẫy Thực Chiến Đã Gặp & Khắc Phục (Bài Học Xương Máu Cho Kỹ Sư Nhúng)

1. **`LV_USE_FLOAT 0` làm LVGL in `"f°C"` thay vì `"25.6°C"`**: Khi dùng `LV_STDLIB_BUILTIN`, LVGL tắt định dạng `%f` nếu `LV_USE_FLOAT == 0`. Đã bật `#define LV_USE_FLOAT 1` trong [`hmi_lvgl/inc/lv_conf.h`](./hmi_lvgl/inc/lv_conf.h).
2. **Màn hình trắng sau reboot**: Nguyên nhân kép gồm gọi `REG_DISPON` 2 lần trước khi xóa GRAM và ép SPI `24 MHz` trên dây DuPont dài gây trượt bit lệnh. Đã đưa về mặc định `16 MHz`, chunk `4096 B`, DC guard `15 µs`, và chỉ gọi `REG_DISPON` đúng 1 lần sau khi xóa sạch GRAM ([`ili9341_dma.c`](./hmi_lvgl/src/ili9341_dma.c#L373-L384)).
3. **Padding ẩn 4 byte trong `ce224_shm_t` bị `_Static_assert` bắt tại compile-time**: `uint64_t` buộc căn lề 8 byte cho `ce224_shm_payload_t`, sinh khoảng trống sau `seq` (4 B) làm sai lệch với Python `struct`. Đã chèn tường minh `uint32_t reserved0` ở offset 4 ([`ce224_ipc.h`](./hmi_lvgl/inc/ce224_ipc.h#L123-L125)).
4. **ASan không chạy được trên Kernel ARM64 39-bit VA (`CONFIG_ARM64_VA_BITS=39`)**: GCC AddressSanitizer mặc định dùng địa chỉ shadow 48-bit (`0x500000000000`) sẽ crash ngay lúc nạp trên kernel 39-bit của Allwinner A733. Giải pháp: chạy **`-fsanitize=undefined` (UBSan)** trực tiếp trên board ARM64 và chạy full **ASan + UBSan** trên runner x86_64 CI.
5. **`with sqlite3.connect(...) as conn:` không hề đóng file descriptor**: Trong Python, context manager của `sqlite3.Connection` chỉ commit/rollback chứ không gọi `conn.close()`, để lộ `ResourceWarning: unclosed database`. Đã bọc bằng `@contextlib.contextmanager` gọi `conn.close()` trong `finally:` ([`db_repo.py`](./web_flask/db_repo.py#L56-L69)) và khóa kiểm thử bằng `-W error::ResourceWarning`.
6. **Chữ ký `gpiod_line_settings_set_active_low()` trả về `void` trên `libgpiod v2` ARM64**: Không được so sánh `< 0` trong điều kiện `if`; phải gọi tách dòng ([`btn_irq.c`](./hmi_lvgl/src/btn_irq.c#L287)).
7. **CSS `.field-row { display: flex; }` ghi đè thuộc tính HTML `hidden`**: Khiểm thử trình duyệt thật phát hiện thanh lọc `TIME` vẫn hiện ở chế độ `DAYS` dù DOM đã gắn `hidden`. Đã thêm quy tắc toàn cục `[hidden] { display: none !important; }` trong [`app.css`](./web_flask/static/css/app.css#L7-L9).

---

## 10. Lộ Trình Tự Code Tay Lại Toàn Bộ Hệ Thống Từ Con Số 0 (8 Giai Đoạn)

Nếu bạn muốn **tự tay code lại toàn bộ hệ thống này từ trang trắng** và hiểu sâu đến từng dòng lệnh, hãy làm đúng theo 8 bước xếp tầng từ dưới lên trên (mỗi bước xong đều có bài kiểm chứng độc lập):

```bash
# Chuẩn bị 1 lần trên board Orange Pi Zero 3W:
sudo bash /opt/ce224/deploy/install_board.sh
```

| Giai đoạn | Việc cần tự code lại | File tham chiếu gốc | Lệnh build & tự kiểm chứng ngay |
|---|---|---|---|
| **Bước 1: Đánh thức LCD** | Viết driver SPI `/dev/spidev3.0` + `libgpiod v2` điều khiển `DC/RST`, khởi tạo ILI9341 và tô màu test. | [`ili9341_demo/ili9341.c`](./ili9341_demo/ili9341.c), [`ili9431_work.md`](./ili9341_demo/ili9431_work.md) | `make -C ili9341_demo && ./ili9341_demo/ili9341_demo` |
| **Bước 2: Chốt hợp đồng ABI** | Định nghĩa `ce224_shm_t` (128 B), `ce224_chart_blob_t` (600 B), `_Static_assert` và hàm `ce224_crc32()`. | [`hmi_lvgl/inc/ce224_ipc.h`](./hmi_lvgl/inc/ce224_ipc.h), [`test_shm_layout.c`](./hmi_lvgl/tests/test_shm_layout.c) | `make -C hmi_lvgl build/test_shm_layout && ./hmi_lvgl/build/test_shm_layout` |
| **Bước 3: Xây Gateway C11** | Code `sensor_diag.c` → `ce224_hmac.c` → tích hợp `jsmn.h` → vòng lặp `poll()` trong `server_tcp.c` (UDP 5000, TCP 5007, `ctrl.sock`, Single-Writer SHM, `live_state.json`). | [`tcp/sensor_diag.c`](./tcp/sensor_diag.c), [`tcp/ce224_hmac.c`](./tcp/ce224_hmac.c), [`tcp/server_tcp.c`](./tcp/server_tcp.c) | `make -C tcp all check test` *(GCC flags: `-std=c11 -Wall -Wextra -Werror -Wconversion -Wshadow`)* |
| **Bước 4: Xây SQLite WAL & Chart** | Code `Database_manager.py`: WAL 5p/lần, `watering_log`, `selectors` trên `db.sock`, đóng gói `chart.bin` + CRC32 + `os.replace()`. | [`Database_manager.py`](./Database_manager.py) | `python3 test_ce224_hmi.py --unit-only` |
| **Bước 5: Xây LVGL 10 Màn Hình** | Tải LVGL `v9.2.2`, sinh font VN (`gen_vn_font.c`), bật `LV_USE_FLOAT 1`, ghép `ili9341_dma.c` + `btn_irq.c` + `ipc_client.c` + `ui_screens.c` + `main.c`. | [`hmi_lvgl/src/`](./hmi_lvgl/src/), [`hmi_lvgl/ui/ui_screens.c`](./hmi_lvgl/ui/ui_screens.c) | `make -C hmi_lvgl fetch-lvgl all check` |
| **Bước 6: Xây Web Flask HMI** | Code `config.py` → `ipc_bridge.py` → `db_repo.py` → `app.py` → `run_server.py` theo TDD (`test_web_flask.py`), sau đó dựng UI `index.html` + `tokens.css`/`app.css` + `api.js`/`chart.js`/`app.js`. | [`web_flask/`](./web_flask/), [`design-system/`](./design-system/ce224-smart-irrigation/MASTER.md) | `python3 -W error::ResourceWarning -m unittest discover -s web_flask/tests -v` |
| **Bước 7: Đóng Gói Systemd & DTS** | Viết 3 overlay `dts/*.dts`, rule `99-ce224.rules`, `ce224-tmpfiles.conf`, 4 file `systemd/ce224-*.service` hardened và chạy `deploy_board.sh`. | [`dts/`](./dts/), [`deploy/`](./deploy/), [`systemd/`](./systemd/) | `make dts && bash deploy/deploy_board.sh orangepi@10.79.56.1` |
| **Bước 8: Khám Nghiệm Bản Đồ Code** | Mở đồ thị tương tác [`graphify-out/graph.html`](./graphify-out/graph.html) trên trình duyệt để lần theo từng nhánh gọi hàm, cụm module và điểm nối IPC giữa C11 ↔ Python ↔ JS. | [`graphify-out/GRAPH_REPORT.md`](./graphify-out/GRAPH_REPORT.md) | Mở `graphify-out/graph.html` hoặc chạy `graphify query "<câu hỏi>"` |

---

## 11. Phụ Lục Phản Biện Hội Đồng & Phỏng Vấn Kỹ Sư Nhúng (Q&A Kèm Lệnh Chứng Minh Sống)

Đây là **8 câu hỏi khó nhất** mà hội đồng chấm đồ án hoặc Senior Embedded Engineer / HR kỹ thuật sẽ hỏi xoáy, kèm câu trả lời sắc bén và lệnh kiểm chứng trực tiếp trên board:

1. **Hỏi: "Tại sao hệ thống dùng Seqlock trên ARM64 mà không dùng `pthread_mutex_t` đặt trong Shared Memory?"**
   - **Đáp**: Reader (`ce224_hmi`) mở `/dev/shm/ce224_shm` ở chế độ **`O_RDONLY`** (và systemd khóa `ReadOnlyPaths=/dev/shm`), nên Reader không bao giờ có thể làm hỏng bộ nhớ hoặc giữ chết mutex làm treo `ce224_tcp_server` (Single-Writer lock-free). Trên ARM64, tính nhất quán được đảm bảo ở mức phần cứng nhờ cặp `memory_order_release` (`STLR` tại [`server_tcp.c:281`](./tcp/server_tcp.c#L281)) và `memory_order_acquire` (`LDAR` tại [`ipc_client.c:169`](./hmi_lvgl/src/ipc_client.c#L169)).
   - **Chứng minh sống**: `./hmi_lvgl/build/test_shm_layout` → in `shm_sizeof=128`, `atomic_lock_free=1`.

2. **Hỏi: "Nếu tiến trình Python `Database_manager.py` bị crash hoặc đang bận truy vấn SQLite nặng, người dùng có tắt được máy bơm khẩn cấp không?"**
   - **Đáp**: **Tắt được trong `< 1 ms`**. Đường điều khiển an toàn trên cả LCD và Web đi trực tiếp tới `ce224_tcp_server` (C11) qua `/run/ce224/ctrl.sock`, hoàn toàn độc lập với `ce224-db.service`.
   - **Chứng minh sống**:
     ```bash
     sudo systemctl stop ce224-db.service
     # Bấm "Dừng Khẩn Cấp" trên http://10.79.56.1:5000 hoặc LCD -> vẫn nhận ACK ~1 ms!
     sudo systemctl start ce224-db.service
     ```

3. **Hỏi: "Các bạn nói bảo vệ thẻ nhớ Flash, vậy 2 giây một lần Web Flask lấy dữ liệu mới ở đâu? Có ghi SQLite không?"**
   - **Đáp**: **Không ghi 1 byte nào xuống Flash**. `ce224_tcp_server` ghi `/run/ce224/live_state.json.tmp` rồi `rename()` sang `/run/ce224/live_state.json` nằm hoàn toàn trên **RAM tmpfs (`/run`)**. SQLite trên Flash (`/var/lib/ce224/sensor_data.db`) chỉ ghi `sensor_readings` 5 phút/lần (`~288` lượt/ngày) và chỉ ghi `watering_log` khi trạng thái bơm thực sự đổi cạnh `ON↔OFF`.
   - **Chứng minh sống**: `df -T /run/ce224 /dev/shm` (hiển thị `tmpfs`) và kiểm tra `stat /var/lib/ce224/sensor_data.db-wal` không tăng kích thước mỗi 2 giây.

4. **Hỏi: "Nếu `ce224-tcp` bị kill rồi systemd tự khởi động lại, màn hình LCD có bị treo vào vùng nhớ cũ (orphan inode) không?"**
   - **Đáp**: **Không**. `ce224_hmi` lưu `g_shm_ino` lúc `mmap` và định kỳ mỗi 8 lần đọc gọi `stat("/dev/shm/ce224_shm")` ([`ipc_client.c:57-71`](./hmi_lvgl/src/ipc_client.c#L57-L71)); ngay khi phát hiện `st_ino` thay đổi, nó tự `munmap` và `shm_open` gắn lại inode mới.

5. **Hỏi: "Nếu mất Internet ở nhà kính làm hệ thống khởi động lại về năm 1970, rồi 5 phút sau có NTP nhảy giờ tới năm 2026 thì bộ phát hiện ESP32 OFFLINE 15 giây có bị báo giả không? Và SQLite có bị rác năm 1970 không?"**
   - **Đáp**: **Cả hai đều miễn nhiễm**. Bộ đếm `15s` OFFLINE dùng **`CLOCK_MONOTONIC`** (`sensor_mono_ms`, không bao giờ nhảy theo giờ hệ thống). Còn `Database_manager.py` chặn `INSERT sensor_readings` khi `year < 2026` ([`Database_manager.py:302-309`](./Database_manager.py#L302-L309)), đồng thời hệ thống có `fake-hwclock` và sẵn overlay `dts/ce224-ds3231-rtc.dts` cho RTC pin cứng.

6. **Hỏi: "Làm sao ngăn một user hoặc tiến trình lạ trên Linux gửi lệnh bật bơm trái phép vào `/run/ce224/ctrl.sock`, hay hacker mở Web gõ `DROP TABLE` vào ô SQL Explorer?"**
   - **Đáp**:
     - Tầng Unix Socket: `/run/ce224/ctrl.sock` đặt quyền `0660 ce224:ce224`, cộng thêm `accept_ctrl_client()` kiểm tra **`SO_PEERCRED`** do chính nhân Linux cung cấp (`uid == 0 || uid == ce224 || gid == ce224`, [`server_tcp.c:775-784`](./tcp/server_tcp.c#L775-L784)).
     - Tầng Web Flask: mọi `POST` bị chặn chéo nguồn (Same-Origin CSRF `403`), rate limit, CSP không `unsafe-inline`; riêng `/api/db/query` áp dụng **5 lớp chỉ đọc** gồm `sqlite3.set_authorizer` chặn toàn bộ DDL/DML/`ATTACH`/`PRAGMA` ghi và `set_progress_handler` cắt sau 50,000 bước VM.
   - **Chứng minh sống**: Nhập `DROP TABLE sensor_readings;` trên Tab 4 SQL Explorer → bị trả về `403 FORBIDDEN_SQL`.

7. **Hỏi: "Tại sao Web Flask đọc SQLite cùng lúc với `Database_manager.py` đang ghi mà không bị lỗi `database is locked`?"**
   - **Đáp**: Cơ sở dữ liệu chạy chế độ **`PRAGMA journal_mode=WAL`** (Write-Ahead Logging: cho phép nhiều tiến trình đọc đồng thời với 1 tiến trình ghi mà không khóa lẫn nhau), kèm `PRAGMA busy_timeout=5000` và kiểm thử tải thực tế 200 luồng đọc song song (`T5` trong [`test_team_integration.py`](./test_team_integration.py)) đạt **0 lỗi**.

8. **Hỏi: "Tại sao các bạn không chạy SPI ở `24 MHz` với 1 `ioctl` 153 KB như nhiều bài viết trên mạng, và `spidev` có phải Zero-Copy không?"**
   - **Đáp**: Trong Linux `drivers/spi/spidev.c`, `ioctl(SPI_IOC_MESSAGE)` luôn gọi `copy_from_user()` chép vào kernel bounce buffer trước khi giao DMA — nên gọi đúng thuật ngữ là **Buffered/Chunked Userspace SPI Transfer**. Trên dây DuPont thực tế chưa có trở phối hợp trở kháng, `16 MHz` + chunk `4096 B` + `DC guard 15 µs` đảm bảo 100% không rách khung/màn trắng; khi làm mạch PCB chuẩn SI (dây `< 10 cm`, trở nối tiếp `33 Ω` trên SCK/MOSI, tụ lọc `100 nF // 10 µF`), chỉ cần đổi tham số khởi chạy `--speed 24000000 --chunk 163840` mà không phải sửa 1 dòng code nào.

---

## Lệnh Vận Hành & Gỡ Lỗi Nhanh Trên Board (`orangepi@10.79.56.1`)

```bash
# 1. Xem trạng thái cả 4 service (phải đều active & enabled)
systemctl status ce224-tcp ce224-db ce224-hmi ce224-web --no-pager

# 2. Xem nhật ký trực tiếp (journald) của từng tiến trình
journalctl -u ce224-tcp -u ce224-db -u ce224-hmi -u ce224-web -f

# 3. Kiểm tra nhanh RAM tmpfs, socket IPC & độ trễ Web API
ls -la /dev/shm/ce224_shm /run/ce224/
cat /run/ce224/live_state.json
curl -sS http://127.0.0.1:5000/api/health

# 4. Chạy lại toàn bộ chất lượng code & kiểm thử
cd /opt/ce224
make check
make test
python3 test_ce224_hmi.py
python3 test_team_integration.py
```
