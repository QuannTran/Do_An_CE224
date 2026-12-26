# Flow-Work Thư Mục `dts/` — Device Tree Overlays (Allwinner A733 / `sun60iw2`)

Thư mục `C:\Users\Quan\Documents\Do_An_CE224\Orangepizero3w\dts\` chứa **3 Device Tree Overlays chuẩn Linux BSP** tham chiếu trực tiếp vào các phandle thật (`&pio`, `&twi0`, `&spi3`) trích xuất từ `../sun60i-a733-orangepi-zero3w.dts`.

---

## 1. Những Gì Đã Code / Đã Làm

1. **`ce224-gpio-keys.dts`**: Khai báo 4 nút bấm vật lý (`PD1..PD4` = bank `3`, pin `1..4`, active-low, `bias-pull-up`, `debounce-interval = <20>`) lên Linux Input Subsystem (`KEY_UP`, `KEY_DOWN`, `KEY_ENTER`, `KEY_ESC`).
2. **`ce224-ds3231-rtc.dts`**: Khai báo module đồng hồ thời gian thực I2C `maxim,ds3231@68` gắn trên bus `&twi0` (Pin 3 `SDA.0`, Pin 5 `SCL.0`), giải quyết dứt điểm bài toán giữ giờ khi mất Internet ở nhà kính.
3. **`ce224-panel-ili9342.dts`**: Khai báo màn hình SPI trên `&spi3` (`CS0`, `DC=PE11`, `RST=PD0`) dùng driver nhân chuẩn `panel-mipi-dbi-spi` (DRM/KMS `/dev/dri/card0`) cho phiên bản Custom Kernel/BSP.
4. **`Makefile`**: Biên dịch tự động `.dts` → `.dtbo` bằng `dtc -@ -I dts -O dtb`.

---

## 2. Problem Thực Tế & Lưu Ý Trung Thực Về Kernel Stock

- Kernel stock `6.6.98-sun60iw2` của hãng Orange Pi tắt `CONFIG_KEYBOARD_GPIO` và `CONFIG_DRM_PANEL_MIPI_DBI`.
- Vì vậy:
  - `ce224-ds3231-rtc.dtbo` có thể dùng khi kernel bật `CONFIG_RTC_DRV_DS1307`.
  - `ce224-gpio-keys.dtbo` phối hợp trực tiếp với chế độ `--evdev /dev/input/ce224-keys` trong `hmi_lvgl/src/btn_irq.c` khi build custom kernel; còn trên kernel stock, `btn_irq.c` tự động chạy bằng `libgpiod v2` hardware IRQ mà không bị lỗi.
  - `ce224-panel-ili9342.dtbo` là lộ trình nâng cấp lên DRM/KMS khi nhóm tự biên dịch nhân Linux/BSP.

---

## 3. Tương Tác Với Các Thư Mục Con Khác

- Đối chiếu trực tiếp node & `#gpio-cells = <3>` từ `../sun60i-a733-orangepi-zero3w.dts`.
- Kết hợp với `deploy/99-ce224.rules` (tạo `/dev/input/ce224-keys`) và `hmi_lvgl/src/btn_irq.c` (`--evdev`).
- Được biên dịch kiểm tra cú pháp tự động trong GitHub Actions CI (`make -C dts all`).

---

## 4. Thứ Tự Đọc File Trong `dts/` (Đầy Đủ 100% — 4 File)

1. **[`Makefile`](./Makefile)** — Cờ `dtc -@` biên dịch overlay `.dtbo`.
2. **[`ce224-gpio-keys.dts`](./ce224-gpio-keys.dts)** — 4 nút điều hướng qua kernel `gpio-keys`.
3. **[`ce224-ds3231-rtc.dts`](./ce224-ds3231-rtc.dts)** — RTC phần cứng DS3231 trên `&twi0`.
4. **[`ce224-panel-ili9342.dts`](./ce224-panel-ili9342.dts)** — Màn hình SPI DRM/KMS `panel-mipi-dbi-spi` trên `&spi3`.
