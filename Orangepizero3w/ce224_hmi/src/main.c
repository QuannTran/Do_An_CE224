/*
 * main.c — CE224 Smart Irrigation LVGL HMI Service (Orange Pi Zero 3W)
 *
 * Kiến trúc:
 *   - Main Thread : LVGL v9.2.2 + Máy trạng thái Menu + SPI DMA Flush +
 *                   POSIX SHM Reader + Unix DGRAM Socket + systemd Watchdog.
 *   - Thread 2    : btn_irq_thread (libgpiod v2 Hardware Edge Interrupt + poll).
 *   - Tiến trình 2: Database_manager.py (SQLite WAL + SHM Seqlock Writer).
 */

#include "lvgl.h"
#include "ili9341_dma.h"
#include "btn_irq.h"
#include "ce224_ipc.h"
#include "ui_screens.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stddef.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/resource.h>

#define WATCHDOG_PERIOD_MS  10000ULL
#define LOOP_SLEEP_US       5000U

static volatile sig_atomic_t g_running = 1;

/*
 * Draw buffer tĩnh 153,600 bytes (full-screen 320x240 RGB565) ở chế độ
 * LV_DISPLAY_RENDER_MODE_PARTIAL:
 *   - Chỉ vùng thay đổi mới được vẽ, không phải toàn bộ màn hình.
 *   - Kể cả khi chuyển màn hình mới, toàn bộ 320x240 được vẽ trong 1 lần
 *     và đẩy qua SPI DMA bằng ĐÚNG 1 LỆNH ioctl (khi spidev.bufsiz=163840).
 */
static uint8_t  g_lv_draw_buf[ILI9341_FB_BYTES];
static uint16_t g_bench_buf[ILI9341_FB_PIXELS];

static void signal_handler(int sig)
{
    (void)sig;
    g_running = 0;
}

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000ULL) + ((uint64_t)ts.tv_nsec / 1000000ULL);
}

static uint64_t monotonic_us(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000000ULL) + ((uint64_t)ts.tv_nsec / 1000ULL);
}

static void systemd_notify(const char *state)
{
    const char        *sock_path = getenv("NOTIFY_SOCKET");
    int                fd;
    struct sockaddr_un addr;
    size_t             path_len;
    socklen_t          addr_len;

    if (!sock_path || !state || (sock_path[0] != '/' && sock_path[0] != '@')) {
        return;
    }

    path_len = strlen(sock_path);
    if (path_len >= sizeof(addr.sun_path)) {
        return;
    }

    fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, sock_path, path_len);
    if (addr.sun_path[0] == '@') {
        addr.sun_path[0] = '\0';
    }
    addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + path_len);

    (void)sendto(fd, state, strlen(state), MSG_NOSIGNAL,
                 (const struct sockaddr *)&addr, addr_len);
    close(fd);
}

