/*
 * ili9341.h — ILI9341 TFT Userspace Driver API (libgpiod v2 + spidev)
 *
 * Giao tiếp trực tiếp qua /dev/spidev3.0 (hoặc /dev/spidev3.1) + libgpiod v2.
 * Không cần kernel module. Không cần Device Tree Overlay.
 *
 * Build:
 *   gcc -std=c99 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -Wconversion -Wshadow \
 *       -O2 -g -o ili9341_demo main.c ili9341.c -lgpiod
 */
#ifndef ILI9341_H
#define ILI9341_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* ------------------------------------------------------------------ */
/* Geometry                                                            */
/* ------------------------------------------------------------------ */
#define ILI9341_WIDTH      240U
#define ILI9341_HEIGHT     320U
#define ILI9341_FB_BYTES   (ILI9341_WIDTH * ILI9341_HEIGHT * 2U) /* 153600 B */

/* ------------------------------------------------------------------ */
/* RGB565 color helper (r:0-31, g:0-63, b:0-31)                       */
/* ------------------------------------------------------------------ */
#define ILI9341_COLOR(r, g, b) \
    (uint16_t)(((uint16_t)((uint16_t)(r) & 0x1FU) << 11U) | \
               ((uint16_t)((uint16_t)(g) & 0x3FU) <<  5U) | \
               ((uint16_t)((uint16_t)(b) & 0x1FU)))

/* ------------------------------------------------------------------ */
/* Predefined colors (RGB565)                                          */
/* ------------------------------------------------------------------ */
#define ILI9341_BLACK     ILI9341_COLOR( 0U,  0U,  0U)
#define ILI9341_WHITE     ILI9341_COLOR(31U, 63U, 31U)
#define ILI9341_RED       ILI9341_COLOR(31U,  0U,  0U)
#define ILI9341_GREEN     ILI9341_COLOR( 0U, 63U,  0U)
#define ILI9341_BLUE      ILI9341_COLOR( 0U,  0U, 31U)
#define ILI9341_YELLOW    ILI9341_COLOR(31U, 63U,  0U)
#define ILI9341_CYAN      ILI9341_COLOR( 0U, 63U, 31U)
#define ILI9341_MAGENTA   ILI9341_COLOR(31U,  0U, 31U)
#define ILI9341_ORANGE    ILI9341_COLOR(31U, 40U,  0U)
#define ILI9341_GRAY      ILI9341_COLOR(15U, 31U, 15U)
#define ILI9341_DARKGRAY  ILI9341_COLOR( 7U, 15U,  7U)

/* ------------------------------------------------------------------ */
/* Font cell size (font5x7 embedded)                                   */
/* ------------------------------------------------------------------ */
#define FONT_W   5U
#define FONT_H   7U
#define FONT_GAP 1U
#define CHAR_W   (FONT_W + FONT_GAP)

/* ------------------------------------------------------------------ */
/* Configuration passed to ili9341_init()                              */
/*                                                                     */
/* Lưu ý trên Orange Pi Zero 3W:                                       */
/*   Điền trực tiếp số cột "GPIO" từ lệnh `sudo gpio readall`:         */
/*     - GPIO 0..351   tự động map vào /dev/gpiochip0 (offset = gpio)  */
/*     - GPIO 352..415 tự động map vào /dev/gpiochip1 (offset -= 352)  */
/* ------------------------------------------------------------------ */
typedef struct {
    const char *spi_dev;      /* "/dev/spidev3.0" hoặc "/dev/spidev3.1" */
    uint32_t    dc_gpio;      /* Số GPIO của chân DC  (VD: 139 = Pin 15 PE11) */
    uint32_t    rst_gpio;     /* Số GPIO của chân RST (VD: 96  = Pin 22 PD0)  */
    uint32_t    led_gpio;     /* Số GPIO của chân LED (nếu has_led = true)    */
    bool        has_led;      /* true nếu điều khiển LED backlight bằng GPIO   */
    uint32_t    spi_speed_hz; /* VD: 32000000U (32 MHz) */
    uint16_t    rotation;     /* 0 | 90 | 180 | 270 */
} ili9341_config_t;

typedef struct ili9341_priv ili9341_t;

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */
ili9341_t *ili9341_init(const ili9341_config_t *cfg);
void       ili9341_deinit(ili9341_t *dev);

uint16_t   ili9341_width(const ili9341_t *dev);
uint16_t   ili9341_height(const ili9341_t *dev);

void       ili9341_fill_screen(ili9341_t *dev, uint16_t color);
void       ili9341_draw_pixel(ili9341_t *dev, uint16_t x, uint16_t y, uint16_t color);
void       ili9341_fill_rect(ili9341_t *dev,
                              uint16_t x, uint16_t y,
                              uint16_t w, uint16_t h,
                              uint16_t color);
void       ili9341_draw_char(ili9341_t *dev,
                              uint16_t x, uint16_t y,
                              char c, uint16_t fg, uint16_t bg);
void       ili9341_draw_string(ili9341_t *dev,
                                uint16_t x, uint16_t y,
                                const char *str,
                                uint16_t fg, uint16_t bg);
int32_t    ili9341_push_fb(ili9341_t *dev);

#endif /* ILI9341_H */
