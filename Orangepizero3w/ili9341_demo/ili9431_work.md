# Tài liệu Nguyên lý & Hướng dẫn Tự viết Driver C Điều khiển Màn hình TFT ILI9341 (SPI) trên Orange Pi Zero 3W

- **Bo mạch**: Orange Pi Zero 3W (SoC Allwinner A733 / `sun60iw2`, ARM64)
- **Hệ điều hành**: Debian Trixie, Kernel `6.6.98-sun60iw2`
- **Phương pháp**: Userspace C Driver dùng `/dev/spidev3.0` + `libgpiod v2.2.x` (không cần biên dịch lại nhân Linux, không cần Device Tree Overlay)
- **Thư mục mã nguồn**: `C:\Users\Quan\Documents\LicheeRV_Nano_OS\ili9341_demo\`
  - `ili9341.h` — Khai báo API, định nghĩa màu RGB565 và cấu hình phần cứng
  - `ili9341.c` — Cài đặt lõi driver (SPI, libgpiod v2, khởi tạo màn hình, framebuffer, xoay ảnh, font chữ 5×7)
  - `main.c` — Chương trình demo và xử lý tham số dòng lệnh
  - `Makefile` — Kịch bản biên dịch native bằng `gcc`

---

## 1. Tại sao chọn cách làm Userspace C (`spidev` + `libgpiod`)?

Trên bản Linux mặc định của Orange Pi Zero 3W (`6.6.98-sun60iw2`), toàn bộ các driver màn hình SPI trong nhân (`CONFIG_FB_TFT_*`, `CONFIG_TINYDRM_ILI9341`, `CONFIG_DRM_PANEL_ILITEK_ILI9341`) đều bị tắt (`is not set`). Trong khi đó, thiết bị `/dev/spidev3.0` (và `/dev/spidev3.1`) đã được bật sẵn.

Sử dụng Userspace C giúp:
1. **Không cần tải SDK hay biên dịch lại Kernel / Device Tree Overlay**.
2. **Tốc độ cao, độ trễ thấp**: đẩy toàn bộ khung hình `240 × 320 × 2 = 153,600 byte` ở xung SPI `16 MHz` chỉ mất khoảng **~80 ms** (~12–15 FPS toàn màn hình, và nếu chỉ cập nhật từng vùng nhỏ có thể đạt > 60 FPS).
3. **An toàn bộ nhớ (Embedded C)**: không sử dụng `malloc`/`free`, cấp phát tĩnh toàn bộ framebuffer 150 KB trong vùng nhớ BSS.

```mermaid
flowchart LR
    A["Ứng dụng (main.c)"] -->|"ili9341_draw_*()\nili9341_push_fb()"| B["Driver C (ili9341.c)\nFramebuffer tĩnh 150 KB"]
    B -->|"ioctl(SPI_IOC_MESSAGE)\nchunk 4096 B"| C["/dev/spidev3.0\n(Kernel spi-sunxi)"]
    B -->|"libgpiod v2 API\nDC & RESET"| D["/dev/gpiochip0\n(Kernel pinctrl)"]
    C -->|"MOSI, SCK, CS0"| E["Màn hình TFT\nILI9341 / ILI9342"]
    D -->|"DC, RESET"| E
