# Flow-Work Thư Mục `hmi_lvgl/` — CE224 v2 LVGL HMI (C11 Atomic SHM, Direct Control, Dual IRQ)

Thư mục `C:\Users\Quan\Documents\Do_An_CE224\Orangepizero3w\hmi_lvgl\` là **cây mã nguồn duy nhất (SSOT)** của tiến trình **`ce224_hmi`** (`ce224-hmi.service`).

---

## 1. Những Gì Đã Code / Nâng Cấp Trong v2

- **C11 `<stdatomic.h>` Acquire Seqlock + Tự Phục Hồi Orphan Inode (`src/ipc_client.c`, `inc/ce224_ipc.h`)**: Đọc `/dev/shm/ce224_shm` (128 B, `O_RDONLY`) bằng `memory_order_acquire` (`LDAR` trên ARM64), định kỳ kiểm tra `st_ino` tự gắn lại nếu `ce224-tcp` tạo lại SHM.
- **Đường Điều Khiển Bơm Trực Tiếp (`ipc_client.c`)**: Gửi `SET_MODE` / `SET_MOTOR` qua Unix `SOCK_STREAM` `/run/ce224/ctrl.sock` trực tiếp tới `ce224_tcp_server` (chờ ACK `< 50 ms`), loại bỏ hoàn toàn Python khỏi đường tắt bơm.
- **Đọc Biểu Đồ Nguyên Tử Kèm CRC32**: Gửi `CHART_REQ` qua `/run/ce224/db.sock` (`SOCK_STREAM`) và đọc `/run/ce224/chart.bin` (600 B) có kiểm tra `magic` + **IEEE 802.3 CRC32**.
- **Giao Diện Fail-Safe (`ui/ui_screens.c`, `inc/lv_conf.h`)**: Bật `#define LV_USE_FLOAT 1`, bổ sung `FACE_FAULT` hiển thị đỏ **`MẤT KẾT NỐI ESP32`** (khi quá `15s` theo `CLOCK_MONOTONIC`), hiển thị lý do lỗi cảm biến (`TUOT/CHAP CAM BIEN DAT`, `LOI DHT22`), và báo lỗi nếu mất ACK từ `ctrl.sock`.
- **Buffered Userspace SPI Sạch (`src/ili9341_dma.c`, `src/main.c`)**: Bỏ lệnh `REG_DISPON` thừa (chỉ gọi đúng 1 lần sau khi xóa sạch GRAM), mặc định an toàn `--speed 16000000 --chunk 4096` (nâng được `--speed 24000000 --chunk 163840` khi có mạch chuẩn SI `33 Ω` + `100 nF/10 µF`).
- **Dual-Backend Nút Nhấn (`src/btn_irq.c`)**: Hỗ trợ `--evdev /dev/input/ce224-keys` (khi nạp DT overlay `dts/ce224-gpio-keys.dts`) và tự động chạy `libgpiod v2` hardware IRQ (GPIO `97..100`) trên kernel stock.

---

## 2. Tương Tác Với Các Thư Mục Con Khác

- **`tcp/`**: Dùng chung `inc/ce224_ipc.h`, đọc SHM 128 B từ `ce224_tcp_server`, gửi lệnh trực tiếp qua `/run/ce224/ctrl.sock`.
- **`../Database_manager.py` (`SQLite/`)**: Chỉ giao tiếp qua `/run/ce224/db.sock` & `/run/ce224/chart.bin` khi xem biểu đồ.
- **`dts/` & `deploy/`**: Nhận `/dev/input/ce224-keys`, `/dev/spidev3.0`, `/dev/gpiochip0` qua `deploy/99-ce224.rules`.
- **`systemd/`**: Chạy bởi `systemd/ce224-hmi.service` (`User=ce224`, không cần `root`).

---

## 3. Thứ Tự Đọc File Code Trong `hmi_lvgl/` (Đầy Đủ 100% — 17 File)

1. **[`Makefile`](./Makefile)** — Cờ C11 hardening, `fetch-lvgl` (tag `v9.2.2`), `fonts`, `check`, `asan`.
2. **[`inc/lv_conf.h`](./inc/lv_conf.h)** — Chú ý `LV_USE_FLOAT 1`, `LV_MEM_SIZE 256KB`.
3. **[`inc/ce224_ipc.h`](./inc/ce224_ipc.h)** → **[`tests/test_shm_layout.c`](./tests/test_shm_layout.c)** — ABI 128 B SHM + 600 B Chart Blob + CRC32.
4. **[`inc/ili9341_dma.h`](./inc/ili9341_dma.h)** → **[`src/ili9341_dma.c`](./src/ili9341_dma.c)** — Buffered SPI transfer & 1x `REG_DISPON`.
5. **[`inc/btn_irq.h`](./inc/btn_irq.h)** → **[`src/btn_irq.c`](./src/btn_irq.c)** — Dual-backend `evdev` / `libgpiod v2`.
6. **[`src/ipc_client.c`](./src/ipc_client.c)** — Acquire Seqlock + auto inode reattach + `ctrl.sock` RPC + `chart.bin` CRC32.
7. **[`tools/gen_vn_font.c`](./tools/gen_vn_font.c)** & **[`ui/ui_font_vn_14.c`](./ui/ui_font_vn_14.c)**, **[`ui/ui_font_vn_18.c`](./ui/ui_font_vn_18.c)**, **[`ui/ui_font_vn_22.c`](./ui/ui_font_vn_22.c)**.
8. **[`ui/ui_theme.h`](./ui/ui_theme.h)** → **[`ui/ui_screens.h`](./ui/ui_screens.h)** → **[`ui/ui_screens.c`](./ui/ui_screens.c)**.
9. **[`src/main.c`](./src/main.c)** — Ghép toàn bộ vòng lặp chính 5 ms + CLI `--speed/--chunk/--evdev` + Watchdog.
