/*
 * main.c — Demo ILI9341 Userspace Driver (libgpiod v2 + spidev)
 *
 * Sơ đồ chân 40-pin Header trên Orange Pi Zero 3W (theo `sudo gpio readall`):
 *   - VCC       : Physical Pin 1  (3.3V)
 *   - GND       : Physical Pin 6  (GND)
 *   - SPI3 MOSI : Physical Pin 19 (PE2  / GPIO 130)
 *   - SPI3 MISO : Physical Pin 21 (PE3  / GPIO 131 - có thể không cắm)
 *   - SPI3 SCLK : Physical Pin 23 (PE1  / GPIO 129)
 *   - SPI3 CS0  : Physical Pin 24 (PE0  / GPIO 128) -> /dev/spidev3.0
 *   - SPI3 CS1  : Physical Pin 26 (PE4  / GPIO 132) -> /dev/spidev3.1
 *   - DC / RS   : Physical Pin 15 (PE11 / GPIO 139)
 *   - RESET     : Physical Pin 22 (PD0  / GPIO 96)
 */

#include "ili9341.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>
#include <signal.h>
#include <string.h>

static volatile sig_atomic_t g_running = 1;

static void signal_handler(int sig)
{
    (void)sig;
    g_running = 0;
}

static void print_usage(const char *prog)
{
    printf("Sử dụng: %s [tùy chọn]\n"
           "  --spi <path>     Thiết bị SPI (mặc định: /dev/spidev3.0)\n"
           "  --dc  <gpio>     Số GPIO cột 'GPIO' trong gpio readall (mặc định: 139 = Pin 15 PE11)\n"
           "  --rst <gpio>     Số GPIO cột 'GPIO' trong gpio readall (mặc định: 96  = Pin 22 PD0)\n"
           "  --led <gpio>     Số GPIO cho chân LED backlight (tùy chọn)\n"
           "  --speed <hz>     Tốc độ SPI đẩy ảnh Hz (mặc định: 16000000)\n"
           "  --rot <deg>      Góc xoay: 0, 90, 180, 270 (mặc định: 180 = dọc 240x320)\n"
           "  --once           Chạy 1 vòng demo rồi giữ màn hình thông tin\n"
           "  --help           Hiển thị trợ giúp này\n",
           prog);
}

/* ------------------------------------------------------------------ */
/* Demo 1: Màu trơn từng màu                                          */
/* ------------------------------------------------------------------ */
static void demo_solid_colors(ili9341_t *dev)
{
    static const uint16_t colors[] = {
        ILI9341_RED, ILI9341_GREEN, ILI9341_BLUE, ILI9341_BLACK, ILI9341_WHITE,
    };
    uint8_t i;

    printf("[Demo 1] Solid colors...\n");
    for (i = 0U; i < (uint8_t)(sizeof(colors) / sizeof(colors[0])); i++) {
        if (!g_running) { break; }
        ili9341_fill_screen(dev, colors[i]);
        usleep(400000U);
    }
}

/* ------------------------------------------------------------------ */
/* Demo 2: Thanh màu (Color Bars)                                      */
/* ------------------------------------------------------------------ */
static void demo_color_bars(ili9341_t *dev)
{
    static const uint16_t colors[] = {
        ILI9341_RED,     ILI9341_GREEN,   ILI9341_BLUE,
        ILI9341_YELLOW,  ILI9341_CYAN,    ILI9341_MAGENTA,
        ILI9341_WHITE,   ILI9341_ORANGE,
    };
    uint16_t w     = ili9341_width(dev);
    uint16_t h     = ili9341_height(dev);
    uint16_t n_col = (uint16_t)(sizeof(colors) / sizeof(colors[0]));
    uint16_t bar_w = (uint16_t)(w / n_col);
    uint16_t i;

    printf("[Demo 2] Color bars...\n");
    ili9341_fill_rect(dev, 0U, 0U, w, h, ILI9341_BLACK);

    for (i = 0U; i < n_col; i++) {
        ili9341_fill_rect(dev, (uint16_t)(i * bar_w), 0U, bar_w, h, colors[i]);
    }
    (void)ili9341_push_fb(dev);
    usleep(1500000U);
}