```

---

## 2. Sơ đồ Đấu dây Phần cứng & Xử lý Chân LED (Nền xám)

### 2.1. Bảng nối dây thực tế trên Header 40-pin (xác nhận từ `sudo gpio readall`)

| Chân màn hình | Chân vật lý (Header 40-pin) | Tên chân SoC A733 | Số GPIO (`gpio readall`) | Vai trò |
| :--- | :---: | :---: | :---: | :--- |
| **VCC** | Pin 1 (hoặc Pin 17) | `3.3V` | — | Nguồn nuôi logic 3.3V |
| **GND** | Pin 6 (hoặc 9, 14, 20, 25) | `GND` | — | Mass chung |
| **CS** | **Pin 24** *(hoặc Pin 26)* | `PE0 (CE.0)` / `PE4 (CE.1)` | `128` / `132` | Pin 24 = `/dev/spidev3.0`<br>Pin 26 = `/dev/spidev3.1` |
| **RESET** | **Pin 22** | `PD0` | **`96`** | Khởi động lại chip màn hình (tích cực mức thấp) |
| **DC (RS)** | **Pin 15** | `PE11` | **`139`** | `0` = Gửi lệnh (Command), `1` = Gửi dữ liệu (Data) |
| **SDI (MOSI)** | **Pin 19** | `PE2 (MOSI.3)` | `130` | Dữ liệu SPI từ Orange Pi → Màn hình |
| **SCK (CLK)** | **Pin 23** | `PE1 (SCLK.3)` | `129` | Xung nhịp SPI |
| **LED** | Pin 1 (`3.3V`) hoặc qua trở / GPIO | `3.3V` | *(tùy chọn)* | Đèn nền Backlight |
| **SDO (MISO)** | *(Không cần cắm)* | `PE3 (MISO.3)` | `131` | Chỉ dùng khi muốn đọc ngược thanh ghi màn hình |

> [!WARNING]
> **Lưu ý quan trọng về GPIO trên Orange Pi Zero 3W (Allwinner A733)**:
> - `/dev/gpiochip0` quản lý 352 chân (`GPIO 0..351`, cổng `PA..PK`).
> - `/dev/gpiochip1` quản lý 64 chân (`GPIO 352..415`, cổng `PL..PM`, ví dụ Pin 16 = `PL2 = 354`, Pin 18 = `PL3 = 355`).
> - **Tuyệt đối không dùng GPIO 70 (`PC6`) hay GPIO 73 (`PC9`)** như các bài hướng dẫn cho Orange Pi cũ (H616/H618) vì trên A733 toàn bộ cổng `PC` nối với **eMMC nội bộ (`4022000.sdmmc`)**, bị kernel khóa và không ra chân 40-pin.

### 2.2. Tại sao màn hình có màu xám ở nền sau? Có cần rút chân LED không?

- **KHÔNG rút chân LED ra khỏi nguồn**: Màn hình TFT LCD không tự phát sáng như OLED; nếu rút chân LED, màn hình sẽ tối om không nhìn thấy chữ.
- **Lý do chính gây màu xám ở bản test trước**:
  - Trong `demo_text()` của bản cũ, nền màn hình được tô bằng màu **`ILI9341_DARKGRAY`** (`ILI9341_COLOR(7, 15, 7)` — màu xám đậm), không phải màu đen!
  - Bản code mới trong thư mục này đã đổi nền sang **`ILI9341_BLACK` (`0x0000`)** để nền đen hoàn toàn và chữ nổi bật sắc nét.
- **Giảm độ chói/hở sáng đèn nền (nếu cần)**:
  - Khi nối thẳng chân LED vào `3.3V`, đèn nền sáng 100%, màu đen của LCD TFT vẫn hơi ánh sáng nhẹ (đặc trưng vật lý của LCD).
  - Để dịu mắt hơn hoặc bật/tắt đèn nền bằng phần mềm:
    - **Cách 1 (Phần cứng)**: mắc nối tiếp 1 điện trở **`47Ω – 100Ω`** giữa chân `3.3V` và chân `LED`.
    - **Cách 2 (Phần mềm)**: nối chân `LED` vào 1 chân GPIO trống (ví dụ Pin 13 = `GPIO 33`), rồi chạy `./ili9341_demo --led 33`. Khi chương trình tắt (`ili9341_deinit`), đèn nền tự động tắt theo.

---

## 3. Nguyên lý Hoạt động của Màn hình TFT (ILI9341 / ILI9342)

### 3.1. Giao tiếp 4-wire SPI + Chân DC (Data/Command)

Chip điều khiển màn hình nhận từng byte qua SPI (Mode 0: `CPOL=0, CPHA=0`, truyền MSB trước). Để chip phân biệt byte đang nhận là **Mã lệnh (Register Address)** hay **Tham số / Dữ liệu điểm ảnh**, nó đọc mức điện áp tại chân **DC** vào cạnh lên của bit cuối cùng:
- **`DC = 0` (LOW)**: Byte gửi qua SPI là **Lệnh** (ví dụ: `0x2A` chọn cột, `0x2B` chọn hàng, `0x2C` bắt đầu ghi pixel).
- **`DC = 1` (HIGH)**: Các byte gửi qua SPI là **Tham số** của lệnh vừa gửi hoặc **Dữ liệu màu pixel** ghi thẳng vào bộ nhớ GRAM bên trong màn hình.

```text
CS   ──┐                                               ┌──
       └───────────────────────────────────────────────┘
DC   ──┐   Lệnh (0)  ┌────────── Dữ liệu (1) ──────────┐
       └─────────────┘                                 └──
