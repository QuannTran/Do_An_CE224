/*
 * ============================================================================
 * FILE: ili9341_dma.c
 * VAI TRÒ: Cài đặt chi tiết Driver màn hình LCD TFT ILI9341 / ILI9342 (320x240,
 *          màu RGB565 16-bit) chạy trên Linux Userspace cho thư viện LVGL v9.
 *
 * KIẾN TRÚC LUỒNG & BỘ NHỚ:
 *   - Chạy hoàn toàn trên Luồng chính (Main Thread - LVGL), không tạo luồng phụ.
 *   - Dùng 1 bộ đệm truyền tĩnh duy nhất g_dma_tx_buf[153,600 B] nằm trong phân
 *     đoạn BSS (tuyệt đối không gọi malloc/free lúc vận hành).
 *
 * PHẦN CỨNG & CƠ CHẾ TRUYỀN DẪN (EMBEDDED LINUX):
 *   - Target  : Orange Pi Zero 3W (SoC Allwinner A733 / sun60iw2).
 *   - Bus SPI : /dev/spidev3.0 (controller sunxi-spi-v1.3, SPI Mode 0, 8 bit/word).
 *   - GPIO    : Điều khiển chân DC (Data/Command), RST (Reset), LED qua libgpiod v2.
 *               (Lưu ý SoC sun60iw2 chia 2 chip: gpiochip0 có 352 chân 0..351,
 *                gpiochip1 quản lý các chân từ 352 trở lên).
 *   - Bản chất spidev: ioctl(SPI_IOC_MESSAGE) thực hiện copy_from_user() vào
 *     kernel bounce buffer rồi mới kích hoạt DMA của sunxi-spi (Kernel-Buffered /
 *     Chunked SPI Transfer, KHÔNG phải Zero-Copy trực tiếp từ userspace).
 *   - Cấu hình mặc định an toàn cho dây cắm DuPont: xung pixel 16 MHz, mỗi chunk
 *     4096 B, xung gửi lệnh thanh ghi 2 MHz kèm khoảng trễ bảo vệ chân DC 15 us.
 *     Khi nâng cấp mạch PCB chuẩn Signal Integrity (dây < 10 cm, trở 33 Ohm trên
 *     SCK/MOSI, tụ lọc 100 nF + 10 uF), có thể tăng lên --speed 24000000 --chunk 163840.
 *   - Tuân thủ đúng Datasheet ILI9341 mục 8.2.19: xóa đen 100% bộ nhớ GRAM trước
 *     rồi mới gửi lệnh bật hiển thị REG_DISPON (0x29) đúng 1 lần duy nhất.
 * ============================================================================
 */

#include "ili9341_dma.h"

#include <stdio.h>              /* printf, fprintf, perror */
#include <stdlib.h>             /* strtoul */
#include <string.h>             /* memset, strerror */
#include <errno.h>              /* Biến errno báo nguyên nhân lỗi syscall */
#include <unistd.h>             /* read, close, usleep */
#include <fcntl.h>              /* open, O_RDONLY, O_RDWR */
#include <time.h>               /* clock_gettime, CLOCK_MONOTONIC */
#include <sys/ioctl.h>          /* Syscall ioctl() điều khiển thiết bị spidev */
#include <linux/spi/spidev.h>   /* struct spi_ioc_transfer, SPI_IOC_MESSAGE, SPI_MODE_0 */
#include <gpiod.h>              /* Thư viện libgpiod v2 điều khiển chân DC, RST, LED */

/*
 * ----------------------------------------------------------------------------
 * BẢNG ĐỊA CHỈ THANH GHI ĐIỀU KHIỂN CHIP ILI9341 / ILI9342 (REGISTER MAP)
 * Mỗi lệnh là 1 byte gửi ra SPI khi chân DC kéo xuống mức 0 (Command Mode).
 * ----------------------------------------------------------------------------
 */
/* Register Map */
#define REG_SWRESET    0x01U  /* Software Reset: đưa toàn bộ thanh ghi về mặc định (chờ >=120 ms) */
#define REG_SLPOUT     0x11U  /* Sleep Out: đánh thức chip khỏi chế độ ngủ sâu (chờ >=120 ms) */
#define REG_NORON      0x13U  /* Normal Display Mode On: chế độ hiển thị bình thường toàn màn */
#define REG_INVOFF     0x20U  /* Display Inversion Off: tắt đảo ngược màu */
#define REG_GAMMASET   0x26U  /* Gamma Set: chọn đường cong Gamma (0x01 = đường cong chuẩn 1) */
#define REG_DISPOFF    0x28U  /* Display Off: tắt xuất hình ra tấm nền LCD (GRAM vẫn giữ nguyên) */
#define REG_DISPON     0x29U  /* Display On: bật xuất hình từ GRAM ra tấm nền LCD */
#define REG_CASET      0x2AU  /* Column Address Set: đặt cột bắt đầu/kết thúc [SC..EC] trong GRAM */
#define REG_PASET      0x2BU  /* Page Address Set: đặt hàng (page) bắt đầu/kết thúc [SP..EP] trong GRAM */
#define REG_RAMWR      0x2CU  /* Memory Write: chốt cửa sổ và bắt đầu nhận luồng byte pixel vào GRAM */
#define REG_MADCTL     0x36U  /* Memory Access Control: hướng quét bộ nhớ và thứ tự màu RGB/BGR */
#define REG_VSCRSADD   0x37U  /* Vertical Scrolling Start Address: đặt điểm bắt đầu cuộn dọc về 0 */
#define REG_PIXFMT     0x3AU  /* Pixel Format Set: chọn độ sâu màu (0x55 = 16 bit/pixel RGB565) */
#define REG_FRMCTR1    0xB1U  /* Frame Rate Control: tần số làm tươi tấm nền (~70-79 Hz) */
#define REG_DFUNCTR    0xB6U  /* Display Function Control: cấu hình quét ngõ ra nguồn/cổng LCD */
#define REG_PWCTR1     0xC0U  /* Power Control 1: thiết lập điện áp nguồn GVDD cho thang xám */
#define REG_PWCTR2     0xC1U  /* Power Control 2: thiết lập hệ số nhân mạch tăng áp step-up */
#define REG_VMCTR1     0xC5U  /* VCOM Control 1: chỉnh điện áp tham chiếu VCOMH/VCOML chống nhấp nháy */
#define REG_VMCTR2     0xC7U  /* VCOM Control 2: chỉnh offset VCOM cho độ tương phản tối ưu */
#define REG_GMCTRP1    0xE0U  /* Positive Gamma Correction: bảng 15 tham số hiệu chuẩn Gamma dương */
#define REG_GMCTRN1    0xE1U  /* Negative Gamma Correction: bảng 15 tham số hiệu chuẩn Gamma âm */

/*
 * ----------------------------------------------------------------------------
 * HẰNG SỐ PHẦN CỨNG SPI & GPIO CHO ORANGE PI ZERO 3W (ALLWINNER A733)
 * ----------------------------------------------------------------------------
 */