/* ------------------------------------------------------------------ */
/* Demo 3: Vẽ ô vuông lồng nhau                                       */
/* ------------------------------------------------------------------ */
static void demo_nested_rects(ili9341_t *dev)
{
    static const uint16_t colors[] = {
        ILI9341_RED,    ILI9341_GREEN, ILI9341_BLUE,
        ILI9341_YELLOW, ILI9341_CYAN,  ILI9341_MAGENTA,
    };
    uint16_t w = ili9341_width(dev);
    uint16_t h = ili9341_height(dev);
    uint16_t i;

    printf("[Demo 3] Nested rectangles...\n");
    ili9341_fill_rect(dev, 0U, 0U, w, h, ILI9341_BLACK);

    for (i = 0U; i < 6U; i++) {
        uint16_t margin = (uint16_t)(i * 15U);
        if ((uint16_t)(2U * margin) >= w || (uint16_t)(2U * margin) >= h) {
            break;
        }
        ili9341_fill_rect(dev,
                           margin, margin,
                           (uint16_t)(w - 2U * margin),
                           (uint16_t)(h - 2U * margin),
                           colors[i % 6U]);
    }
    (void)ili9341_push_fb(dev);
    usleep(1500000U);
}

/* ------------------------------------------------------------------ */
/* Demo 4: Text                                                        */
/* ------------------------------------------------------------------ */
static void demo_text(ili9341_t *dev, const ili9341_config_t *cfg)
{
    char     line_buf[64];
    uint16_t w = ili9341_width(dev);
    uint16_t h = ili9341_height(dev);

    printf("[Demo 4] Text rendering...\n");
    ili9341_fill_rect(dev, 0U, 0U, w, h, ILI9341_BLACK);

    /* Vẽ viền khung quanh toàn bộ màn hình để kiểm tra đủ 4 cạnh */
    ili9341_fill_rect(dev, 0U, 0U, w, 2U, ILI9341_CYAN);
    ili9341_fill_rect(dev, 0U, (uint16_t)(h - 2U), w, 2U, ILI9341_CYAN);
    ili9341_fill_rect(dev, 0U, 0U, 2U, h, ILI9341_CYAN);
    ili9341_fill_rect(dev, (uint16_t)(w - 2U), 0U, 2U, h, ILI9341_CYAN);

    ili9341_draw_string(dev, 8U, 10U,
                        "Orange Pi Zero 3W (A733)",
                        ILI9341_YELLOW, ILI9341_BLACK);

    ili9341_draw_string(dev, 8U, 26U,
                        "ILI9341 Userspace C Driver",
                        ILI9341_WHITE, ILI9341_BLACK);

    (void)snprintf(line_buf, sizeof(line_buf), "SPI : %s (%u MHz)",
                   cfg->spi_dev, cfg->spi_speed_hz / 1000000U);
    ili9341_draw_string(dev, 8U, 46U, line_buf, ILI9341_CYAN, ILI9341_BLACK);

    (void)snprintf(line_buf, sizeof(line_buf), "DC  : GPIO %u (Pin 15)", cfg->dc_gpio);
    ili9341_draw_string(dev, 8U, 62U, line_buf, ILI9341_GREEN, ILI9341_BLACK);

    (void)snprintf(line_buf, sizeof(line_buf), "RST : GPIO %u (Pin 22)", cfg->rst_gpio);
    ili9341_draw_string(dev, 8U, 78U, line_buf, ILI9341_GREEN, ILI9341_BLACK);

    (void)snprintf(line_buf, sizeof(line_buf), "Size: %ux%u (rot=%u)",
                   w, h, cfg->rotation);
    ili9341_draw_string(dev, 8U, 98U, line_buf, ILI9341_ORANGE, ILI9341_BLACK);

    ili9341_draw_string(dev, 8U, 118U,
                        "Full Screen GRAM Verified!",
                        ILI9341_MAGENTA, ILI9341_BLACK);

    ili9341_draw_string(dev, 8U, 142U,
                        "0123456789 !@#$%^&*()",
                        ILI9341_WHITE, ILI9341_BLACK);

    ili9341_draw_string(dev, 8U, 158U,
                        "ABCDEFGHIJKLMNOPQRSTUVWXYZ",
                        ILI9341_WHITE, ILI9341_BLACK);

    ili9341_draw_string(dev, 8U, 174U,
                        "abcdefghijklmnopqrstuvwxyz",
                        ILI9341_GRAY, ILI9341_BLACK);

    (void)ili9341_push_fb(dev);
    usleep(2000000U);
}

