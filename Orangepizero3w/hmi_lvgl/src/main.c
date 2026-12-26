/*
 * ============================================================================
 * FILE: main.c
 * VAI TRÒ: Điểm vào chính (Entry Point) và vòng lặp điều phối trung tâm của
 *          dịch vụ giao diện màn hình cảm biến CE224 Smart Irrigation LVGL HMI
 *          chạy trên bo mạch Orange Pi Zero 3W (Allwinner A733 / Embedded Linux).
 *
 * KIẾN TRÚC TỔNG THỂ (LUỒNG & TIẾN TRÌNH):
 *   - Luồng 1 (Main Thread - tại file này):
 *       Khởi tạo phần cứng -> chạy vòng lặp sự kiện 200 Hz (ngủ 5 ms/vòng) gồm:
 *       cập nhật tick LVGL v9.2.2 + rút tối đa 16 sự kiện nút nhấn + rút tối đa
 *       16 gói thông báo IPC + cập nhật máy trạng thái màn hình (ui_screens) +
 *       kết xuất từng phần (LV_DISPLAY_RENDER_MODE_PARTIAL) ra LCD SPI + gửi
 *       nhịp tim Watchdog cho systemd mỗi 10 giây.
 *   - Luồng 2 (Thread phụ trong btn_irq.c):
 *       Chạy poll() 0% CPU chờ ngắt phần cứng 4 nút nhấn (evdev hoặc libgpiod v2)
 *       và đẩy sự kiện vào hàng đợi vòng tĩnh có Mutex.
 *   - Tiến trình đồng hành ngoài HMI:
 *       + ce224_tcp_server    : Writer duy nhất của SHM /dev/shm/ce224_shm (128 B)
 *                               và máy chủ lệnh trực tiếp /run/ce224/ctrl.sock.
 *       + Database_manager.py : Lưu SQLite WAL, nhận lệnh qua /run/ce224/db.sock
 *                               và xuất biểu đồ nguyên tử /run/ce224/chart.bin.
 *
 * KÊNH PHẦN CỨNG & HỆ THỐNG TƯƠNG TÁC:
 *   - Màn hình LCD TFT 320x240 : /dev/spidev3.0 + GPIO DC(139)/RST(96)/LED.
 *   - 4 nút nhấn vật lý        : /dev/input/eventX hoặc /dev/gpiochip0 (PD1..PD4).
 *   - Giám sát dịch vụ Linux   : Biến môi trường NOTIFY_SOCKET của systemd
 *                                (gửi READY=1, WATCHDOG=1, STOPPING=1 không cần libsystemd).
 * ============================================================================
 */

#include "lvgl.h"         /* Thư viện đồ họa nhúng LVGL v9.2.2 */
#include "ili9341_dma.h"  /* Driver màn hình ILI9341 SPI + callback flush LVGL */
#include "btn_irq.h"      /* Driver 4 nút nhấn phần cứng Dual-Backend */
#include "ce224_ipc.h"    /* Tầng IPC 3 mặt phẳng (SHM Seqlock, ctrl.sock, db.sock, hmi.sock) */
#include "ui_screens.h"   /* Máy trạng thái giao diện màn hình Dashboard / Menu / Biểu đồ */

#include <stdio.h>        /* printf, fprintf, fflush */
#include <stdlib.h>       /* getenv, strtoul */
#include <stdint.h>       /* Kiểu nguyên cố định uint8_t, uint16_t, uint32_t, uint64_t, int32_t */
#include <stdbool.h>      /* Kiểu bool, true, false */
#include <string.h>       /* strcmp, strlen, memset, memcpy */
#include <stddef.h>       /* Macro offsetof() dùng tính độ dài địa chỉ socket abstract */
#include <unistd.h>       /* usleep, close */
#include <signal.h>       /* signal, SIGINT, SIGTERM, sig_atomic_t */
#include <time.h>         /* clock_gettime, CLOCK_MONOTONIC */
#include <errno.h>        /* Biến errno */
#include <sys/socket.h>   /* socket, sendto, AF_UNIX, SOCK_DGRAM, MSG_NOSIGNAL */
#include <sys/un.h>       /* struct sockaddr_un */
#include <sys/resource.h> /* getrusage, struct rusage để đo % CPU khi chạy --bench */