MOSI   [ 0x2C RAMWR  ] [ Pixel0_Hi ][ Pixel0_Lo ][ ... ]
```

### 3.2. Chuỗi Khởi tạo Phần cứng (`init_display`)

Sau khi cấp nguồn, màn hình nằm ở trạng thái ngủ (`Sleep In`, màn trắng xóa). Muốn hiển thị ảnh, driver phải gửi đúng trình tự:
1. **Hardware Reset (`hw_reset`)**: Kéo chân `RESET` xuống `0` trong `50 ms`, sau đó kéo lên `1` và chờ `150 ms`.
2. **`0x01` (`SWRESET`)**: Reset mềm các thanh ghi bên trong, chờ `150 ms`.
3. **`0x11` (`SLPOUT`)**: Đánh thức màn hình thoát chế độ ngủ, chờ `150 ms`.
4. **Cấu hình nguồn & Gamma** (`0xCB`, `0xCF`, `0xE8`, `0xEA`, `0xED`, `0xF7`, `0xC0`, `0xC1`, `0xC5`, `0xC7`, `0xB1`, `0xB6`, `0xE0`, `0xE1`): Thiết lập điện áp nội (VCOM, AVDD, GVDD) và đường cong Gamma để màu không bị nhạt/cháy sáng.
5. **`0x36` (`MADCTL`) = `0x00`**: Chọn hướng quét gốc và thứ tự màu **RGB**.
6. **`0x3A` (`PIXFMT`) = `0x55`**: Chọn định dạng điểm ảnh **16-bit RGB565** (2 byte / pixel). *(Lưu ý: mặc định sau reset là 18-bit = 3 byte/pixel; nếu thiếu lệnh này màn sẽ sai màu và chỉ vẽ được 2/3 khung hình)*.
7. **`0x20` (`INVOFF`) & `0x13` (`NORON`)**: Tắt đảo màu, bật chế độ hiển thị chuẩn.
8. **Xóa sạch GRAM**: Gửi `CASET (0x2A)`, `PASET (0x2B)`, `RAMWR (0x2C)` kèm `153,600` byte `0x00` để xóa sạch rác ngẫu nhiên (nhiễu hạt mè) trong RAM của màn hình.
9. **`0x29` (`DISPON`)**: Bật hiển thị ra tấm nền LCD.

### 3.3. Định dạng Màu 16-bit RGB565 (Big-Endian)

Mỗi điểm ảnh chiếm **2 byte (16 bit)**:
- **5 bit Red** (`0..31`, bit 15..11)
- **6 bit Green** (`0..63`, bit 10..5 — mắt người nhạy màu xanh lá nhất nên được ưu tiên 6 bit)
- **5 bit Blue** (`0..31`, bit 4..0)

```text
Bit:  15 14 13 12 11 | 10  9  8  7  6  5 |  4  3  2  1  0
      [  Red (5b)  ] | [  Green (6b)   ] | [  Blue (5b) ]
      \____ Byte cao (hi) ____/ \____ Byte thấp (lo) ___/
