# Flow-Work Thư Mục `ili9341_demo/` — Driver Bring-Up & Công Cụ Chẩn Đoán Phần Cứng LCD Độc Lập

Thư mục `C:\Users\Quan\Documents\Do_An_CE224\Orangepizero3w\ili9341_demo\` là **bản SSOT duy nhất** của công cụ kiểm tra phần cứng LCD độc lập (đã gộp và xóa bản sao trùng lặp `ili9341_userspace/` cùng file `.o`/ELF rác).

---

## 1. Vai Trò Trong Hệ Thống v2

- Dùng để **cách ly lỗi phần cứng vs phần mềm** (Fault Isolation) trong 3 giây: dừng `ce224-hmi.service`, biên dịch `make -C ili9341_demo` và chạy `sudo ./ili9341_demo --dc 139 --rst 96` để xác nhận dây SPI3, nguồn 3.3V, GND và panel ILI9342 hoạt động độc lập với LVGL/SHM/TCP.
- Lưu trữ tài liệu bring-up phần cứng chi tiết trên Allwinner A733 (`ili9431_work.md`), bao gồm cảnh báo không dùng cụm chân eMMC `PC0..PC16` và cấu trúc GRAM ILI9342 (`MADCTL = 0x00`).
- Lưu ý: Khi cần chạy trên board đã kích hoạt `ce224-hmi.service`, phải chạy `sudo systemctl stop ce224-hmi.service` trước để giải phóng `/dev/spidev3.0` và `GPIO 139/96`, sau đó `sudo systemctl start ce224-hmi.service` để trả lại hệ thống.

---

## 2. Tương Tác Với Các Thư Mục Con Khác

- **`hmi_lvgl/`**: Cung cấp trình tự khởi tạo thanh ghi và thông số wire timing an toàn (`16 MHz`, `4096 B` chunk) cho `hmi_lvgl/src/ili9341_dma.c`.
- **`systemd/ce224-hmi.service`**: Chia sẻ cùng phần cứng vật lý (`/dev/spidev3.0`, GPIO `139/96`) — chỉ chạy độc quyền 1 trong 2.
- **`../Makefile`**: Có thể build nhanh bằng `make demo`.

---

## 3. Thứ Tự Đọc File Trong `ili9341_demo/` (Đầy Đủ 100% — 5 File)

1. **[`ili9431_work.md`](./ili9431_work.md)** — Sơ đồ 40-pin A733, nguyên lý SPI + DC, ILI9342 RGB565.
2. **[`Makefile`](./Makefile)** — Biên dịch native C99 `-Wall -Wextra -Wconversion -Wshadow -Werror -lgpiod`.
3. **[`ili9341.h`](./ili9341.h)** — Public API, struct cấu hình và mã màu RGB565.
4. **[`ili9341.c`](./ili9341.c)** — Lõi driver SPI (`2 MHz` lệnh / `16 MHz` pixel, chunk `4096 B`) + `libgpiod v2` + framebuffer tĩnh.
5. **[`main.c`](./main.c)** — Chương trình test màu, chữ 5×7 và xoay ảnh.