/*
 * ----------------------------------------------------------------------------
 * HẰNG SỐ ĐỊNH THỜI VÒNG LẶP CHÍNH & SYSTEMD WATCHDOG
 * ----------------------------------------------------------------------------
 */
#define WATCHDOG_PERIOD_MS  10000ULL  /* Chu kỳ gửi nhịp tim "WATCHDOG=1" tới systemd: 10 giây */
#define LOOP_SLEEP_US       5000U     /* Thời gian ngủ mỗi chu kỳ vòng lặp chính: 5 ms (~200 Hz) */

/*
 * ----------------------------------------------------------------------------
 * BIẾN TOÀN CỤC TĨNH & BỘ ĐỆM VẼ CỐ ĐỊNH TRONG PHÂN ĐOẠN BSS (ZERO MALLOC)
 * ----------------------------------------------------------------------------
 */

/*
 * Cờ điều khiển vòng lặp chính:
 *   - Kiểu sig_atomic_t đảm bảo thao tác gán trong signal_handler() là nguyên tử
 *     (không bị ghi dở chừng giữa lệnh máy).
 *   - Từ khóa volatile bắt buộc trình biên dịch luôn đọc trực tiếp từ RAM ở mỗi
 *     vòng while(g_running), không tối ưu thành vòng lặp vô hạn.
 */
static volatile sig_atomic_t g_running = 1;

/*
 * Draw buffer tĩnh 153,600 bytes (full-screen 320x240 RGB565) ở chế độ
 * LV_DISPLAY_RENDER_MODE_PARTIAL:
 *   - Chỉ vùng thay đổi (dirty rectangle) mới được vẽ và đẩy qua /dev/spidev3.0,
 *     nhưng cấp sẵn kích thước tối đa bằng cả màn hình giúp LVGL vẽ mượt cả khi
 *     chuyển màn hình toàn phần trong 1 lượt mà không phải cắt nhỏ nhiều dải.
 *   - Mặc định chia chunk an toàn 4096 B @ 16 MHz cho dây DuPont (có thể nâng
 *     --speed 24000000 --chunk 163840 khi đã có mạch chuẩn Signal Integrity).
 */
static uint8_t  g_lv_draw_buf[ILI9341_FB_BYTES];    /* Bộ đệm vẽ tĩnh 153,600 B cho LVGL */
static uint16_t g_bench_buf[ILI9341_FB_PIXELS];     /* Bộ đệm màu tĩnh 76,800 pixel cho chế độ --bench */

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: signal_handler
 * Mục đích: Bắt tín hiệu kết thúc lịch sự SIGINT (Ctrl+C) và SIGTERM (systemd stop).
 * Lưu ý an toàn Async-Signal-Safe:
 *   - Trong signal handler tuyệt đối KHÔNG gọi printf/free/mutex; chỉ được phép
 *     hạ cờ g_running = 0 để vòng lặp chính tự thoát và dọn dẹp tài nguyên sạch sẽ.
 * @param sig  Mã tín hiệu POSIX nhận được (không cần phân biệt cụ thể).
 * ----------------------------------------------------------------------------
 */
static void signal_handler(int sig)
{
    (void)sig;      /* Tránh cảnh báo tham số không sử dụng (-Wunused-parameter) */
    g_running = 0;  /* Báo vòng lặp while(g_running) trong main() dừng ở chu kỳ kế tiếp */
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: monotonic_ms
 * Mục đích: Đọc đồng hồ đơn điệu CLOCK_MONOTONIC theo mili-giây (ms) để tính
 *           khoảng thời gian trôi qua (delta) cấp cho lv_tick_inc() và Watchdog.
 * @return   Số mili-giây kể từ mốc khởi động hệ thống.
 * ----------------------------------------------------------------------------
 */
static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000ULL) + ((uint64_t)ts.tv_nsec / 1000000ULL);
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: monotonic_us
 * Mục đích: Đọc đồng hồ đơn điệu CLOCK_MONOTONIC theo micro-giây (us) với độ
 *           phân giải cao phục vụ đo FPS và thời gian flush trong run_dma_benchmark().
 * @return   Số micro-giây kể từ mốc khởi động hệ thống.
 * ----------------------------------------------------------------------------
 */