```

Vì chip màn hình nhận **Byte cao (MSB) trước, Byte thấp (LSB) sau**, trong bộ đệm `d->fb[]` ta lưu sẵn theo thứ tự Big-Endian:
```c
d->fb[idx]      = (uint8_t)(color >> 8U);    /* Byte cao */
d->fb[idx + 1U] = (uint8_t)(color & 0xFFU);  /* Byte thấp */
```

### 3.4. Những đặc điểm phần cứng thực tế đã đo kiểm trên màn hình của bạn

Qua quá trình kiểm chứng thực tế trên module đỏ 14-pin của bạn, phát hiện 3 đặc điểm quan trọng quyết định việc hiển thị chuẩn:

1. **Cấu trúc GRAM kiểu ILI9342 (đảo trục phần cứng so với ILI9341 chuẩn)**:
   - Ở `MADCTL = 0x00`:
     - **`CASET (0x2A)`** (trục nhanh, tăng trước khi ghi `RAMWR`) có độ dài **320 pixel (`0..319`)**, chạy **dọc** từ đầu cáp 14-pin (`0`) xuống đầu 4-pin (`319`).
     - **`PASET (0x2B)`** (trục chậm, nhảy sang hàng kế tiếp sau mỗi 320 pixel) có độ dài **240 pixel (`0..239`)**, chạy **ngang** từ mép trái (`0`) sang mép phải (`239`).
   - Do đó, khi đặt cửa sổ vật lý cố định là `CASET = 0..319` (`0x0000 .. 0x013F`) và `PASET = 0..239` (`0x0000 .. 0x00EF`), vị trí một điểm ảnh `(phys_c, phys_p)` trong bộ đệm `d->fb` là:
     $$\text{idx} = (\text{phys\_p} \times 320 + \text{phys\_c}) \times 2$$
2. **Thứ tự màu gốc là RGB (`MADCTL = 0x00`), không phải BGR (`0x08`)**:
   - Nếu bật bit `BGR = 1` (`0x08`), kênh Đỏ và Xanh dương sẽ bị tráo (Vàng ↔ Cyan). Đặt `MADCTL = 0x00` cho màu chuẩn xác 100%.
3. **Tách tốc độ SPI giữa Lệnh (2 MHz) và Dữ liệu ảnh (16 MHz) + Chia gói 4096 byte**:
   - Trên dây cắm rời (DuPont), bắn lệnh 1 byte ở 32 MHz ngay sát thời điểm đảo chân GPIO `DC` dễ gây mất bit thanh ghi. Hạ riêng tốc độ gửi lệnh (`len <= 64 B`) xuống **2 MHz** kèm `usleep(10)` quanh chân `DC` giúp 100% lệnh ổn định, trong khi dữ liệu khung hình 150 KB vẫn đẩy ở **16 MHz**.
   - Driver `spidev` của Linux giới hạn kích thước mỗi lệnh `ioctl` mặc định là **4096 byte** (`/sys/module/spidev/parameters/bufsiz = 4096`), nên hàm `spi_send_buf()` tự động chia `153,600` byte thành 38 gói (`37 × 4096 + 2048` byte).

---

## 4. Giải thích Chi tiết Từng File Code (Để Bạn Tự Làm Lại)

### 4.1. File `ili9341.h` — Giao diện Public API

Đóng vai trò là bản hợp đồng giữa driver và chương trình chính (`main.c`):
- **Macro ghép màu**:
  ```c
  #define ILI9341_COLOR(r, g, b) \
      (uint16_t)(((uint16_t)((uint16_t)(r) & 0x1FU) << 11U) | \
                 ((uint16_t)((uint16_t)(g) & 0x3FU) <<  5U) | \
                 ((uint16_t)((uint16_t)(b) & 0x1FU)))
  ```
- **Struct cấu hình `ili9341_config_t`**: Chứa đường dẫn SPI (`/dev/spidev3.0`), số GPIO (`dc_gpio`, `rst_gpio`, `led_gpio`), tốc độ SPI và góc xoay (`0`, `90`, `180`, `270`).
- **Con trỏ mờ (Opaque pointer) `typedef struct ili9341_priv ili9341_t;`**: Che giấu chi tiết nội bộ của driver (`spi_fd`, bộ đệm `fb`, handle `gpiod`), giúp code ứng dụng gọn gàng và an toàn.

### 4.2. File `ili9341.c` — Lõi Driver

Được tổ chức thành 6 khối rõ ràng:

#### Khối A: Điều khiển GPIO bằng `libgpiod v2` (`gpio_pin_request_output`, `gpio_pin_set`, `gpio_pin_release`)
Trên Debian Trixie (`libgpiod 2.2.1`), để xuất tín hiệu ra 1 chân GPIO cần đi qua 5 bước chuẩn:
1. Tự động chọn chip dựa vào số GPIO toàn cục: `< 352` mở `/dev/gpiochip0`, `>= 352` mở `/dev/gpiochip1` và trừ offset đi `352`.
2. Tạo cấu hình chân (`gpiod_line_settings_new()`): đặt hướng `GPIOD_LINE_DIRECTION_OUTPUT` và giá trị ban đầu (`GPIOD_LINE_VALUE_ACTIVE` hoặc `INACTIVE`).
3. Gán cấu hình vào offset chân (`gpiod_line_config_add_line_settings()`).
4. Đặt tên consumer (`gpiod_request_config_set_consumer()`) để dễ debug khi chạy `sudo gpioinfo`.
5. Yêu cầu quyền sở hữu chân từ kernel bằng `gpiod_chip_request_lines()`, sau đó mỗi lần đổi mức 0/1 chỉ cần gọi `gpiod_line_request_set_value(pin->req, pin->offset, val)`.

#### Khối B: Truyền nhận SPI qua `ioctl` (`spi_send_buf`, `send_cmd`, `send_data`)
- Mở file thiết bị bằng `open("/dev/spidev3.0", O_RDWR)`.
- Cấu hình chế độ SPI Mode 0, 8 bit/word, tốc độ tối đa bằng `ioctl(fd, SPI_IOC_WR_*)`.
- Truyền dữ liệu bằng struct `struct spi_ioc_transfer` và lời gọi `ioctl(fd, SPI_IOC_MESSAGE(1), &tr)`, lặp vòng `while (offset < len)` với mỗi bước tối đa `4096` byte.

#### Khối C: Bộ đệm Framebuffer tĩnh & Phép xoay phần mềm (`fb_set_pixel_raw`)
Thay vì dựa vào phần cứng xoay (dễ sai giữa các hãng panel), driver luôn giữ khung vật lý cố định `CASET = 0..319`, `PASET = 0..239` và ánh xạ tọa độ logic `(x, y)` sang tọa độ vật lý `(phys_c, phys_p)` ngay khi vẽ vào RAM:

| Góc xoay (`--rot`) | Kích thước logic `(W × H)` | Chiều đầu cáp 14-pin | Công thức ánh xạ `(x, y) → (phys_c, phys_p)` |
| :---: | :---: | :---: | :--- |
| **`0°`** | `240 × 320` (Dọc) | Ở **TRÊN** | `phys_c = y`, `phys_p = x` |
| **`90°`** | `320 × 240` (Ngang) | Ở **TRÁI** | `phys_c = x`, `phys_p = 239 - y` |
| **`180°`** | `240 × 320` (Dọc) | Ở **DƯỚI** | `phys_c = 319 - y`, `phys_p = 239 - x` |
| **`270°`** | `320 × 240` (Ngang) | Ở **PHẢI** | `phys_c = 319 - x`, `phys_p = y` |

#### Khối D: Đẩy khung hình (`ili9341_push_fb`)
Mọi hàm vẽ (`draw_pixel`, `fill_rect`, `draw_char`, `draw_string`) chỉ sửa mảng `d->fb[]` trong RAM (cực nhanh, không gây nhấp nháy màn hình). Khi vẽ xong cả khung, gọi `ili9341_push_fb(dev)` để:
1. Khẳng định lại `MADCTL = 0x00` và `PIXFMT = 0x55`.
2. Gửi `set_native_window()` (`CASET = 0..319`, `PASET = 0..239`, `RAMWR = 0x2C`).
3. Bắn toàn bộ `153,600` byte của `d->fb[]` ra màn hình ở tốc độ `16 MHz`.

#### Khối E: Vẽ chữ với Font 5×7 (`g_font5x7`, `ili9341_draw_char`, `ili9341_draw_string`)
- Bảng `g_font5x7[95][5]` lưu hình dạng 95 ký tự ASCII in được (từ dấu cách `' '` mã `0x20` đến `'~'` mã `0x7E`).
- Mỗi ký tự gồm **5 cột**, mỗi cột là 1 byte có **7 bit** đại diện cho 7 hàng điểm ảnh từ trên xuống dưới (bit `0` là hàng trên cùng, bit `6` là hàng dưới cùng).
- Khi vẽ ký tự `c`, hàm tra `g_font5x7[c - 0x20][col]`, kiểm tra từng bit `(col_data >> row) & 1`: nếu là `1` vẽ màu chữ (`fg`), nếu là `0` vẽ màu nền (`bg`), sau đó thêm 1 cột khoảng cách (`FONT_GAP = 1`) → mỗi ký tự rộng `6 px`, cao `7 px`.

### 4.3. File `main.c` — Chương trình Ứng dụng & Demo

- Bắt tín hiệu `SIGINT` (`Ctrl+C`) và `SIGTERM` qua biến `volatile sig_atomic_t g_running` để thoát vòng lặp an toàn và giải phóng tài nguyên GPIO/SPI trong `ili9341_deinit()`.
- Hỗ trợ tham số dòng lệnh (`--spi`, `--dc`, `--rst`, `--led`, `--speed`, `--rot`, `--once`) giúp đổi chân hoặc góc xoay mà không cần biên dịch lại.
- Chạy 5 bài test trực quan: Màu trơn (Solid colors), Thanh màu (Color bars), Ô vuông lồng nhau (Nested rects), Dải chuyển màu (Gradient), và Bảng thông tin chữ kèm viền 4 cạnh trên nền đen `ILI9341_BLACK`.

### 4.4. File `Makefile` — Biên dịch Chuẩn Embedded C

```makefile
CFLAGS := -std=c99 -D_DEFAULT_SOURCE \
          -Wall -Wextra -Wconversion -Wshadow -Werror \
          -O2 -g
