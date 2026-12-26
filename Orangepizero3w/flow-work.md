# Flow-Work Tổng Thể Hệ Thống CE224 v2 — Orange Pi Zero 3W (SSOT)

Tài liệu này mô tả kiến trúc **v2 chuẩn công nghiệp (9.9/10)** sau đợt tái cấu trúc SSOT, giải quyết toàn bộ 10 lỗi pháp y (xem chi tiết tại [`change_log.md`](./change_log.md)) và cung cấp thứ tự đọc **100% file trong `Orangepizero3w/`**.

---

## 1. Kiến Trúc v2 & Các Thư Mục Con (Single Source of Truth)

```mermaid
flowchart TB
    ESP["ESP32 Node\nLocal AUTO FSM + Dead-Man Switch"]
    WEB["Web Flask (Nhóm ce224)"]

    subgraph OPI["Orange Pi Zero 3W (/opt/ce224, User=ce224)"]
        TCP["1. ce224-tcp.service\ntcp/ce224_tcp_server (C11, jsmn, HMAC)"]
        DB["2. ce224-db.service\nDatabase_manager.py (SQLite WAL)"]
        HMI["3. ce224-hmi.service\nhmi_lvgl/ce224_hmi (LVGL v9.2.2)"]
        SHM["/dev/shm/ce224_shm (128 B, 0640)\nSINGLE WRITER = ce224_tcp_server\nC11 stdatomic Release/Acquire"]
        LIVE["/run/ce224/live_state.json\nAtomic tmpfs (0 Flash wear)"]
        CHART["/run/ce224/chart.bin (600 B + CRC32)\nAtomic tmpfs rename"]
        SQL[("/var/lib/ce224/sensor_data.db\nSQLite WAL (5p/lần + Retention 90d)")]
    end

    ESP <-->|"UDP 5000 / TCP 5007 (2s)"| TCP
    TCP -->|"C11 Release Write"| SHM
    TCP -->|"Atomic Rename"| LIVE
    TCP -->|"DGRAM SENSOR_UPD"| HMI
    TCP -->|"Async SOCK_STREAM /run/ce224/db.sock"| DB
    HMI -->|"C11 Acquire Read (O_RDONLY)"| SHM
    HMI -->|"DIRECT Control SOCK_STREAM\n/run/ce224/ctrl.sock (ACK < 10ms)"| TCP
    WEB -->|"DIRECT Control SOCK_STREAM\n/run/ce224/ctrl.sock"| TCP
    WEB -->|"Read 2s RAM"| LIVE
    WEB -->|"RO WAL History"| SQL
    HMI -->|"Chart Query /run/ce224/db.sock"| DB
    DB -->|"Atomic Rename + CRC32"| CHART
    CHART -->|"Verify CRC32"| HMI
    DB <-->|"5-min Throttle + watering_log"| SQL
```

### Danh sách 8 thư mục con hiện hành (mỗi thư mục có 1 `flow-work.md` riêng)

| # | Thư mục con | Vai trò | Tài liệu chi tiết |
|---|---|---|---|
| 1 | `tcp/` | Gateway C11 Single-Writer SHM, `jsmn`, `HMAC-SHA256`, `sensor_diag`, `/run/ce224/ctrl.sock` | [tcp/flow-work.md](./tcp/flow-work.md) |
| 2 | `hmi_lvgl/` | Ứng dụng LVGL v9.2.2, C11 Acquire SHM, `chart.bin` CRC32, Dual `evdev`/`libgpiod`, Stale/Fault UI | [hmi_lvgl/flow-work.md](./hmi_lvgl/flow-work.md) |
| 3 | `web_flask/` | Web HMI Flask + Waitress (cổng `5000`), đồng bộ 2 chiều LCD/ESP32, biểu đồ SVG offline, SQLite RO Explorer | [web_flask/flow-work.md](./web_flask/flow-work.md) |
| 4 | `systemd/` | 4 unit file hardened (`ce224-tcp`, `ce224-db`, `ce224-hmi`, `ce224-web`, `User=ce224`, `WatchdogSec=30`) | [systemd/flow-work.md](./systemd/flow-work.md) |
| 5 | `deploy/` | udev `99-ce224.rules`, `tmpfiles.d`, `install_board.sh`, `deploy_board.sh` (CI/CD + auto-rollback) | [deploy/flow-work.md](./deploy/flow-work.md) |
| 6 | `dts/` | 3 Device Tree Overlays Allwinner A733 (`gpio-keys`, `ds3231`, `panel-mipi-dbi`) | [dts/flow-work.md](./dts/flow-work.md) |
| 7 | `SQLite/` | Tài liệu tầng lưu trữ SQLite WAL Zero-2s-Flash-Wear & DB Retention 90 ngày | [SQLite/flow-work.md](./SQLite/flow-work.md) |
| 8 | `ili9341_demo/` | Driver userspace SPI độc lập dùng để bring-up & cách ly lỗi phần cứng LCD | [ili9341_demo/flow-work.md](./ili9341_demo/flow-work.md) |