static uint64_t monotonic_us(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000000ULL) + ((uint64_t)ts.tv_nsec / 1000ULL);
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: systemd_notify
 * Mục đích: Gửi thông điệp trạng thái dịch vụ ("READY=1", "WATCHDOG=1",
 *           "STOPPING=1") trực tiếp tới systemd theo giao thức sd_notify chuẩn
 *           mà KHÔNG cần liên kết thư viện ngoài libsystemd.
 *
 * CƠ CHẾ GIAO TIẾP NOTIFY_SOCKET TRÊN LINUX:
 *   - Khi service chạy dưới systemd (Type=notify, WatchdogSec=...), systemd tự
 *     truyền đường dẫn socket vào biến môi trường NOTIFY_SOCKET.
 *   - Hỗ trợ cả 2 dạng địa chỉ Unix Domain Socket:
 *       1. Đường dẫn file bình thường (bắt đầu bằng '/', vd: /run/systemd/notify).
 *       2. Abstract Namespace của Linux (bắt đầu bằng '@'): byte '@' đầu tiên
 *          phải được thay bằng '\0' và độ dài addr_len chỉ tính đúng path_len
 *          (không bao gồm byte '\0' kết thúc chuỗi ở cuối).
 *   - Nếu chạy thủ công trên terminal (không có NOTIFY_SOCKET), hàm lặng lẽ trở về.
 *
 * @param state  Chuỗi thông điệp sd_notify (ví dụ: "READY=1").
 * ----------------------------------------------------------------------------
 */
static void systemd_notify(const char *state)
{
    const char        *sock_path = getenv("NOTIFY_SOCKET");  /* Lấy đường dẫn socket do systemd cấp */
    int                fd;
    struct sockaddr_un addr;
    size_t             path_len;
    socklen_t          addr_len;

    /* Nếu không chạy dưới systemd hoặc định dạng đường dẫn không hợp lệ -> bỏ qua an toàn */
    if (!sock_path || !state || (sock_path[0] != '/' && sock_path[0] != '@')) {
        return;
    }

    path_len = strlen(sock_path);
    if (path_len >= sizeof(addr.sun_path)) {
        return;  /* Chống tràn bộ đệm addr.sun_path (thường tối đa 108 bytes) */
    }

    /* Tạo socket Datagram dùng 1 lần để bắn gói trạng thái cho systemd */
    fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, sock_path, path_len);
    if (addr.sun_path[0] == '@') {
        addr.sun_path[0] = '\0';  /* Quy ước Linux Abstract Socket: byte 0 là NUL */
    }
    /* Tính chính xác chiều dài địa chỉ cần truyền cho sendto() nhờ macro offsetof() */
    addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + path_len);

    /* Gửi gói thông điệp trạng thái (MSG_NOSIGNAL tránh SIGPIPE nếu systemd đang reload) */
    (void)sendto(fd, state, strlen(state), MSG_NOSIGNAL,
                 (const struct sockaddr *)&addr, addr_len);
    close(fd);
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: run_dma_benchmark
 * Mục đích: Chạy 2 bài kiểm thử đo hiệu năng phần cứng SPI LCD khi khởi động
 *           với cờ dòng lệnh "--bench":
 *   1. BENCH-FULL : Đẩy 30 khung hình toàn màn hình (320x240 = 153,600 B/khung)
 *                   luân phiên 4 màu Đỏ/Lục/Lam/Đen -> đo FPS, băng thông MB/s,
 *                   tổng số ioctl và tỷ lệ % chiếm dụng CPU (user + kernel time).
 *   2. BENCH-DIRTY: Đẩy 120 vùng cập nhật cục bộ nhỏ (120x24 = 5,760 B, mô phỏng
 *                   cập nhật 1 nhãn giá trị cảm biến) -> đo FPS & thời gian flush TB.
 * @return   0 nếu đo thành công; -1 nếu lỗi truyền SPI.
 * ----------------------------------------------------------------------------
 */