#define MADCTL_NATIVE          0x00U     /* Thứ tự màu RGB, trục gốc CASET 0..319, PASET 0..239 */
#define SPI_CMD_SPEED_HZ       2000000U  /* Tốc độ chậm an toàn 2 MHz cho lệnh/tham số thanh ghi */
#define SPIDEV_DEFAULT_BUFSIZ  4096U     /* Dung lượng bộ đệm mặc định của driver spidev nhân Linux */
#define DMA_SAFE_CHUNK_BYTES   4096U     /* Kích thước gói chunk an toàn mặc định trên dây DuPont */
#define SUN60I_GPIOCHIP0_LINES 352U      /* Ngưỡng phân tách: GPIO 0..351 ở gpiochip0, >=352 ở gpiochip1 */

/*
 * ----------------------------------------------------------------------------
 * STRUCT: dma_gpio_pin_t
 * Mục đích: Đóng gói tay cầm libgpiod v2 của 1 chân GPIO xuất tín hiệu (DC/RST/LED).
 * ----------------------------------------------------------------------------
 */
typedef struct {
    struct gpiod_chip         *chip;    /* Con trỏ chip GPIO đã mở (/dev/gpiochip0 hoặc gpiochip1) */
    struct gpiod_line_request *req;     /* Quyền sở hữu độc quyền chân GPIO ở chế độ Output */
    uint32_t                   offset;  /* Số offset cục bộ trong chip (0..351 trên chip0) */
    bool                       active;  /* true nếu chân đã được xin cấp phát thành công và sẵn sàng */
} dma_gpio_pin_t;

/*
 * ----------------------------------------------------------------------------
 * STRUCT: ili9341_dma_ctx_t
 * Mục đích: Cấu trúc ngữ cảnh (context) duy nhất quản lý toàn bộ tài nguyên
 *           SPI, 3 chân GPIO điều khiển và bộ đếm thống kê của driver LCD.
 * ----------------------------------------------------------------------------
 */
typedef struct {
    int                 spi_fd;           /* File descriptor của /dev/spidevX.Y (-1 nếu chưa mở) */
    uint32_t            spi_speed_hz;     /* Tốc độ truyền pixel SPI (Hz), ví dụ 16,000,000 Hz */
    uint32_t            spidev_bufsiz;    /* Giới hạn bộ đệm spidev thực tế đọc từ sysfs của kernel */
    uint32_t            effective_chunk;  /* Kích thước tối đa mỗi lần gọi ioctl(SPI_IOC_MESSAGE) */
    dma_gpio_pin_t      dc_pin;           /* Chân DC: mức 0 = gửi Lệnh, mức 1 = gửi Dữ liệu/Pixel */
    dma_gpio_pin_t      rst_pin;          /* Chân RST: kéo mức 0 để reset phần cứng màn hình */
    dma_gpio_pin_t      led_pin;          /* Chân LED: bật/tắt đèn nền Backlight (tùy chọn) */
    ili9341_dma_stats_t stats;            /* Bộ đếm đo hiệu năng truyền SPI (FPS, bytes, ioctls) */
    bool                initialized;      /* Cờ đánh dấu driver đã sẵn sàng nhận lệnh flush */
} ili9341_dma_ctx_t;

/* Biến trạng thái toàn cục tĩnh (chỉ nhìn thấy trong file ili9341_dma.c) */
static ili9341_dma_ctx_t g_dma = {
    .spi_fd          = -1,                     /* Đánh dấu chưa mở file thiết bị SPI */
    .spidev_bufsiz   = SPIDEV_DEFAULT_BUFSIZ,  /* Mặc định 4096 B cho tới khi đọc sysfs */
    .effective_chunk = DMA_SAFE_CHUNK_BYTES,   /* Mặc định 4096 B cho tới khi init */
};

/*
 * Bộ đệm truyền SPI tĩnh kích thước cố định 153,600 bytes (320 x 240 x 2 B)
 * đặt trong phân đoạn BSS (tuyệt đối không cấp phát động malloc).
 * Dùng để chứa ảnh sau khi đã đảo hàng Landscape và chuyển sang Big-Endian.
 */
static uint8_t g_dma_tx_buf[ILI9341_FB_BYTES];

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: monotonic_us
 * Mục đích: Đọc thời gian đơn điệu CLOCK_MONOTONIC theo đơn vị micro-giây (us)
 *           để đo chính xác thời gian thực thi mỗi lần flush (total_flush_us).
 * @return   Thời gian đơn điệu tính bằng micro-giây.
 * ----------------------------------------------------------------------------
 */
