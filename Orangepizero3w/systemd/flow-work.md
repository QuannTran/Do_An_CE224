# Flow-Work Thư Mục `systemd/` — Khởi Chạy Hardened Non-Root & Watchdog (CE224 v2)

Thư mục `C:\Users\Quan\Documents\Do_An_CE224\Orangepizero3w\systemd\` chứa 4 unit file chuẩn **CIS Linux Benchmark** (không chạy `root`, cô lập hệ thống tệp và giới hạn thiết bị/tài nguyên).

---

## 1. Những Gì Đã Nâng Cấp Trong v2

- **Thứ tự khởi động mới**: **`ce224-tcp.service` chạy đầu tiên** (vì là chủ sở hữu Single-Writer của `/dev/shm/ce224_shm` và `/run/ce224/ctrl.sock`); `ce224-db.service` và `ce224-hmi.service` khai báo `After=ce224-tcp.service`.
- **Cô lập lỗi an toàn**: `ce224-hmi.service` **không** đặt `PartOf=ce224-db.service`, đảm bảo nếu Python `ce224-db` dừng/crash thì LCD vẫn chạy bình thường để người dùng tắt bơm trực tiếp qua `ce224-tcp`.
- **Hardening đầy đủ trên cả 4 service**:
  - `User=ce224`, `Group=ce224`, `UMask=0027`, `RuntimeDirectory=ce224`, `RuntimeDirectoryMode=0750`, `RuntimeDirectoryPreserve=yes`.
  - `NoNewPrivileges=yes`, `ProtectSystem=strict`, `ProtectHome=yes`, `PrivateTmp=yes`, `ProtectKernelTunables=yes`, `ProtectKernelModules=yes`, `ProtectControlGroups=yes`, `RestrictSUIDSGID=yes`, `LockPersonality=yes`.
  - `MemoryMax=64M` (`128M` cho `ce224-web.service`), `CPUQuota=50%` (`60%` cho web), `Type=notify`, `WatchdogSec=30`, `Restart=always`, `RestartSec=2`.
  - `ce224-hmi.service` đặt `DevicePolicy=closed` chỉ cấp đúng `/dev/spidev3.0`, `/dev/gpiochip0..1`, `char-input` và `ReadOnlyPaths=/dev/shm`.

---

## 2. Thứ Tự Đọc File Trong `systemd/` (Đầy Đủ 100% — 4 File)

1. **[`ce224-tcp.service`](./ce224-tcp.service)** — Khởi chạy đầu tiên (`/opt/ce224/tcp/ce224_tcp_server`), tạo SHM 128 B (`0640`) & `/run/ce224/ctrl.sock`.
2. **[`ce224-db.service`](./ce224-db.service)** — Chạy `/opt/ce224/Database_manager.py` với `StateDirectory=ce224` (`/var/lib/ce224/sensor_data.db`).
3. **[`ce224-hmi.service`](./ce224-hmi.service)** — Chạy `/opt/ce224/hmi_lvgl/ce224_hmi --speed 16000000 --chunk 4096` với `DevicePolicy=closed`.
4. **[`ce224-web.service`](./ce224-web.service)** — Chạy `/opt/ce224/web_flask/run_server.py` (Waitress WSGI trên `0.0.0.0:5000`, tự bật khi khởi động máy qua `multi-user.target`).