/* ------------------------------------------------------------------ */
/* Demo 5: Gradient                                                    */
/* ------------------------------------------------------------------ */
static void demo_gradient(ili9341_t *dev)
{
    uint16_t w = ili9341_width(dev);
    uint16_t h = ili9341_height(dev);
    uint16_t x;

    printf("[Demo 5] Gradient...\n");
    for (x = 0U; x < w; x++) {
        uint16_t r5 = (uint16_t)(31U - ((uint32_t)x * 31U) / w);
        uint16_t g6 = (uint16_t)(((uint32_t)x * 63U) / w);
        uint16_t b5 = (uint16_t)(((uint32_t)x * 31U) / w);
        ili9341_fill_rect(dev, x, 0U, 1U, h, ILI9341_COLOR(r5, g6, b5));
    }
    (void)ili9341_push_fb(dev);
    usleep(1500000U);
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */
int main(int argc, char *argv[])
{
    ili9341_config_t cfg = {
        .spi_dev      = "/dev/spidev3.0",
        .dc_gpio      = 139U,        /* Pin 15 (PE11) */
        .rst_gpio     = 96U,         /* Pin 22 (PD0)  */
        .led_gpio     = 0U,
        .has_led      = false,
        .spi_speed_hz = 16000000U,   /* 16 MHz cho pixel data (2 MHz cho cmd) */
        .rotation     = 0U,          /* 0° = Dọc 240x320 (đầu cáp 14-pin ở trên) */
    };
    bool       run_once = false;
    ili9341_t *dev      = NULL;
    int        i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--spi") == 0 && (i + 1) < argc) {
            cfg.spi_dev = argv[++i];
        } else if (strcmp(argv[i], "--dc") == 0 && (i + 1) < argc) {
            cfg.dc_gpio = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--rst") == 0 && (i + 1) < argc) {
            cfg.rst_gpio = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--led") == 0 && (i + 1) < argc) {
            cfg.led_gpio = (uint32_t)strtoul(argv[++i], NULL, 10);
            cfg.has_led  = true;
        } else if (strcmp(argv[i], "--speed") == 0 && (i + 1) < argc) {
            cfg.spi_speed_hz = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--rot") == 0 && (i + 1) < argc) {
            cfg.rotation = (uint16_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--once") == 0) {
            run_once = true;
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

    printf("=== ILI9341 Userspace C Demo (Orange Pi Zero 3W) ===\n");
    printf("SPI : %s @ %u Hz\n", cfg.spi_dev, cfg.spi_speed_hz);
    printf("DC  : GPIO %u | RST : GPIO %u | Rot : %u\n",
           cfg.dc_gpio, cfg.rst_gpio, cfg.rotation);

    dev = ili9341_init(&cfg);
    if (!dev) {
        fprintf(stderr, "\n[LỖI] Không khởi tạo được ILI9341.\n");
        return 1;
    }

    do {
        demo_solid_colors(dev);
        if (!g_running) { break; }

        demo_color_bars(dev);
        if (!g_running) { break; }

        demo_nested_rects(dev);
        if (!g_running) { break; }

        demo_gradient(dev);
        if (!g_running) { break; }

        demo_text(dev, &cfg);
    } while (g_running && !run_once);

    printf("[Main] Đang đóng thiết bị (giữ khung hình cuối)...\n");
    ili9341_deinit(dev);
    printf("[Main] Hoàn tất.\n");
    return 0;
}