LDFLAGS := -lgpiod
```
- `-std=c99 -D_DEFAULT_SOURCE`: dùng chuẩn C99 hiện đại đồng thời mở hàm `usleep()` của Linux/POSIX.
- `-Wall -Wextra -Wconversion -Wshadow -Werror`: bật toàn bộ cảnh báo nghiêm ngặt (ép kiểu ngầm, che khuất biến) và coi cảnh báo là lỗi để đảm bảo chất lượng code nhúng.
- `-lgpiod`: liên kết thư viện `libgpiod` v2 đã cài trên hệ thống.

---

## 5. Hướng dẫn Tự Build, Chạy và Viết Chương trình Mới

### 5.1. Cài đặt & Biên dịch trên Orange Pi Zero 3W

```bash
# 1. Cài thư viện libgpiod v2 (chỉ làm 1 lần)
sudo apt update && sudo apt install -y build-essential libgpiod-dev

# 2. Copy thư mục ili9341_demo từ Windows sang Orange Pi (chạy trên PowerShell Windows)
scp -r "C:\Users\Quan\Documents\LicheeRV_Nano_OS\ili9341_demo" orangepi@10.74.9.1:/home/orangepi/

# 3. Biên dịch native trên Orange Pi
ssh orangepi@10.74.9.1
cd ~/ili9341_demo
make clean && make
```

### 5.2. Các lệnh Chạy thử

```bash
# Chế độ dọc 240x320 (mặc định, đầu cáp 14-pin ở trên, chạy 1 vòng rồi giữ màn hình):
sudo ./ili9341_demo --once

