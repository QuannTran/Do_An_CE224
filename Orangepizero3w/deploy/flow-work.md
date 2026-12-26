# Flow-Work Thư Mục `deploy/` — Provisioning Bảo Mật & Tự Động Hóa CI/CD Lên Orange Pi Zero 3W

Thư mục `C:\Users\Quan\Documents\Do_An_CE224\Orangepizero3w\deploy\` thay thế hoàn toàn anti-pattern "copy tay 2 chiều sang thư mục gương `ce224_hmi/`" bằng quy trình **Infrastructure-as-Code + CI/CD tự động có Smoke Test và Auto-Rollback**.

---

## 1. Những Gì Đã Code / Đã Làm

- **`99-ce224.rules`**: Udev rules cấp quyền `0660` cho nhóm không đặc quyền `ce224` trên `/dev/spidev3.0`, `/dev/gpiochip0..1` và tạo symlink `/dev/input/ce224-keys` khi nạp DT overlay `gpio-keys`.
- **`ce224-tmpfiles.conf`**: Tự động tạo `/run/ce224`, `/var/lib/ce224`, `/etc/ce224` đúng quyền sở hữu `ce224:ce224` (`0750`) khi boot.
- **`install_board.sh`**: Script provisioning idempotent chạy 1 lần trên board: tạo user `ce224`, cài gói phụ thuộc, đặt múi giờ `Asia/Ho_Chi_Minh`, bật `systemd-timesyncd` + `fake-hwclock`, sinh khóa HMAC 256-bit `/etc/ce224/psk.key` (`0640`), di trú DB cũ sang `/var/lib/ce224/sensor_data.db`, và cài đặt udev/tmpfiles/systemd.
- **`deploy_board.sh`**: Script CD triển khai tự động qua `rsync --delete` (bỏ qua `build/`, `lvgl/`, `*.db*`), sao lưu binary cũ sang `/tmp/ce224_rollback/`, biên dịch native ARM64 + chạy `test_tcp_unit` + `test_shm_layout`, restart 3 service đúng thứ tự, chạy Smoke Test trên `/run/ce224/ctrl.sock` & `/run/ce224/db.sock`, và **tự động rollback** nếu bất kỳ service nào không healthy.

---

## 2. Các Problem Được Giải Quyết & Lý Do Chọn Cách Này

- **Giải quyết Lỗi #5 (Chạy root & quyền `0666`)**: Nhờ `99-ce224.rules` + `install_board.sh`, toàn bộ hệ thống chạy dưới `User=ce224` đạt chuẩn CIS Linux Benchmark.
- **Giải quyết Lỗi #6 (Version Drift khi copy tay)**: Chỉ có duy nhất 1 nguồn sự thật trong Git; `make deploy` đẩy sạch code lên `/opt/ce224/` trong vài giây.
- **Giải quyết Lỗi #4 (Mất giờ UTC/NTP)**: Cấu hình tự động `Asia/Ho_Chi_Minh` + `fake-hwclock` + `systemd-timesyncd`.

---

## 3. Tương Tác Với Các Thư Mục Con Khác

- Gọi build của `tcp/` và `hmi_lvgl/` (tự chạy `fetch-lvgl` tag `v9.2.2` trên board).
- Cài đặt 3 file unit từ `systemd/` vào `/etc/systemd/system/`.
- Được gọi bởi root `../Makefile` (`make deploy`, `make install-board`) và pipeline GitHub Actions `../../.github/workflows/ce224-ci-cd.yml`.

---

## 4. Thứ Tự Đọc File Trong `deploy/` (Đầy Đủ 100% — 4 File)

1. **[`99-ce224.rules`](./99-ce224.rules)** — Quyền thiết bị SPI / GPIO / Input cho nhóm `ce224`.
2. **[`ce224-tmpfiles.conf`](./ce224-tmpfiles.conf)** — Khởi tạo `/run/ce224` & `/var/lib/ce224` lúc boot.
3. **[`install_board.sh`](./install_board.sh)** — Cài đặt nền tảng 1 lần trên Orange Pi Zero 3W.
4. **[`deploy_board.sh`](./deploy_board.sh)** — Luồng CD `rsync` → build → test → restart → smoke test → auto-rollback.