static int32_t run_dma_benchmark(void)
{
    static const uint16_t colors[4] = { 0xF800U, 0x07E0U, 0x001FU, 0x0000U };
    struct rusage         ru0;
    struct rusage         ru1;
    uint64_t              t0;
    uint64_t              t1;
    uint32_t              i;
    ili9341_dma_stats_t   st;
    double                wall_s;
    double                cpu_s;
    double                fps;
    double                bw_mb;

    printf("=== CE224 SPI DMA Benchmark (bufsiz=%u B) ===\n",
           ili9341_dma_get_bufsiz());

    /* 1. Full-screen 320x240 x 30 frames */
    ili9341_dma_reset_stats();
    getrusage(RUSAGE_SELF, &ru0);
    t0 = monotonic_us();

    for (i = 0U; i < 30U; i++) {
        uint16_t col = colors[i % 4U];
        uint32_t p;
        for (p = 0U; p < ILI9341_FB_PIXELS; p++) {
            g_bench_buf[p] = col;
        }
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
        for (p = 0U; p < (120U * 24U); p++) {
            g_bench_buf[p] = col;
        }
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

static void print_usage(const char *prog)
{
    printf("Sử dụng: %s [tùy chọn]\n"
           "  --spi <path>       Thiết bị SPI (mặc định: /dev/spidev3.0)\n"
           "  --dc <gpio>        GPIO chân DC  (mặc định: 139 = Pin 15 PE11)\n"
           "  --rst <gpio>       GPIO chân RST (mặc định: 96  = Pin 22 PD0)\n"
           "  --led <gpio>       GPIO chân LED backlight (tùy chọn)\n"
           "  --speed <hz>       Tốc độ SPI DMA pixel (mặc định: 24000000)\n"
           "  --btn-up <gpio>    GPIO nút UP   (mặc định: 97  = Pin 32 PD1)\n"
           "  --btn-down <gpio>  GPIO nút DOWN (mặc định: 98  = Pin 36 PD2)\n"
           "  --btn-ok <gpio>    GPIO nút OK   (mặc định: 99  = Pin 33 PD3)\n"
           "  --btn-esc <gpio>   GPIO nút ESC  (mặc định: 100 = Pin 37 PD4)\n"
           "  --bench            Đo FPS & CPU SPI DMA rồi thoát\n"
           "  --help             Hiển thị trợ giúp\n",
           prog);
}

int main(int argc, char *argv[])
{
    ili9341_dma_config_t lcd_cfg = {
        .spi_dev      = "/dev/spidev3.0",
        .dc_gpio      = 139U,
        .rst_gpio     = 96U,
        .led_gpio     = 0U,
        .has_led      = false,
        .spi_speed_hz = 16000000U,
    };
    btn_config_t btn_cfg = {
        .gpiochip_path = "/dev/gpiochip0",
        .pin_up        = 97U,
        .pin_down      = 98U,
        .pin_ok        = 99U,
        .pin_esc       = 100U,
        .debounce_us   = 20000U,
        .cooldown_ms   = 80U,
    };
    bool          bench_mode = false;
    lv_display_t *disp       = NULL;
    uint64_t      last_tick  = 0ULL;
    uint64_t      last_wd    = 0ULL;
    int           i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--spi") == 0 && (i + 1) < argc) {
            lcd_cfg.spi_dev = argv[++i];
        } else if (strcmp(argv[i], "--dc") == 0 && (i + 1) < argc) {
            lcd_cfg.dc_gpio = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--rst") == 0 && (i + 1) < argc) {
            lcd_cfg.rst_gpio = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--led") == 0 && (i + 1) < argc) {
            lcd_cfg.led_gpio = (uint32_t)strtoul(argv[++i], NULL, 10);
            lcd_cfg.has_led  = true;
        } else if (strcmp(argv[i], "--speed") == 0 && (i + 1) < argc) {
            lcd_cfg.spi_speed_hz = (uint32_t)strtoul(argv[++i], NULL, 10);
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

    signal(SIGINT,  signal_handler);
    signal(SIGTERM, signal_handler);

    if (ili9341_dma_init(&lcd_cfg) < 0) {
        return 1;
    }

    if (bench_mode) {
        int32_t brc = run_dma_benchmark();
        ili9341_dma_deinit();
        return (brc < 0) ? 1 : 0;
    }

    if (btn_irq_init(&btn_cfg) < 0) {
        ili9341_dma_deinit();
        return 1;
    }

    if (ipc_init() < 0) {
        btn_irq_deinit();
        ili9341_dma_deinit();
        return 1;
    }

    /* Khởi tạo LVGL v9 */
    lv_init();
    disp = lv_display_create(ILI9341_HOR_RES, ILI9341_VER_RES);
    lv_display_set_flush_cb(disp, ili9341_dma_lvgl_flush_cb);
    lv_display_set_buffers(disp, g_lv_draw_buf, NULL,
                           sizeof(g_lv_draw_buf),
                           LV_DISPLAY_RENDER_MODE_PARTIAL);

    ui_screens_init();
    (void)lv_timer_handler();

    systemd_notify("READY=1");
    printf("[MAIN] CE224 HMI đang chạy (320x240 LVGL + DMA + GPIO IRQ)\n");
    fflush(stdout);

    last_tick = monotonic_ms();
    last_wd   = last_tick;

    while (g_running) {
        uint64_t    now_ms = monotonic_ms();
        uint64_t    delta  = (now_ms >= last_tick) ? (now_ms - last_tick) : 0ULL;
        btn_event_t bev;
        ipc_event_t iev;
        uint32_t    guard;

        if (delta > 0ULL) {
            lv_tick_inc((uint32_t)delta);
            last_tick = now_ms;
        }

        /* Rút tối đa 16 sự kiện nút vật lý mỗi chu kỳ (bounded loop) */
        for (guard = 0U; guard < 16U; guard++) {
            if (!btn_irq_pop(&bev)) {
                break;
            }
            printf("[BTN] Nhấn nút: %s\n", btn_id_name(bev.id));
            fflush(stdout);
            ui_screens_handle_button(bev.id);
        }

        /* Rút tối đa 16 gói IPC từ Python / test script */
        for (guard = 0U; guard < 16U; guard++) {
            if (!ipc_poll_events(&iev)) {
                break;
            }
            ui_screens_handle_ipc(&iev);
        }

        ui_screens_tick(now_ms);
        (void)lv_timer_handler();

        if ((now_ms - last_wd) >= WATCHDOG_PERIOD_MS) {
            systemd_notify("WATCHDOG=1");
            last_wd = now_ms;
        }

        usleep(LOOP_SLEEP_US);
    }

    printf("[MAIN] Đang dừng CE224 HMI...\n");
    systemd_notify("STOPPING=1");
    ipc_deinit();
    btn_irq_deinit();
    ili9341_dma_deinit();
    printf("[MAIN] Đã thoát an toàn.\n");
    return 0;
}