# Chế độ ngang 320x240 (đầu cáp 14-pin ở bên trái):
sudo ./ili9341_demo --rot 90 --once

# Chế độ ngang 320x240 (đầu cáp 14-pin ở bên phải):
sudo ./ili9341_demo --rot 270 --once

# Chạy lặp liên tục cho tới khi nhấn Ctrl+C:
sudo ./ili9341_demo

# Dùng SPI3 CS1 (Pin 26 -> /dev/spidev3.1) và điều khiển đèn nền ở Pin 13 (GPIO 33):
sudo ./ili9341_demo --spi /dev/spidev3.1 --dc 139 --rst 96 --led 33
```

### 5.3. Ví dụ Mẫu tối giản (Tự viết app riêng của bạn)

Nếu muốn tạo một chương trình mới chỉ hiển thị chữ của riêng bạn, tạo file `my_app.c` trong cùng thư mục và biên dịch cùng `ili9341.c`:

```c
#include "ili9341.h"
#include <stdio.h>

int main(void)
{
    ili9341_config_t cfg = {
        .spi_dev      = "/dev/spidev3.0",
        .dc_gpio      = 139U,        /* Pin 15 (PE11) */
        .rst_gpio     = 96U,         /* Pin 22 (PD0)  */
        .led_gpio     = 0U,
        .has_led      = false,
        .spi_speed_hz = 16000000U,
        .rotation     = 0U,          /* 0: 240x320 dọc | 90: 320x240 ngang */
    };

    ili9341_t *lcd = ili9341_init(&cfg);
    if (!lcd) {
        return 1;
    }

    /* 1. Xóa nền màu đen trong bộ đệm */
    ili9341_fill_rect(lcd, 0U, 0U, ili9341_width(lcd), ili9341_height(lcd), ILI9341_BLACK);

    /* 2. Vẽ khung chữ nhật màu xanh lá */
    ili9341_fill_rect(lcd, 10U, 10U, 220U, 40U, ILI9341_GREEN);

    /* 3. Ghi chữ đen lên nền xanh lá */
    ili9341_draw_string(lcd, 20U, 26U, "HELLO ORANGE PI ZERO 3W!", ILI9341_BLACK, ILI9341_GREEN);

    /* 4. Đẩy toàn bộ bộ đệm ra màn hình */
    (void)ili9341_push_fb(lcd);

    ili9341_deinit(lcd);
    return 0;
}
```

Biên dịch và chạy file mới:
```bash
gcc -std=c99 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -O2 -o my_app my_app.c ili9341.c -lgpiod
sudo ./my_app
```