static int32_t run_dma_benchmark(void)
{
    /* 4 màu thử nghiệm chuẩn RGB565: Đỏ (0xF800), Xanh lá (0x07E0), Xanh dương (0x001F), Đen (0x0000) */
    static const uint16_t colors[4] = { 0xF800U, 0x07E0U, 0x001FU, 0x0000U };
    struct rusage         ru0;     /* Mốc thống kê thời gian CPU trước khi đo */
    struct rusage         ru1;     /* Mốc thống kê thời gian CPU sau khi đo */
    uint64_t              t0;      /* Mốc thời gian thực (wall-clock) bắt đầu (us) */
    uint64_t              t1;      /* Mốc thời gian thực kết thúc (us) */
    uint32_t              i;
    ili9341_dma_stats_t   st;
    double                wall_s;  /* Tổng thời gian thực trôi qua (giây) */
    double                cpu_s;   /* Tổng thời gian CPU thực sự chạy = user + system (giây) */
    double                fps;     /* Số khung hình / giây */
    double                bw_mb;   /* Băng thông thực tế trên bus SPI (MiB/s) */

    printf("=== CE224 SPI DMA Benchmark (bufsiz=%u B) ===\n",
           ili9341_dma_get_bufsiz());

    /* 1. Full-screen 320x240 x 30 frames */
    ili9341_dma_reset_stats();
    getrusage(RUSAGE_SELF, &ru0);  /* Ghi nhận tài nguyên CPU của chính tiến trình trước bài đo */
    t0 = monotonic_us();

    for (i = 0U; i < 30U; i++) {
        uint16_t col = colors[i % 4U];
        uint32_t p;
        /* Tô kín toàn bộ 76,800 pixel trong g_bench_buf bằng 1 màu đồng nhất */
        for (p = 0U; p < ILI9341_FB_PIXELS; p++) {
            g_bench_buf[p] = col;
        }
        /* Đẩy nguyên khung hình 320x240 ra màn hình ILI9341 */
        if (ili9341_dma_flush_rect(0U, 0U,
                                   (uint16_t)(ILI9341_HOR_RES - 1U),
                                   (uint16_t)(ILI9341_VER_RES - 1U),
                                   g_bench_buf) < 0) {
            return -1;
        }
    }

    t1 = monotonic_us();
    getrusage(RUSAGE_SELF, &ru1);
    ili9341_dma_get_stats(&st);

    /* Quy đổi thời gian thực và thời gian CPU (ru_utime: userspace + ru_stime: kernel) ra giây */
    wall_s = (double)(t1 - t0) / 1000000.0;
    cpu_s  = ((double)(ru1.ru_utime.tv_sec - ru0.ru_utime.tv_sec) +
              (double)(ru1.ru_utime.tv_usec - ru0.ru_utime.tv_usec) / 1000000.0) +
             ((double)(ru1.ru_stime.tv_sec - ru0.ru_stime.tv_sec) +
              (double)(ru1.ru_stime.tv_usec - ru0.ru_stime.tv_usec) / 1000000.0);
    fps    = (wall_s > 0.0) ? (30.0 / wall_s) : 0.0;
    bw_mb  = (wall_s > 0.0) ? ((double)st.total_bytes / (1024.0 * 1024.0) / wall_s) : 0.0;

    printf("[BENCH-FULL]  30 frames (320x240): %.2f FPS | %.2f MB/s | ioctls=%llu | CPU=%.1f%%\n",
           fps, bw_mb, (unsigned long long)st.total_ioctls,
           (wall_s > 0.0) ? ((cpu_s / wall_s) * 100.0) : 0.0);

    /* 2. Dirty-rect partial update (120x24 = 5,760 B) x 120 updates */
    ili9341_dma_reset_stats();
    t0 = monotonic_us();

    for (i = 0U; i < 120U; i++) {
        uint16_t col = colors[i % 4U];
        uint32_t p;
        /* Tô 2,880 pixel (120x24) mô phỏng vùng chữ số nhiệt độ/độ ẩm thay đổi */
        for (p = 0U; p < (120U * 24U); p++) {
            g_bench_buf[p] = col;
        }
        /* Chỉ cập nhật đúng hình chữ nhật tọa độ [100..219] x [100..123] */
        if (ili9341_dma_flush_rect(100U, 100U, 219U, 123U, g_bench_buf) < 0) {
            return -1;
        }
    }

    t1 = monotonic_us();
    ili9341_dma_get_stats(&st);
    wall_s = (double)(t1 - t0) / 1000000.0;
    fps    = (wall_s > 0.0) ? (120.0 / wall_s) : 0.0;

    printf("[BENCH-DIRTY] 120 rects (120x24): %.2f FPS | avg flush=%.2f ms | ioctls=%llu\n",
           fps,
           (st.total_flushes > 0U)
               ? ((double)st.total_flush_us / (double)st.total_flushes / 1000.0)
               : 0.0,
           (unsigned long long)st.total_ioctls);

    return 0;
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: print_usage
 * Mục đích: In danh sách toàn bộ tùy chọn dòng lệnh (CLI flags) cấu hình thiết
 *           bị SPI, chân GPIO màn hình, tốc độ, kích thước chunk, đường dẫn
 *           evdev, chân 4 nút nhấn và chế độ đo hiệu năng --bench.
 * @param prog  Tên tệp thực thi lấy từ argv[0].
 * ----------------------------------------------------------------------------
 */
static void print_usage(const char *prog)
{
    printf("Sử dụng: %s [tùy chọn]\n"
           "  --spi <path>       Thiết bị SPI (mặc định: /dev/spidev3.0)\n"
           "  --dc <gpio>        GPIO chân DC  (mặc định: 139 = Pin 15 PE11)\n"
           "  --rst <gpio>       GPIO chân RST (mặc định: 96  = Pin 22 PD0)\n"
           "  --led <gpio>       GPIO chân LED backlight (tùy chọn)\n"
           "  --speed <hz>       Tốc độ SPI pixel (mặc định: 16000000; PCB SI: 24000000)\n"
           "  --chunk <bytes>    Kích thước chunk mỗi ioctl SPI (mặc định: 4096)\n"
           "  --evdev <path>     Thiết bị Linux Input evdev (nếu nạp DT gpio-keys)\n"
           "  --btn-up <gpio>    GPIO nút UP   (mặc định: 97  = Pin 32 PD1)\n"
           "  --btn-down <gpio>  GPIO nút DOWN (mặc định: 98  = Pin 36 PD2)\n"
           "  --btn-ok <gpio>    GPIO nút OK   (mặc định: 99  = Pin 33 PD3)\n"
           "  --btn-esc <gpio>   GPIO nút ESC  (mặc định: 100 = Pin 37 PD4)\n"
           "  --bench            Đo FPS & CPU SPI DMA rồi thoát\n"
           "  --help             Hiển thị trợ giúp\n",
           prog);
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CHÍNH: main
 * Mục đích: Điều phối trọn vẹn vòng đời dịch vụ CE224 HMI từ lúc khởi động tới
 *           khi dừng an toàn.
 * Trình tự khởi tạo & thu hồi đối xứng (Strict Rollback Order):
 *   1. Nạp cấu hình phần cứng mặc định của Orange Pi Zero 3W & phân tích argv[].
 *   2. Đăng ký signal_handler cho SIGINT và SIGTERM.
 *   3. Khởi tạo tầng phần cứng lần lượt:
 *        (a) ili9341_dma_init() -> nếu chỉ chạy --bench thì đo xong và thoát.
 *        (b) btn_irq_init()     -> khởi chạy luồng nền chờ ngắt 4 nút nhấn.
 *        (c) ipc_init()         -> gắn SHM và mở socket /run/ce224/hmi.sock.
 *   4. Khởi tạo LVGL v9 ở chế độ kết xuất từng phần (LV_DISPLAY_RENDER_MODE_PARTIAL)
 *      dùng bộ đệm tĩnh g_lv_draw_buf và dựng giao diện ui_screens_init().
 *   5. Báo "READY=1" cho systemd, bước vào vòng lặp chính 200 Hz với các vòng
 *      rút sự kiện hữu hạn (tối đa 16 nút + 16 gói IPC mỗi chu kỳ để chống đói CPU).
 *   6. Khi g_running == 0: báo "STOPPING=1", tắt ngược thứ tự ipc -> btn -> lcd.
 * @param argc  Số lượng tham số dòng lệnh.
 * @param argv  Mảng chuỗi tham số dòng lệnh.
 * @return      0 khi thoát bình thường; 1 khi lỗi tham số hoặc lỗi khởi tạo.
 * ----------------------------------------------------------------------------
 */
int main(int argc, char *argv[])
{
    /* Cấu hình mặc định cho màn hình ILI9341 trên bo Orange Pi Zero 3W */
    ili9341_dma_config_t lcd_cfg = {
        .spi_dev         = "/dev/spidev3.0",  /* Bus SPI3 CS0 */
        .dc_gpio         = 139U,              /* Pin 15 (PE11) */
        .rst_gpio        = 96U,               /* Pin 22 (PD0) */
        .led_gpio        = 0U,                /* Chưa gán chân đèn nền */
        .has_led         = false,             /* Mặc định đèn nền nối thẳng 3.3V */
        .spi_speed_hz    = 16000000U,         /* 16 MHz an toàn cho dây cắm DuPont */
        .max_chunk_bytes = 4096U,             /* Chunk 4 KB mỗi lần ioctl */
    };
    /* Cấu hình mặc định cho 4 nút nhấn điều hướng (ưu tiên libgpiod v2 nếu chưa chỉ định --evdev) */
    btn_config_t btn_cfg = {
        .evdev_path    = NULL,             /* Để NULL -> mặc định dùng libgpiod v2 */
        .gpiochip_path = "/dev/gpiochip0", /* Chip PIO chính trên Allwinner A733 */
        .pin_up        = 97U,              /* Pin 32 (PD1) */
        .pin_down      = 98U,              /* Pin 36 (PD2) */
        .pin_ok        = 99U,              /* Pin 33 (PD3) */
        .pin_esc       = 100U,             /* Pin 37 (PD4) */
        .debounce_us   = 20000U,           /* Lọc dội cơ học tầng kernel: 20 ms */
        .cooldown_ms   = 80U,              /* Bảo vệ chống nhấn đúp phần mềm: 80 ms */
    };
    bool          bench_mode = false;  /* Cờ chế độ đo hiệu năng --bench */
    lv_display_t *disp       = NULL;   /* Tay cầm đối tượng màn hình của LVGL v9 */
    uint64_t      last_tick  = 0ULL;   /* Mốc thời gian lần cập nhật lv_tick_inc gần nhất */
    uint64_t      last_wd    = 0ULL;   /* Mốc thời gian lần gửi WATCHDOG=1 gần nhất */
    int           i;

    /* Bước 1: Duyệt và phân tích các tham số dòng lệnh truyền từ systemd unit hoặc shell */
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--spi") == 0 && (i + 1) < argc) {
            lcd_cfg.spi_dev = argv[++i];
        } else if (strcmp(argv[i], "--dc") == 0 && (i + 1) < argc) {
            lcd_cfg.dc_gpio = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--rst") == 0 && (i + 1) < argc) {
            lcd_cfg.rst_gpio = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--led") == 0 && (i + 1) < argc) {
            lcd_cfg.led_gpio = (uint32_t)strtoul(argv[++i], NULL, 10);
            lcd_cfg.has_led  = true;  /* Kích hoạt điều khiển chân LED nếu người dùng có truyền --led */
        } else if (strcmp(argv[i], "--speed") == 0 && (i + 1) < argc) {
            lcd_cfg.spi_speed_hz = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--chunk") == 0 && (i + 1) < argc) {
            lcd_cfg.max_chunk_bytes = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--evdev") == 0 && (i + 1) < argc) {
            btn_cfg.evdev_path = argv[++i];
        } else if (strcmp(argv[i], "--btn-up") == 0 && (i + 1) < argc) {
            btn_cfg.pin_up = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--btn-down") == 0 && (i + 1) < argc) {
            btn_cfg.pin_down = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--btn-ok") == 0 && (i + 1) < argc) {
            btn_cfg.pin_ok = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--btn-esc") == 0 && (i + 1) < argc) {
            btn_cfg.pin_esc = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--bench") == 0) {
            bench_mode = true;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Tham số không hợp lệ: %s\n", argv[i]);
            print_usage(argv[0]);
            return 1;
        }
    }

    /* Bước 2: Đăng ký hàm bắt tín hiệu dừng sạch cho Ctrl+C (SIGINT) và systemctl stop (SIGTERM) */
    signal(SIGINT,  signal_handler);
    signal(SIGTERM, signal_handler);

    /* Bước 3a: Khởi tạo màn hình LCD SPI ILI9341 */
    if (ili9341_dma_init(&lcd_cfg) < 0) {
        return 1;
    }

    /* Nếu chạy chế độ --bench: đo tốc độ SPI DMA trực tiếp rồi thoát, không cần bật nút nhấn/LVGL */
    if (bench_mode) {
        int32_t brc = run_dma_benchmark();
        ili9341_dma_deinit();
        return (brc < 0) ? 1 : 0;
    }

    /* Bước 3b: Khởi tạo driver 4 nút nhấn phần cứng (evdev hoặc libgpiod v2) */
    if (btn_irq_init(&btn_cfg) < 0) {
        ili9341_dma_deinit();  /* Thu hồi màn hình nếu khởi tạo nút nhấn thất bại */
        return 1;
    }

    /* Bước 3c: Khởi tạo tầng IPC (SHM reader + socket /run/ce224/hmi.sock) */
    if (ipc_init() < 0) {
        btn_irq_deinit();      /* Thu hồi theo thứ tự ngược lại */
        ili9341_dma_deinit();
        return 1;
    }

    /* Bước 4: Khởi tạo lõi đồ họa LVGL v9.2.2 và gắn bộ đệm vẽ từng phần */
    lv_init();
    disp = lv_display_create(ILI9341_HOR_RES, ILI9341_VER_RES);        /* Tạo màn hình logic 320x240 */
    lv_display_set_flush_cb(disp, ili9341_dma_lvgl_flush_cb);          /* Gắn hàm đẩy pixel ra SPI */
    /*
     * Đăng ký 1 bộ đệm vẽ tĩnh (single buffer) 153,600 bytes ở chế độ PARTIAL:
     * LVGL chỉ vẽ lại đúng vùng hình chữ nhật có thay đổi (dirty rect) rồi gọi flush_cb.
     */
    lv_display_set_buffers(disp, g_lv_draw_buf, NULL,
                           sizeof(g_lv_draw_buf),
                           LV_DISPLAY_RENDER_MODE_PARTIAL);

    /* Xây dựng toàn bộ các widget màn hình giao diện và dựng ngay khung hình đầu tiên */
    ui_screens_init();
    (void)lv_timer_handler();

    /* Bước 5: Thông báo cho systemd biết dịch vụ đã khởi động xong hoàn toàn */
    systemd_notify("READY=1");
    printf("[MAIN] CE224 HMI đang chạy (320x240 LVGL + DMA + GPIO IRQ)\n");
    fflush(stdout);  /* Đẩy log ra journald ngay lập tức thay vì chờ đầy buffer */

    /* Khởi tạo mốc thời gian cho vòng lặp chính và bộ đếm Watchdog */
    last_tick = monotonic_ms();
    last_wd   = last_tick;

    /*
     * ========================================================================
     * VÒNG LẶP SỰ KIỆN CHÍNH (MAIN EVENT LOOP ~200 Hz)
     * Chạy liên tục cho tới khi nhận tín hiệu SIGINT hoặc SIGTERM (g_running=0).
     * ========================================================================
     */
    while (g_running) {
        uint64_t    now_ms = monotonic_ms();
        /* Tính số mili-giây thực tế đã trôi qua từ chu kỳ trước (bảo vệ không bị số âm) */
        uint64_t    delta  = (now_ms >= last_tick) ? (now_ms - last_tick) : 0ULL;
        btn_event_t bev;
        ipc_event_t iev;
        uint32_t    guard;

        /* Cung cấp nhịp đồng hồ thời gian thực cho bộ đếm/hoạt ảnh nội bộ của LVGL */
        if (delta > 0ULL) {
            lv_tick_inc((uint32_t)delta);
            last_tick = now_ms;
        }

        /* Rút tối đa 16 sự kiện nút vật lý mỗi chu kỳ (bounded loop chống khóa vòng lặp) */
        for (guard = 0U; guard < 16U; guard++) {
            if (!btn_irq_pop(&bev)) {
                break;  /* Hàng đợi nút nhấn đã rỗng -> thoát sớm ngay */
            }
            printf("[BTN] Nhấn nút: %s\n", btn_id_name(bev.id));
            fflush(stdout);
            ui_screens_handle_button(bev.id);  /* Chuyển phím nhấn vào máy trạng thái giao diện */
        }

        /* Rút tối đa 16 gói IPC từ Python / test script (bounded loop chống ngập gói) */
        for (guard = 0U; guard < 16U; guard++) {
            if (!ipc_poll_events(&iev)) {
                break;  /* Không còn gói Datagram chờ trong socket -> thoát sớm */
            }
            ui_screens_handle_ipc(&iev);  /* Cập nhật giao diện theo sự kiện SENSOR_UPD/CHART/BTN */
        }

        /* Cập nhật dữ liệu SHM định kỳ, đồng hồ hiển thị và kiểm tra mất kết nối ESP32 */
        ui_screens_tick(now_ms);
        /* Chạy trình quản lý tác vụ LVGL: tính toán layout, vẽ vùng bẩn và gọi flush_cb đẩy SPI */
        (void)lv_timer_handler();

        /* Đập nhịp tim cho systemd Watchdog mỗi 10 giây để khẳng định HMI không bị treo */
        if ((now_ms - last_wd) >= WATCHDOG_PERIOD_MS) {
            systemd_notify("WATCHDOG=1");
            last_wd = now_ms;
        }

        /* Nhường CPU 5 ms cho hệ điều hành & tiến trình khác (giữ tải CPU nền rất thấp) */
        usleep(LOOP_SLEEP_US);
    }

    /* Bước 6: Quy trình tắt dịch vụ an toàn (dọn dẹp theo thứ tự ngược lúc khởi tạo) */
    printf("[MAIN] Đang dừng CE224 HMI...\n");
    systemd_notify("STOPPING=1");  /* Báo systemd biết tiến trình đang chủ động tắt lịch sự */
    ipc_deinit();                  /* 1. Gỡ SHM và xóa /run/ce224/hmi.sock */
    btn_irq_deinit();              /* 2. Đánh thức stop_pipe, join luồng nút nhấn và nhả 4 GPIO */
    ili9341_dma_deinit();          /* 3. Tắt đèn nền, nhả chân DC/RST và đóng /dev/spidev3.0 */
    printf("[MAIN] Đã thoát an toàn.\n");
    return 0;
}