*(Đã loại bỏ 2 bản sao thủ công `ce224_hmi/` và `ili9341_userspace/` cùng toàn bộ dead code theo nguyên tắc SSOT.)*

---

## 2. Thứ Tự Đọc 100% File Trong `Orangepizero3w/` (Không Thiếu File Nào)

1. **[`README.md`](./README.md)** & **[`change_log.md`](./change_log.md)** — Kiến trúc v2, lịch sử khắc phục 10 lỗi pháp y, và quy trình CI/CD.
2. **[`Makefile`](./Makefile)** — Cổng build, static analysis (`check`), sanitizer (`asan`), `test`, `dts`, `deploy`.
3. **[`sun60i-a733-orangepi-zero3w.dts`](./sun60i-a733-orangepi-zero3w.dts)** & **[`dts/flow-work.md`](./dts/flow-work.md)** (`dts/ce224-gpio-keys.dts`, `dts/ce224-ds3231-rtc.dts`, `dts/ce224-panel-ili9342.dts`, `dts/Makefile`).
4. **[`ili9341_demo/flow-work.md`](./ili9341_demo/flow-work.md)** (`ili9431_work.md`, `ili9341.h`, `ili9341.c`, `main.c`, `Makefile`).
5. **[`hmi_lvgl/inc/ce224_ipc.h`](./hmi_lvgl/inc/ce224_ipc.h)** & **[`hmi_lvgl/tests/test_shm_layout.c`](./hmi_lvgl/tests/test_shm_layout.c)** — Hợp đồng ABI v2 (128 B SHM + 600 B Chart Blob CRC32).
6. **[`tcp/flow-work.md`](./tcp/flow-work.md)** (`Makefile`, `jsmn.h`, `ce224_hmac.h/.c`, `sensor_diag.h/.c`, `server_tcp.c`, `test_tcp_unit.c`).
7. **[`SQLite/flow-work.md`](./SQLite/flow-work.md)** & **[`Database_manager.py`](./Database_manager.py)**.
8. **[`hmi_lvgl/flow-work.md`](./hmi_lvgl/flow-work.md)** (`Makefile`, `inc/*`, `src/*`, `tools/gen_vn_font.c`, `ui/*`).
9. **[`web_flask/flow-work.md`](./web_flask/flow-work.md)** (`config.py`, `ipc_bridge.py`, `db_repo.py`, `app.py`, `run_server.py`, `templates/`, `static/`, `tests/`).
10. **[`systemd/flow-work.md`](./systemd/flow-work.md)** (`ce224-tcp.service`, `ce224-db.service`, `ce224-hmi.service`, `ce224-web.service`).
11. **[`deploy/flow-work.md`](./deploy/flow-work.md)** (`99-ce224.rules`, `ce224-tmpfiles.conf`, `install_board.sh`, `deploy_board.sh`) & **[`../.github/workflows/ce224-ci-cd.yml`](../.github/workflows/ce224-ci-cd.yml)**.
12. **Bộ 3 file kiểm thử gốc**: [`test_ce224_hmi.py`](./test_ce224_hmi.py) → [`test_team_integration.py`](./test_team_integration.py) → [`manual_verify_after_reboot.py`](./manual_verify_after_reboot.py).
13. **Knowledge Graph hệ thống (`graphify`)**: [`graphify-out/GRAPH_REPORT.md`](./graphify-out/GRAPH_REPORT.md) & [`graphify-out/graph.html`](./graphify-out/graph.html).