static uint64_t monotonic_us(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    /* Đổi giây -> us (* 1,000,000) và nano-giây -> us (/ 1,000) */
    return ((uint64_t)ts.tv_sec * 1000000ULL) + ((uint64_t)ts.tv_nsec / 1000ULL);
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: read_kernel_spidev_bufsiz
 * Mục đích: Đọc kích thước bộ đệm nội bộ của module spidev trong nhân Linux từ
 *           file sysfs "/sys/module/spidev/parameters/bufsiz".
 * Tại sao quan trọng?
 *   - Nếu userspace gọi ioctl(SPI_IOC_MESSAGE) với tr.len lớn hơn spidev.bufsiz,
 *     nhân Linux sẽ lập tức từ chối bằng lỗi -EMSGSIZE!
 *   - Đọc trước tham số này giúp tự động kẹp kích thước chunk để không bao giờ lỗi.
 * @return   Giá trị bufsiz đã kẹp an toàn trong khoảng [4096 .. 262144] bytes.
 * ----------------------------------------------------------------------------
 */
static uint32_t read_kernel_spidev_bufsiz(void)
{
    char    buf[32];  /* Bộ đệm ngắn đọc chuỗi chữ số từ sysfs (vd: "4096\n" hoặc "163840\n") */
    int     fd = open("/sys/module/spidev/parameters/bufsiz", O_RDONLY);
    ssize_t n;
    unsigned long val;

    if (fd < 0) {
        return SPIDEV_DEFAULT_BUFSIZ;  /* Không mở được sysfs -> fallback an toàn 4096 B */
    }
    n = read(fd, buf, sizeof(buf) - 1U);  /* Chừa 1 byte cuối cho ký tự kết thúc chuỗi '\0' */
    close(fd);
    if (n <= 0) {
        return SPIDEV_DEFAULT_BUFSIZ;
    }
    buf[n] = '\0';                 /* Đóng chuỗi C hợp lệ trước khi gọi strtoul */
    val = strtoul(buf, NULL, 10);  /* Chuyển chuỗi thập phân sang số nguyên không dấu */
    if (val < 4096UL) {
        return 4096U;              /* Giới hạn sàn 4 KB */
    }
    if (val > 262144UL) {
        return 262144U;            /* Giới hạn trần 256 KB tránh giá trị bất thường */
    }
    return (uint32_t)val;
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: gpio_req_out
 * Mục đích: Xin cấp phát 1 chân GPIO ở chế độ ngõ ra (Output) qua libgpiod v2
 *           và đặt sẵn mức điện áp ban đầu để tránh xung giả (glitch) khi bật.
 * Cơ chế phân chip trên Allwinner A733 (sun60iw2):
 *   - global_gpio < 352  -> mở /dev/gpiochip0, offset = global_gpio.
 *   - global_gpio >= 352 -> mở /dev/gpiochip1, offset = global_gpio - 352.
 * @param pin          Con trỏ struct dma_gpio_pin_t nhận kết quả.
 * @param global_gpio  Chỉ số GPIO toàn cục trên bo Orange Pi Zero 3W.
 * @param consumer     Nhãn tên chủ sở hữu hiển thị trong lệnh gpioinfo.
 * @param init_val     Mức xuất ban đầu (0 = LOW, khác 0 = HIGH).
 * @return             0 nếu thành công; -1 nếu lỗi.
 * ----------------------------------------------------------------------------
 */
static int32_t gpio_req_out(dma_gpio_pin_t *pin, uint32_t global_gpio,
                            const char *consumer, int32_t init_val)
{
    const char                  *chip_path;
    struct gpiod_line_settings  *settings = NULL;  /* Cấu hình chiều Output và mức khởi tạo */
    struct gpiod_line_config    *line_cfg = NULL;  /* Gắn settings vào đúng offset chân */
    struct gpiod_request_config *req_cfg  = NULL;  /* Cấu hình tên consumer */
    enum gpiod_line_value        val;
    unsigned int                 off_u;
    int32_t                      rc = -1;

    memset(pin, 0, sizeof(*pin));  /* Đưa toàn bộ trường về 0/NULL/false trước khi mở */
    /* Ánh xạ số GPIO toàn cục sang đúng thiết bị chip và offset nội bộ */
    if (global_gpio < SUN60I_GPIOCHIP0_LINES) {
        chip_path   = "/dev/gpiochip0";
        pin->offset = global_gpio;
    } else {
        chip_path   = "/dev/gpiochip1";
        pin->offset = global_gpio - SUN60I_GPIOCHIP0_LINES;
    }
    off_u = (unsigned int)pin->offset;  /* Ép kiểu khớp với chữ ký hàm libgpiod v2 */

    /* Mở tay cầm tới bộ điều khiển GPIO của nhân Linux */
    pin->chip = gpiod_chip_open(chip_path);
    if (!pin->chip) {
        fprintf(stderr, "[LCD-DMA] Không mở được %s (GPIO %u): %s\n",
                chip_path, global_gpio, strerror(errno));
        return -1;
    }

    /* Cấp phát 3 cấu trúc cấu hình tạm của libgpiod v2 */
    settings = gpiod_line_settings_new();
    line_cfg = gpiod_line_config_new();
    req_cfg  = gpiod_request_config_new();
    if (!settings || !line_cfg || !req_cfg) {
        goto cleanup;
    }

    /* Chuyển số nguyên init_val (0/1) sang enum chuẩn của libgpiod v2 */
    val = (init_val != 0) ? GPIOD_LINE_VALUE_ACTIVE : GPIOD_LINE_VALUE_INACTIVE;
    /* Thiết lập đồng thời: chiều Output + mức điện áp đầu + gán cho 1 chân duy nhất */
    if (gpiod_line_settings_set_direction(settings, GPIOD_LINE_DIRECTION_OUTPUT) < 0 ||
        gpiod_line_settings_set_output_value(settings, val) < 0 ||
        gpiod_line_config_add_line_settings(line_cfg, &off_u, 1U, settings) < 0) {
        goto cleanup;
    }

    /* Đặt tên consumer (vd: "ce224_lcd_dc") và xin quyền sở hữu chân từ kernel */
    gpiod_request_config_set_consumer(req_cfg, consumer);
    pin->req = gpiod_chip_request_lines(pin->chip, req_cfg, line_cfg);
    if (!pin->req) {
        fprintf(stderr, "[LCD-DMA] Không request được GPIO %u (%s): %s\n",
                global_gpio, consumer, strerror(errno));
        goto cleanup;
    }

    pin->active = true;  /* Đánh dấu chân đã sẵn sàng nhận lệnh gpio_set() */
    rc = 0;

cleanup:
    /* Luôn giải phóng 3 đối tượng cấu hình tạm sau khi request xong */
    if (req_cfg)  { gpiod_request_config_free(req_cfg); }
    if (line_cfg) { gpiod_line_config_free(line_cfg); }
    if (settings) { gpiod_line_settings_free(settings); }
    /* Nếu request thất bại thì đóng chip ngay, tránh rò rỉ file descriptor */
    if (rc < 0 && pin->chip) {
        gpiod_chip_close(pin->chip);
        pin->chip = NULL;
    }
    return rc;
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: gpio_set
 * Mục đích: Đổi nhanh mức logic (0 = LOW / 1 = HIGH) của 1 chân GPIO đã xin.
 * Lưu ý:    Dùng static inline để trình biên dịch nhúng thẳng vào nơi gọi, giảm
 *           chi phí gọi hàm khi đảo chân DC liên tục giữa lệnh và dữ liệu.
 * @param pin  Con trỏ tới chân GPIO mục tiêu.
 * @param val  0 = mức thấp (0V), khác 0 = mức cao (3.3V).
 * ----------------------------------------------------------------------------
 */
static inline void gpio_set(const dma_gpio_pin_t *pin, int32_t val)
{
    if (!pin->active || !pin->req) {
        return;  /* Bỏ qua an toàn nếu chân chưa được khởi tạo (vd: LED không dùng) */
    }
    (void)gpiod_line_request_set_value(
        pin->req,
        (unsigned int)pin->offset,
        (val != 0) ? GPIOD_LINE_VALUE_ACTIVE : GPIOD_LINE_VALUE_INACTIVE);
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: gpio_release
 * Mục đích: Trả lại quyền sở hữu chân GPIO và đóng tay cầm chip an toàn.
 * @param pin  Con trỏ tới chân GPIO cần giải phóng.
 * ----------------------------------------------------------------------------
 */
static void gpio_release(dma_gpio_pin_t *pin)
{
    if (!pin) {
        return;
    }
    if (pin->req) {
        gpiod_line_request_release(pin->req);  /* Trả line về trạng thái tự do cho hệ điều hành */
        pin->req = NULL;
    }
    if (pin->chip) {
        gpiod_chip_close(pin->chip);           /* Đóng file descriptor của gpiochip */
        pin->chip = NULL;
    }
    pin->active = false;
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: spi_send_buf
 * Mục đích: Đẩy một mảng byte bất kỳ kích thước ra bus SPI bằng cách cắt nhỏ
 *           (chunked transfer) theo giới hạn an toàn effective_chunk & spidev_bufsiz.
 * Cơ chế hoạt động ở tầng Linux Kernel:
 *   - Mỗi vòng lặp đóng gói 1 struct spi_ioc_transfer và gọi ioctl(SPI_IOC_MESSAGE(1)).
 *   - Kernel spidev thực hiện copy_from_user() mảng chunk vào bounce buffer rồi
 *     kích hoạt bộ điều khiển DMA của sunxi-spi phát xung SCK + dữ liệu MOSI.
 *   - Màn hình chỉ nhận (write-only) nên rx_buf = 0 (không đọc MISO, tiết kiệm RAM).
 * @param speed_hz     Xung nhịp SPI cho giao dịch này (2 MHz cho lệnh, 16+ MHz cho pixel).
 * @param buf          Con trỏ tới mảng dữ liệu nguồn cần gửi.
 * @param len          Tổng số byte cần truyền.
 * @param count_stats  true nếu cần cộng dồn vào bộ đếm total_ioctls (dùng khi benchmark).
 * @return             0 nếu gửi trọn vẹn; -1 nếu ioctl trả lỗi.
 * ----------------------------------------------------------------------------
 */
static int32_t spi_send_buf(uint32_t speed_hz, const uint8_t *buf, size_t len,
                            bool count_stats)
{
    size_t offset    = 0U;                          /* Vị trí byte hiện tại đã gửi được */
    size_t max_chunk = (size_t)g_dma.effective_chunk;
    /* Đảm bảo kích thước chunk không bao giờ bằng 0 và không vượt quá giới hạn spidev kernel */
    if (max_chunk == 0U || (size_t)g_dma.spidev_bufsiz < max_chunk) {
        max_chunk = (size_t)g_dma.spidev_bufsiz;
    }

    /* Vòng lặp hữu hạn: mỗi bước offset tăng thêm ít nhất 1 byte cho đến khi offset == len */
    while (offset < len) {
        size_t chunk = len - offset;  /* Số byte còn lại chưa gửi */
        struct spi_ioc_transfer tr;   /* Mô tả 1 giao dịch truyền SPI của Linux spidev */
        int ret;

        /* Nếu phần còn lại lớn hơn max_chunk -> cắt đúng bằng max_chunk */
        if (chunk > max_chunk) {
            chunk = max_chunk;
        }

        /* Bắt buộc xóa 0 toàn bộ struct spi_ioc_transfer (kernel yêu cầu các trường pad = 0) */
        memset(&tr, 0, sizeof(tr));
        /* Ép con trỏ userspace qua uintptr_t sang số nguyên khớp kiểu __u64 của kernel ABI */
        tr.tx_buf        = (unsigned long)(uintptr_t)(buf + offset);
        tr.rx_buf        = 0UL;             /* Không cần đọc dữ liệu trả về từ màn hình (MISO) */
        tr.len           = (uint32_t)chunk; /* Số byte truyền trong syscall ioctl này */
        tr.speed_hz      = speed_hz;        /* Ghi đè tần số SCK riêng cho từng giao dịch */
        tr.bits_per_word = 8U;              /* Truyền chuẩn từng byte 8-bit */
        /* Gói lệnh/tham số ngắn (<= 64 B) chèn trễ 10 us trước khi nhả CS; luồng pixel lớn đặt 0 cho tối đa FPS */
        tr.delay_usecs   = (len <= 64U) ? 10U : 0U;

        /* Giao dịch SPI đồng bộ: gọi xuống drivers/spi/spidev.c phát xung ra chân vật lý */
        ret = ioctl(g_dma.spi_fd, SPI_IOC_MESSAGE(1), &tr);
        if (ret < 0) {
            perror("[LCD-DMA] SPI_IOC_MESSAGE");
            return -1;
        }
        if (count_stats) {
            g_dma.stats.total_ioctls++;  /* Ghi nhận thêm 1 lần gọi ioctl phục vụ đo hiệu năng */
        }
        offset += chunk;  /* Tiến tới khối dữ liệu tiếp theo */
    }
    return 0;
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: send_cmd
 * Mục đích: Gửi 1 byte MÃ LỆNH (Command) tới chip ILI9341.
 * Trình tự chân DC:
 *   - Kéo chân DC = 0 (Command Mode) -> chờ 15 us ổn định điện áp trên dây DuPont
 *     -> gửi 1 byte lệnh ở tốc độ chậm 2 MHz -> chờ 15 us giữ mức trước khi đổi DC.
 * @param cmd  Mã thanh ghi lệnh 8-bit (ví dụ: REG_CASET, REG_RAMWR, REG_DISPON).
 * @return     0 nếu thành công; -1 nếu lỗi SPI.
 * ----------------------------------------------------------------------------
 */
static int32_t send_cmd(uint8_t cmd)
{
    int32_t ret;
    gpio_set(&g_dma.dc_pin, 0);  /* DC = LOW: báo cho ILI9341 biết byte sắp tới là LỆNH */
    usleep(15U);                 /* Khoảng trễ setup guard 15 us chống nhiễu chéo dây cắm */
    ret = spi_send_buf(SPI_CMD_SPEED_HZ, &cmd, 1U, false);  /* Gửi 1 byte lệnh ở 2 MHz */
    usleep(15U);                 /* Khoảng trễ hold guard 15 us sau khi kết thúc xung clock */
    return ret;
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: send_reg_data
 * Mục đích: Gửi mảng byte THAM SỐ (Data) đi kèm ngay sau một lệnh thanh ghi.
 * Trình tự chân DC:
 *   - Kéo chân DC = 1 (Data Mode) -> chờ 15 us -> gửi mảng tham số ở 2 MHz -> chờ 15 us.
 * @param buf  Mảng byte tham số cần ghi vào thanh ghi vừa chọn.
 * @param len  Số lượng byte tham số.
 * @return     0 nếu thành công; -1 nếu lỗi SPI.
 * ----------------------------------------------------------------------------
 */
static int32_t send_reg_data(const uint8_t *buf, size_t len)
{
    int32_t ret;
    gpio_set(&g_dma.dc_pin, 1);  /* DC = HIGH: báo cho ILI9341 biết các byte sắp tới là DỮ LIỆU */
    usleep(15U);
    ret = spi_send_buf(SPI_CMD_SPEED_HZ, buf, len, false);  /* Gửi tham số ở tốc độ an toàn 2 MHz */
    usleep(15U);
    return ret;
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: set_window_raw
 * Mục đích: Khoanh vùng cửa sổ hình chữ nhật [c0..c1] x [p0..p1] trong bộ nhớ
 *           GRAM vật lý của chip ILI9341 và chuyển chip sang chế độ nhận pixel.
 * Giao thức ILI9341 (truyền tọa độ 16-bit theo chuẩn Big-Endian MSB trước):
 *   1. Gửi lệnh REG_CASET (0x2A) + 4 byte: [c0_HI, c0_LO, c1_HI, c1_LO].
 *   2. Gửi lệnh REG_PASET (0x2B) + 4 byte: [p0_HI, p0_LO, p1_HI, p1_LO].
 *   3. Gửi lệnh REG_RAMWR (0x2C): mọi byte gửi sau đó khi DC=1 sẽ tự động
 *      đổ tuần tự vào vùng GRAM vừa khoanh và tự tăng con trỏ pixel.
 * @param c0, c1  Cột vật lý bắt đầu và kết thúc (0..319).
 * @param p0, p1  Hàng (page) vật lý bắt đầu và kết thúc (0..239).
 * @return        0 nếu thành công; -1 nếu lỗi SPI.
 * ----------------------------------------------------------------------------
 */
static int32_t set_window_raw(uint16_t c0, uint16_t p0, uint16_t c1, uint16_t p1)
{
    /* Tách tọa độ cột 16-bit thành 2 byte Big-Endian: dịch phải 8 bit lấy byte cao, & 0xFF lấy byte thấp */
    uint8_t caset[4U] = {
        (uint8_t)(c0 >> 8U), (uint8_t)(c0 & 0xFFU),
        (uint8_t)(c1 >> 8U), (uint8_t)(c1 & 0xFFU)
    };
    /* Tách tọa độ hàng (page) 16-bit thành 2 byte Big-Endian tương tự */
    uint8_t paset[4U] = {
        (uint8_t)(p0 >> 8U), (uint8_t)(p0 & 0xFFU),
        (uint8_t)(p1 >> 8U), (uint8_t)(p1 & 0xFFU)
    };
    int32_t ret;

    /* Bước 1: Thiết lập phạm vi Cột (Column Address Set - 0x2A) */
    ret = send_cmd(REG_CASET);
    if (ret < 0) { return ret; }
    ret = send_reg_data(caset, sizeof(caset));
    if (ret < 0) { return ret; }

    /* Bước 2: Thiết lập phạm vi Hàng/Trang (Page Address Set - 0x2B) */
    ret = send_cmd(REG_PASET);
    if (ret < 0) { return ret; }
    ret = send_reg_data(paset, sizeof(paset));
    if (ret < 0) { return ret; }

    /* Bước 3: Mở cổng ghi bộ nhớ RAM (Memory Write - 0x2C) sẵn sàng đón luồng pixel */
    return send_cmd(REG_RAMWR);
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: hw_reset
 * Mục đích: Phát xung Reset cứng (Active-Low) lên chân RST của màn hình ILI9341
 *           để đưa mạch nội bộ về trạng thái khởi đầu sạch sẽ trước khi nạp lệnh.
 * Giản đồ xung: HIGH (10 ms) -> LOW (50 ms) -> HIGH (chờ 150 ms ổn định nguồn).
 * ----------------------------------------------------------------------------
 */
static void hw_reset(void)
{
    gpio_set(&g_dma.rst_pin, 1);  /* Đưa RST lên cao ổn định trước khi tạo sườn xuống */
    usleep(10000U);               /* Chờ 10 ms */
    gpio_set(&g_dma.rst_pin, 0);  /* Kéo RST xuống 0V: kích hoạt reset phần cứng */
    usleep(50000U);               /* Giữ xung reset 50 ms (vượt xa yêu cầu tối thiểu 10 us của datasheet) */
    gpio_set(&g_dma.rst_pin, 1);  /* Nhả RST lên 3.3V cho chip bắt đầu khởi động lại */
    usleep(150000U);              /* Chờ 150 ms để mạch tạo nguồn nội và bộ nhớ ổn định hoàn toàn */
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: init_panel_hw
 * Mục đích: Nạp đầy đủ chuỗi thanh ghi khởi tạo chuẩn cho tấm nền ILI9341/ILI9342,
 *           xóa sạch GRAM thành màu đen rồi mới bật hiển thị (REG_DISPON).
 * Lưu ý quan trọng:
 *   - Các mảng tham số khai báo "static const" nằm ở vùng nhớ hằng (RODATA),
 *     không tốn không gian ngăn xếp (stack).
 *   - Dùng macro cục bộ CHK(expr) kiểm tra lỗi gọn gàng trên từng lệnh SPI và
 *     hủy định nghĩa (#undef CHK) ngay cuối hàm để không ảnh hưởng phạm vi ngoài.
 * @return   0 nếu toàn bộ chuỗi khởi tạo thành công; < 0 nếu lỗi giao tiếp SPI.
 * ----------------------------------------------------------------------------
 */
static int32_t init_panel_hw(void)
{
    /* Các bảng tham số cấu hình nguồn, điện áp VCOM, định dạng màu và đường cong Gamma chuẩn ILI9341 */
    static const uint8_t pwctrA[]   = { 0x39U, 0x2CU, 0x00U, 0x34U, 0x02U };  /* Power Control A (0xCB): Vcore 1.6V, DDVDH 5.6V */
    static const uint8_t pwctrB[]   = { 0x00U, 0xC1U, 0x30U };                /* Power Control B (0xCF): chế độ bảo vệ ESD & discharge */
    static const uint8_t dtctrA[]   = { 0x85U, 0x00U, 0x78U };                /* Driver Timing Control A (0xE8): định thời cổng không chồng lấp */
    static const uint8_t dtctrB[]   = { 0x00U, 0x00U };                       /* Driver Timing Control B (0xEA): định thời ngõ ra cổng = 0 */
    static const uint8_t pwseq[]    = { 0x64U, 0x03U, 0x12U, 0x81U };         /* Power On Sequence Control (0xED): trình tự lên nguồn mềm */
    static const uint8_t prctrl[]   = { 0x20U };                              /* Pump Ratio Control (0xF7): tỷ số bơm điện tích DDVDH = 2xVCI */
    static const uint8_t pwctr1[]   = { 0x23U };                              /* Power Control 1 (0xC0): GVDD = 4.60V */
    static const uint8_t pwctr2[]   = { 0x10U };                              /* Power Control 2 (0xC1): hệ số step-up tiết kiệm điện */
    static const uint8_t vmctr1[]   = { 0x3EU, 0x28U };                       /* VCOM Control 1 (0xC5): VCOMH=4.25V, VCOML=-1.5V */
    static const uint8_t vmctr2[]   = { 0x86U };                              /* VCOM Control 2 (0xC7): bù offset VCOM (nVM=1, VMF=0x06) */
    static const uint8_t madctl[]   = { MADCTL_NATIVE };                      /* MADCTL (0x36) = 0x00: chế độ RGB gốc 320x240 */
    static const uint8_t pixfmt[]   = { 0x55U };                              /* PIXFMT (0x3A) = 0x55: chọn giao diện 16-bit RGB565 cho cả DPI & DBI */
    static const uint8_t frmctr1[]  = { 0x00U, 0x18U };                       /* Frame Rate Control (0xB1): chia clock = 1, 24 clock/line (~79 Hz) */
    static const uint8_t dfunctr[]  = { 0x08U, 0x82U, 0x27U };                /* Display Function Control (0xB6): cấu hình quét 320 dòng */
    static const uint8_t three_g[]  = { 0x00U };                              /* Enable 3G (0xF2): tắt chức năng hiệu chỉnh Gamma 3G */
    static const uint8_t gammaset[] = { 0x01U };                              /* Gamma Set (0x26): chọn bộ đường cong Gamma số 1 */
    static const uint8_t vscrsadd[] = { 0x00U, 0x00U };                       /* Vertical Scroll Start (0x37): không cuộn màn hình (offset = 0) */
    /* Bảng 15 điểm hiệu chuẩn đường cong Gamma dương (0xE0) cho độ sắc nét & tương phản chuẩn */
    static const uint8_t gmctrp1[]  = {
        0x0FU,0x31U,0x2BU,0x0CU,0x0EU,0x08U,
        0x4EU,0xF1U,0x37U,0x07U,0x10U,0x03U,
        0x0EU,0x09U,0x00U
    };
    /* Bảng 15 điểm hiệu chuẩn đường cong Gamma âm (0xE1) */
    static const uint8_t gmctrn1[]  = {
        0x00U,0x0EU,0x14U,0x03U,0x11U,0x07U,
        0x31U,0xC1U,0x48U,0x08U,0x0FU,0x0CU,
        0x31U,0x36U,0x0FU
    };

    int32_t ret;
    hw_reset();  /* Thực hiện reset phần cứng chân RST trước khi phát bất kỳ lệnh SPI nào */

/* Macro trợ giúp: gọi biểu thức SPI, nếu lỗi (< 0) thì trả về mã lỗi ngay lập tức */
#define CHK(expr) do { ret = (expr); if (ret < 0) { return ret; } } while (0)

    /* Giai đoạn 1: Reset phần mềm và đánh thức chip ra khỏi chế độ ngủ */
    CHK(send_cmd(REG_SWRESET));
    usleep(150000U);  /* Datasheet yêu cầu chờ tối thiểu 120 ms sau SWRESET */
    CHK(send_cmd(REG_SLPOUT));
    usleep(150000U);  /* Datasheet yêu cầu chờ tối thiểu 120 ms sau SLPOUT để mạch nguồn sẵn sàng */

    /* Giai đoạn 2: Nạp các thanh ghi mở rộng quản lý nguồn & định thời tấm nền */
    CHK(send_cmd(0xCBU)); CHK(send_reg_data(pwctrA, sizeof(pwctrA)));
    CHK(send_cmd(0xCFU)); CHK(send_reg_data(pwctrB, sizeof(pwctrB)));
    CHK(send_cmd(0xE8U)); CHK(send_reg_data(dtctrA, sizeof(dtctrA)));
    CHK(send_cmd(0xEAU)); CHK(send_reg_data(dtctrB, sizeof(dtctrB)));
    CHK(send_cmd(0xEDU)); CHK(send_reg_data(pwseq,  sizeof(pwseq)));
    CHK(send_cmd(0xF7U)); CHK(send_reg_data(prctrl, sizeof(prctrl)));

    /* Giai đoạn 3: Nạp cấu hình điện áp GVDD và điện áp tham chiếu VCOM */
    CHK(send_cmd(REG_PWCTR1)); CHK(send_reg_data(pwctr1, sizeof(pwctr1)));
    CHK(send_cmd(REG_PWCTR2)); CHK(send_reg_data(pwctr2, sizeof(pwctr2)));
    CHK(send_cmd(REG_VMCTR1)); CHK(send_reg_data(vmctr1, sizeof(vmctr1)));
    CHK(send_cmd(REG_VMCTR2)); CHK(send_reg_data(vmctr2, sizeof(vmctr2)));

    /* Giai đoạn 4: Nạp định dạng màu RGB565, hướng quét MADCTL, tần số khung hình & Gamma */
    CHK(send_cmd(REG_MADCTL));  CHK(send_reg_data(madctl,  sizeof(madctl)));
    CHK(send_cmd(REG_PIXFMT));  CHK(send_reg_data(pixfmt,  sizeof(pixfmt)));
    CHK(send_cmd(REG_FRMCTR1)); CHK(send_reg_data(frmctr1, sizeof(frmctr1)));
    CHK(send_cmd(REG_DFUNCTR)); CHK(send_reg_data(dfunctr, sizeof(dfunctr)));
    CHK(send_cmd(0xF2U));       CHK(send_reg_data(three_g, sizeof(three_g)));
    CHK(send_cmd(REG_GAMMASET)); CHK(send_reg_data(gammaset, sizeof(gammaset)));
    CHK(send_cmd(REG_GMCTRP1)); CHK(send_reg_data(gmctrp1, sizeof(gmctrp1)));
    CHK(send_cmd(REG_GMCTRN1)); CHK(send_reg_data(gmctrn1, sizeof(gmctrn1)));
    CHK(send_cmd(REG_VSCRSADD)); CHK(send_reg_data(vscrsadd, sizeof(vscrsadd)));

    /* Giai đoạn 5: Tắt đảo màu và bật chế độ hiển thị chuẩn toàn màn hình */
    CHK(send_cmd(REG_INVOFF));
    CHK(send_cmd(REG_NORON));
    usleep(10000U);

    /*
     * Giai đoạn 6: Xóa đen 100% GRAM vật lý (CASET 0..319 x PASET 0..239) TRƯỚC
     * khi bật hiển thị để loại bỏ hoàn toàn hiện tượng nhấp nháy rác/tuyết lúc khởi động.
     */
    memset(g_dma_tx_buf, 0x00, sizeof(g_dma_tx_buf));  /* 0x0000 trong RGB565 là màu đen tuyệt đối */
    CHK(set_window_raw(0U, 0U, (uint16_t)(ILI9341_HOR_RES - 1U),
                       (uint16_t)(ILI9341_VER_RES - 1U)));
    gpio_set(&g_dma.dc_pin, 1);  /* Chuyển DC = HIGH để bắt đầu đẩy 153,600 byte pixel đen */
    usleep(15U);
    CHK(spi_send_buf(g_dma.spi_speed_hz, g_dma_tx_buf, sizeof(g_dma_tx_buf), false));
    usleep(15U);

    /* Giai đoạn 7: Bật hiển thị đúng 1 lần duy nhất sau khi GRAM đã sạch (ILI9341 datasheet 8.2.19) */
    CHK(send_cmd(REG_DISPON));
    usleep(50000U);  /* Chờ 50 ms cho mạch lái tinh thể lỏng sáng đều */

#undef CHK
    return 0;
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ili9341_dma_init
 * Mục đích: Khởi tạo toàn bộ tầng driver màn hình SPI + GPIO + tấm nền ILI9341.
 * Quy trình:
 *   1. Đọc spidev.bufsiz từ kernel và tính kích thước effective_chunk hợp lệ.
 *   2. Mở /dev/spidevX.Y, cấu hình SPI_MODE_0 (CPOL=0, CPHA=0), 8 bit/word và tốc độ.
 *   3. Xin quyền điều khiển các chân DC (mặc định 0), RST (mặc định 1), LED (nếu có).
 *   4. Gọi init_panel_hw() để reset cứng, nạp thanh ghi và xóa đen GRAM.
 *   5. Nếu bất kỳ bước nào lỗi -> tự động gọi ili9341_dma_deinit() thu hồi sạch tài nguyên.
 * @param cfg  Con trỏ cấu hình SPI và chân GPIO.
 * @return     0 nếu thành công; -1 nếu lỗi.
 * ----------------------------------------------------------------------------
 */
int32_t ili9341_dma_init(const ili9341_dma_config_t *cfg)
{
    uint8_t     spi_mode = SPI_MODE_0;         /* Chế độ SPI Mode 0: CPOL=0, CPHA=0 chuẩn của ILI9341 */
    uint8_t     spi_bpw  = 8U;                 /* Độ dài mỗi từ truyền: 8 bit */
    uint32_t    speed_hz;
    const char *spi_path = "/dev/spidev3.0";   /* Đường dẫn thiết bị SPI mặc định trên Orange Pi Zero 3W */
    int         ret;

    if (!cfg) {
        return -1;  /* Kiểm tra con trỏ NULL */
    }

    /* Reset sạch toàn bộ ngữ cảnh g_dma trước khi thiết lập mới */
    memset(&g_dma, 0, sizeof(g_dma));
    g_dma.spi_fd          = -1;
    g_dma.spidev_bufsiz   = read_kernel_spidev_bufsiz();  /* Hỏi giới hạn bộ đệm từ nhân Linux */
    /* Chấp nhận max_chunk_bytes từ 512 B trở lên, ngược lại fallback về 4096 B an toàn */
    g_dma.effective_chunk = (cfg->max_chunk_bytes >= 512U) ? cfg->max_chunk_bytes : DMA_SAFE_CHUNK_BYTES;
    /* Không bao giờ để effective_chunk vượt quá spidev_bufsiz (tránh lỗi EMSGSIZE) */
    if (g_dma.effective_chunk > g_dma.spidev_bufsiz) {
        g_dma.effective_chunk = g_dma.spidev_bufsiz;
    }
    /* Lưu lại thông số để hiển thị khi gọi ili9341_dma_get_stats() */
    g_dma.stats.spidev_bufsiz   = g_dma.spidev_bufsiz;
    g_dma.stats.effective_chunk = g_dma.effective_chunk;

    /* Ghi đè đường dẫn thiết bị SPI và tốc độ nếu người dùng truyền tham số tùy chọn */
    if (cfg->spi_dev && cfg->spi_dev[0] != '\0') {
        spi_path = cfg->spi_dev;
    }
    g_dma.spi_speed_hz = (cfg->spi_speed_hz > 0U) ? cfg->spi_speed_hz : 16000000U;

    /* Mở file thiết bị spidev ở chế độ đọc/ghi (cần quyền nhóm spi hoặc root) */
    g_dma.spi_fd = open(spi_path, O_RDWR);
    if (g_dma.spi_fd < 0) {
        fprintf(stderr, "[LCD-DMA] Không mở được %s: %s\n",
                spi_path, strerror(errno));
        return -1;
    }

    /* Cấu hình thông số bus SPI xuống driver sunxi-spi trong kernel bằng ioctl */
    speed_hz = g_dma.spi_speed_hz;
    ret  = ioctl(g_dma.spi_fd, SPI_IOC_WR_MODE,          &spi_mode);
    ret |= ioctl(g_dma.spi_fd, SPI_IOC_WR_BITS_PER_WORD, &spi_bpw);
    ret |= ioctl(g_dma.spi_fd, SPI_IOC_WR_MAX_SPEED_HZ,  &speed_hz);
    if (ret < 0) {
        fprintf(stderr, "[LCD-DMA] SPI ioctl lỗi: %s\n", strerror(errno));
        ili9341_dma_deinit();
        return -1;
    }

    /* Xin 2 chân GPIO bắt buộc: DC (khởi tạo 0=Command) và RST (khởi tạo 1=không reset) */
    if (gpio_req_out(&g_dma.dc_pin, cfg->dc_gpio, "ce224_lcd_dc", 0) < 0 ||
        gpio_req_out(&g_dma.rst_pin, cfg->rst_gpio, "ce224_lcd_rst", 1) < 0) {
        ili9341_dma_deinit();
        return -1;
    }

    /* Xin chân LED đèn nền nếu mạch có đấu nối (lỗi LED chỉ cảnh báo, không dừng HMI) */
    if (cfg->has_led) {
        if (gpio_req_out(&g_dma.led_pin, cfg->led_gpio, "ce224_lcd_led", 1) < 0) {
            fprintf(stderr, "[LCD-DMA] Cảnh báo: không mở được LED GPIO %u\n",
                    cfg->led_gpio);
        }
    }

    /* Khởi tạo phần cứng tấm nền ILI9341 qua SPI */
    if (init_panel_hw() < 0) {
        fprintf(stderr, "[LCD-DMA] Lỗi khởi tạo ILI9341 qua SPI\n");
        ili9341_dma_deinit();
        return -1;
    }

    g_dma.initialized = true;
    printf("[LCD-SPI] OK: %s @ %u Hz (cmd %u Hz) | chunk=%u B (spidev.bufsiz=%u B) | 320x240 RGB565\n",
           spi_path, g_dma.spi_speed_hz, SPI_CMD_SPEED_HZ,
           g_dma.effective_chunk, g_dma.spidev_bufsiz);
    return 0;
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ili9341_dma_deinit
 * Mục đích: Tắt đèn nền LCD, giải phóng toàn bộ 3 chân GPIO và đóng bus SPI
 *           trước khi tiến trình thoát an toàn.
 * ----------------------------------------------------------------------------
 */
void ili9341_dma_deinit(void)
{
    if (g_dma.led_pin.active) {
        gpio_set(&g_dma.led_pin, 0);  /* Tắt đèn nền Backlight khi thoát chương trình */
    }
    gpio_release(&g_dma.led_pin);
    gpio_release(&g_dma.dc_pin);
    if (g_dma.rst_pin.active) {
        gpio_set(&g_dma.rst_pin, 1);  /* Giữ chân RST ở mức cao (không reset) trước khi nhả */
    }
    gpio_release(&g_dma.rst_pin);

    if (g_dma.spi_fd >= 0) {
        close(g_dma.spi_fd);  /* Đóng file descriptor /dev/spidevX.Y */
        g_dma.spi_fd = -1;
    }
    g_dma.initialized = false;
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ili9341_dma_flush_rect
 * Mục đích: Cập nhật một vùng hình chữ nhật (dirty rectangle) từ bộ nhớ ảnh
 *           RGB565 Little-Endian ra đúng vị trí trên màn hình LCD ILI9341.
 *
 * PHÉP BIẾN ĐỔI HÌNH HỌC & ENDIANNESS:
 *   1. Xoay ngang (Landscape 320x240, rot=90 độ, cáp 14-pin bên TRÁI):
 *      - Cột vật lý giữ nguyên: phys_c = x (0..319).
 *      - Hàng vật lý bị lật ngược trục Y: phys_p = 239 - y (0..239).
 *      - Do đó đoạn hàng logic [y1 .. y2] ánh xạ sang đoạn trang vật lý
 *        [239 - y2 .. 239 - y1].
 *      - Khi đổ dữ liệu vào bộ đệm truyền g_dma_tx_buf, các hàng phải được sao
 *        chép theo chiều ngược (từ hàng cuối h-1 về hàng 0) để hàng y2 rơi đúng
 *        vào địa chỉ phys_p0 = 239 - y2 và hàng y1 rơi vào phys_p1 = 239 - y1.
 *   2. Đảo thứ tự byte (Endianness Swap):
 *      - CPU ARM64 lưu màu 16-bit RGB565 theo kiểu Little-Endian (byte thấp trước),
 *        trong khi dây SPI của ILI9341 đọc Big-Endian (byte cao chứa bit R trước).
 *      - Hàm nội tại __builtin_bswap16() được GCC biên dịch thẳng thành đúng 1
 *        lệnh hợp ngữ phần cứng ARM64 "REV16" (tốc độ cực nhanh).
 *
 * @param x1, y1     Tọa độ góc trên-trái của vùng vẽ (pixel).
 * @param x2, y2     Tọa độ góc dưới-phải của vùng vẽ (bao gồm cả biên).
 * @param rgb565_le  Con trỏ mảng pixel nguồn (w * h phần tử uint16_t Little-Endian).
 * @return           0 nếu thành công; -1 nếu lỗi.
 * ----------------------------------------------------------------------------
 */
int32_t ili9341_dma_flush_rect(uint16_t x1, uint16_t y1,
                               uint16_t x2, uint16_t y2,
                               const uint16_t *rgb565_le)
{
    uint16_t  w;            /* Chiều rộng vùng cập nhật (số pixel) */
    uint16_t  h;            /* Chiều cao vùng cập nhật (số hàng) */
    uint16_t  phys_p0;      /* Trang vật lý bắt đầu sau phép lật 239 - y2 */
    uint16_t  phys_p1;      /* Trang vật lý kết thúc sau phép lật 239 - y1 */
    uint16_t  r;            /* Biến đếm hàng (row) trong vòng lặp chuyển đổi */
    uint16_t  c;            /* Biến đếm cột (column) trong vòng lặp chuyển đổi */
    size_t    total_bytes;  /* Tổng số byte pixel cần truyền (= w * h * 2) */
    uint16_t *dst_u16;      /* Con trỏ nhìn bộ đệm g_dma_tx_buf dưới dạng mảng uint16_t */
    uint64_t  t0;           /* Mốc thời gian bắt đầu truyền SPI để đo thống kê */
    int32_t   ret;

    if (!g_dma.initialized || !rgb565_le) {
        return -1;  /* Từ chối nếu chưa init màn hình hoặc con trỏ nguồn NULL */
    }
    /* Kẹp (clamp) tọa độ biên phải/dưới để tuyệt đối không tràn vượt kích thước GRAM */
    if (x2 >= ILI9341_HOR_RES) { x2 = (uint16_t)(ILI9341_HOR_RES - 1U); }
    if (y2 >= ILI9341_VER_RES) { y2 = (uint16_t)(ILI9341_VER_RES - 1U); }
    if (x1 > x2 || y1 > y2) {
        return 0;  /* Vùng rỗng hoặc tọa độ nghịch đảo -> không cần vẽ gì */
    }

    /* Tính kích thước thực tế (+1 vì cả x2 và y2 đều được tính bao gồm trong vùng) */
    w = (uint16_t)(x2 - x1 + 1U);
    h = (uint16_t)(y2 - y1 + 1U);
    total_bytes = (size_t)w * (size_t)h * 2U;  /* Mỗi điểm ảnh RGB565 chiếm 2 byte */

    /*
     * Ánh xạ Landscape 320x240 (rot=90°, 14-pin ribbon ở TRÁI):
     *   phys_c = x  (0..319)
     *   phys_p = 239 - y (0..239)
     * => PASET = [239 - y2 .. 239 - y1], các hàng trong DMA buffer xếp từ y2 về y1
     *    kèm __builtin_bswap16 để đúng Big-Endian trên dây SPI.
     */
    phys_p0 = (uint16_t)((ILI9341_VER_RES - 1U) - y2);
    phys_p1 = (uint16_t)((ILI9341_VER_RES - 1U) - y1);

    /* Ép qua (void *) trước khi sang (uint16_t *) để tránh cảnh báo strict-alignment */
    dst_u16 = (uint16_t *)(void *)g_dma_tx_buf;
    for (r = 0U; r < h; r++) {
        /* Lấy hàng nguồn đi ngược từ đáy (h - 1) lên đỉnh (0) để khớp trục 239 - y */
        const uint16_t *src_row = rgb565_le + ((size_t)(h - 1U - r) * (size_t)w);
        /* Đích ghi xuôi từ đầu bộ đệm g_dma_tx_buf */
        uint16_t       *dst_row = dst_u16 + ((size_t)r * (size_t)w);
        for (c = 0U; c < w; c++) {
            /* Hoán đổi 2 byte cao/thấp của từng pixel RGB565: Little-Endian -> Big-Endian */
            dst_row[c] = __builtin_bswap16(src_row[c]);
        }
    }

    t0 = monotonic_us();  /* Bấm giờ bắt đầu pha đẩy dữ liệu ra bus SPI */

    /* Khoanh vùng cửa sổ GRAM [x1..x2] x [phys_p0..phys_p1] và phát lệnh RAMWR */
    ret = set_window_raw(x1, phys_p0, x2, phys_p1);
    if (ret < 0) {
        return ret;
    }

    /* Chuyển DC = HIGH (Data Mode) và đẩy toàn bộ mảng pixel ở tốc độ cao (16+ MHz) */
    gpio_set(&g_dma.dc_pin, 1);
    usleep(15U);
    ret = spi_send_buf(g_dma.spi_speed_hz, g_dma_tx_buf, total_bytes, true);
    usleep(15U);
    if (ret == 0) {
        /* Cộng dồn số liệu thống kê khi truyền thành công */
        g_dma.stats.total_flushes++;
        g_dma.stats.total_bytes += (uint64_t)total_bytes;
        g_dma.stats.total_flush_us += (monotonic_us() - t0);
    }
    return ret;
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ili9341_dma_lvgl_flush_cb
 * Mục đích: Cầu nối giữa LVGL v9 Display Subsystem và hàm ili9341_dma_flush_rect().
 * Lưu ý quan trọng với LVGL:
 *   - PHẢI luôn gọi lv_display_flush_ready(disp) ở cuối callback; nếu quên gọi,
 *     LVGL sẽ nghĩ rằng DMA vẫn đang bận và treo cứng không bao giờ vẽ khung mới!
 * @param disp    Đối tượng màn hình của LVGL.
 * @param area    Vùng hình chữ nhật bẩn (dirty area) cần đẩy ra màn hình.
 * @param px_map  Bộ đệm pixel RGB565 Little-Endian do bộ dựng hình LVGL vừa vẽ xong.
 * ----------------------------------------------------------------------------
 */
void ili9341_dma_lvgl_flush_cb(lv_display_t *disp,
                               const lv_area_t *area,
                               uint8_t *px_map)
{
    if (area && px_map) {
        (void)ili9341_dma_flush_rect(
            (uint16_t)area->x1, (uint16_t)area->y1,
            (uint16_t)area->x2, (uint16_t)area->y2,
            (const uint16_t *)(const void *)px_map);
    }
    /* Thông báo cho LVGL rằng đã truyền xong, bộ đệm vẽ có thể được tái sử dụng */
    lv_display_flush_ready(disp);
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ili9341_dma_get_stats
 * Mục đích: Sao chép toàn bộ bộ đếm thống kê hiệu năng SPI ra cấu trúc của người gọi.
 * @param out  Con trỏ nhận bản sao struct ili9341_dma_stats_t.
 * ----------------------------------------------------------------------------
 */
void ili9341_dma_get_stats(ili9341_dma_stats_t *out)
{
    if (out) {
        *out = g_dma.stats;
    }
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ili9341_dma_reset_stats
 * Mục đích: Xóa sạch các bộ đếm đo đạc về 0 trước khi bắt đầu 1 bài đo benchmark mới,
 *           nhưng vẫn bảo toàn giá trị spidev_bufsiz đã đọc từ hệ thống.
 * ----------------------------------------------------------------------------
 */
void ili9341_dma_reset_stats(void)
{
    uint32_t bufsiz = g_dma.spidev_bufsiz;       /* Lưu tạm bufsiz trước khi xóa trắng struct */
    memset(&g_dma.stats, 0, sizeof(g_dma.stats));
    g_dma.stats.spidev_bufsiz = bufsiz;          /* Khôi phục lại bufsiz */
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ili9341_dma_get_bufsiz
 * Mục đích: Trả về kích thước bộ đệm spidev của nhân Linux (để in log benchmark).
 * @return   Kích thước bộ đệm tính bằng byte (4096 .. 262144).
 * ----------------------------------------------------------------------------
 */
uint32_t ili9341_dma_get_bufsiz(void)
{
    return g_dma.spidev_bufsiz;
}
