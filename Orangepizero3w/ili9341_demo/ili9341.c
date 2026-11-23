/*
 * ili9341.c — ILI9341 / ILI9342 TFT Userspace Driver (libgpiod v2 + spidev)
 *
 * Target: Orange Pi Zero 3W (Allwinner A733 / sun60iw2, Debian Trixie arm64)
 * Library: libgpiod v2.2.x
 *
 * Cấu trúc GRAM phần cứng thực tế đã đo kiểm trên panel của bạn (MADCTL = 0x00):
 *   - Màu gốc: RGB (BGR = 0, MADCTL = 0x00)
 *   - Trục nhanh CASET (0x2A): 0..319 (320 pixel, đi từ cạnh trên đầu cáp 14-pin
 *     xuống cạnh dưới đầu 4-pin)
 *   - Trục chậm  PASET (0x2B): 0..239 (240 pixel, đi từ cạnh trái sang cạnh phải)
 *   - Địa chỉ trong bộ đệm d->fb: idx = (phys_p * 320 + phys_c) * 2
 *
 * Phép xoay 0° / 90° / 180° / 270° được tính chính xác bằng phần mềm:
 *   - rot = 0°   (240x320 Dọc  - đầu cáp 14-pin ở TRÊN)
 *   - rot = 90°  (320x240 Ngang - đầu cáp 14-pin ở TRÁI)
 *   - rot = 180° (240x320 Dọc  - đầu cáp 14-pin ở DƯỚI)
 *   - rot = 270° (320x240 Ngang - đầu cáp 14-pin ở PHẢI)
 */

#include "ili9341.h"

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <linux/spi/spidev.h>
#include <gpiod.h>

/* ------------------------------------------------------------------ */
/* Register Map                                                        */
/* ------------------------------------------------------------------ */
#define REG_SWRESET    0x01U
#define REG_SLPOUT     0x11U
#define REG_NORON      0x13U
#define REG_INVOFF     0x20U
#define REG_GAMMASET   0x26U
#define REG_DISPOFF    0x28U
#define REG_DISPON     0x29U
#define REG_CASET      0x2AU
#define REG_PASET      0x2BU
#define REG_RAMWR      0x2CU
#define REG_MADCTL     0x36U
#define REG_VSCRSADD   0x37U
#define REG_PIXFMT     0x3AU
#define REG_FRMCTR1    0xB1U
#define REG_DFUNCTR    0xB6U
#define REG_PWCTR1     0xC0U
#define REG_PWCTR2     0xC1U
#define REG_VMCTR1     0xC5U
#define REG_VMCTR2     0xC7U
#define REG_GMCTRP1    0xE0U
#define REG_GMCTRN1    0xE1U

/*
 * MADCTL = 0x00 (RGB order, MV=0, MX=0, MY=0):
 *   - Đã kiểm chứng trên ảnh thực tế: BGR=1 (0x08) làm đảo Đỏ <-> Xanh dương
 *     (Cyan thành Vàng, Vàng thành Cyan), nên panel này dùng RGB (0x00).
 *   - Ở MADCTL = 0x00: CASET = 0..319 (dọc), PASET = 0..239 (ngang).
 */
#define MADCTL_NATIVE     0x00U
#define HW_COL_MAX        320U   /* CASET: 0..319 */
#define HW_PAGE_MAX       240U   /* PASET: 0..239 */

/* spidev default max buffer (/sys/module/spidev/parameters/bufsiz = 4096) */
#define SPI_CHUNK_BYTES   4096U

/* Tốc độ SPI 2 MHz cho lệnh thanh ghi */
#define SPI_CMD_SPEED_HZ  2000000U

/* ------------------------------------------------------------------ */
/* Orange Pi Zero 3W GPIO chip boundary                                */
/* ------------------------------------------------------------------ */
#define SUN60I_GPIOCHIP0_LINES  352U

typedef struct {
    struct gpiod_chip         *chip;
    struct gpiod_line_request *req;
    uint32_t                   offset;
    uint32_t                   global_gpio;
    bool                       active;
} gpio_out_pin_t;

/* ------------------------------------------------------------------ */
/* Font 5x7 — ASCII 0x20 (' ') đến 0x7E ('~'), 95 ký tự               */
/* ------------------------------------------------------------------ */
static const uint8_t g_font5x7[95U][5U] = {
    { 0x00,0x00,0x00,0x00,0x00 }, /* 0x20 ' ' */
    { 0x00,0x00,0x5F,0x00,0x00 }, /* 0x21 '!' */
    { 0x00,0x07,0x00,0x07,0x00 }, /* 0x22 '"' */
    { 0x14,0x7F,0x14,0x7F,0x14 }, /* 0x23 '#' */
    { 0x24,0x2A,0x7F,0x2A,0x12 }, /* 0x24 '$' */
    { 0x23,0x13,0x08,0x64,0x62 }, /* 0x25 '%' */
    { 0x36,0x49,0x55,0x22,0x50 }, /* 0x26 '&' */
    { 0x00,0x05,0x03,0x00,0x00 }, /* 0x27 ''' */
    { 0x00,0x1C,0x22,0x41,0x00 }, /* 0x28 '(' */
    { 0x00,0x41,0x22,0x1C,0x00 }, /* 0x29 ')' */
    { 0x14,0x08,0x3E,0x08,0x14 }, /* 0x2A '*' */
    { 0x08,0x08,0x3E,0x08,0x08 }, /* 0x2B '+' */
    { 0x00,0x50,0x30,0x00,0x00 }, /* 0x2C ',' */
    { 0x08,0x08,0x08,0x08,0x08 }, /* 0x2D '-' */
    { 0x00,0x60,0x60,0x00,0x00 }, /* 0x2E '.' */
    { 0x20,0x10,0x08,0x04,0x02 }, /* 0x2F '/' */
    { 0x3E,0x51,0x49,0x45,0x3E }, /* 0x30 '0' */
    { 0x00,0x42,0x7F,0x40,0x00 }, /* 0x31 '1' */
    { 0x42,0x61,0x51,0x49,0x46 }, /* 0x32 '2' */
    { 0x21,0x41,0x45,0x4B,0x31 }, /* 0x33 '3' */
    { 0x18,0x14,0x12,0x7F,0x10 }, /* 0x34 '4' */
    { 0x27,0x45,0x45,0x45,0x39 }, /* 0x35 '5' */
    { 0x3C,0x4A,0x49,0x49,0x30 }, /* 0x36 '6' */
    { 0x01,0x71,0x09,0x05,0x03 }, /* 0x37 '7' */
    { 0x36,0x49,0x49,0x49,0x36 }, /* 0x38 '8' */
    { 0x06,0x49,0x49,0x29,0x1E }, /* 0x39 '9' */
    { 0x00,0x36,0x36,0x00,0x00 }, /* 0x3A ':' */
    { 0x00,0x56,0x36,0x00,0x00 }, /* 0x3B ';' */
    { 0x08,0x14,0x22,0x41,0x00 }, /* 0x3C '<' */
    { 0x14,0x14,0x14,0x14,0x14 }, /* 0x3D '=' */
    { 0x00,0x41,0x22,0x14,0x08 }, /* 0x3E '>' */
    { 0x02,0x01,0x51,0x09,0x06 }, /* 0x3F '?' */
    { 0x32,0x49,0x79,0x41,0x3E }, /* 0x40 '@' */
    { 0x7E,0x11,0x11,0x11,0x7E }, /* 0x41 'A' */
    { 0x7F,0x49,0x49,0x49,0x36 }, /* 0x42 'B' */
    { 0x3E,0x41,0x41,0x41,0x22 }, /* 0x43 'C' */
    { 0x7F,0x41,0x41,0x22,0x1C }, /* 0x44 'D' */
    { 0x7F,0x49,0x49,0x49,0x41 }, /* 0x45 'E' */
    { 0x7F,0x09,0x09,0x09,0x01 }, /* 0x46 'F' */
    { 0x3E,0x41,0x49,0x49,0x7A }, /* 0x47 'G' */
    { 0x7F,0x08,0x08,0x08,0x7F }, /* 0x48 'H' */
    { 0x00,0x41,0x7F,0x41,0x00 }, /* 0x49 'I' */
    { 0x20,0x40,0x41,0x3F,0x01 }, /* 0x4A 'J' */
    { 0x7F,0x08,0x14,0x22,0x41 }, /* 0x4B 'K' */
    { 0x7F,0x40,0x40,0x40,0x40 }, /* 0x4C 'L' */
    { 0x7F,0x02,0x0C,0x02,0x7F }, /* 0x4D 'M' */
    { 0x7F,0x04,0x08,0x10,0x7F }, /* 0x4E 'N' */
    { 0x3E,0x41,0x41,0x41,0x3E }, /* 0x4F 'O' */
    { 0x7F,0x09,0x09,0x09,0x06 }, /* 0x50 'P' */
    { 0x3E,0x41,0x51,0x21,0x5E }, /* 0x51 'Q' */
    { 0x7F,0x09,0x19,0x29,0x46 }, /* 0x52 'R' */
    { 0x46,0x49,0x49,0x49,0x31 }, /* 0x53 'S' */
    { 0x01,0x01,0x7F,0x01,0x01 }, /* 0x54 'T' */
    { 0x3F,0x40,0x40,0x40,0x3F }, /* 0x55 'U' */
    { 0x1F,0x20,0x40,0x20,0x1F }, /* 0x56 'V' */
    { 0x3F,0x40,0x38,0x40,0x3F }, /* 0x57 'W' */
    { 0x63,0x14,0x08,0x14,0x63 }, /* 0x58 'X' */
    { 0x07,0x08,0x70,0x08,0x07 }, /* 0x59 'Y' */
    { 0x61,0x51,0x49,0x45,0x43 }, /* 0x5A 'Z' */
    { 0x00,0x7F,0x41,0x41,0x00 }, /* 0x5B '[' */
    { 0x02,0x04,0x08,0x10,0x20 }, /* 0x5C '\' */
    { 0x00,0x41,0x41,0x7F,0x00 }, /* 0x5D ']' */
    { 0x04,0x02,0x01,0x02,0x04 }, /* 0x5E '^' */
    { 0x40,0x40,0x40,0x40,0x40 }, /* 0x5F '_' */
    { 0x00,0x01,0x02,0x04,0x00 }, /* 0x60 '`' */
    { 0x20,0x54,0x54,0x54,0x78 }, /* 0x61 'a' */
    { 0x7F,0x48,0x44,0x44,0x38 }, /* 0x62 'b' */
    { 0x38,0x44,0x44,0x44,0x20 }, /* 0x63 'c' */
    { 0x38,0x44,0x44,0x48,0x7F }, /* 0x64 'd' */
    { 0x38,0x54,0x54,0x54,0x18 }, /* 0x65 'e' */
    { 0x08,0x7E,0x09,0x01,0x02 }, /* 0x66 'f' */
    { 0x0C,0x52,0x52,0x52,0x3E }, /* 0x67 'g' */
    { 0x7F,0x08,0x04,0x04,0x78 }, /* 0x68 'h' */
    { 0x00,0x44,0x7D,0x40,0x00 }, /* 0x69 'i' */
    { 0x20,0x40,0x44,0x3D,0x00 }, /* 0x6A 'j' */
    { 0x7F,0x10,0x28,0x44,0x00 }, /* 0x6B 'k' */
    { 0x00,0x41,0x7F,0x40,0x00 }, /* 0x6C 'l' */
    { 0x7C,0x04,0x18,0x04,0x78 }, /* 0x6D 'm' */
    { 0x7C,0x08,0x04,0x04,0x78 }, /* 0x6E 'n' */
    { 0x38,0x44,0x44,0x44,0x38 }, /* 0x6F 'o' */
    { 0x7C,0x14,0x14,0x14,0x08 }, /* 0x70 'p' */
    { 0x08,0x14,0x14,0x18,0x7C }, /* 0x71 'q' */
    { 0x7C,0x08,0x04,0x04,0x08 }, /* 0x72 'r' */
    { 0x48,0x54,0x54,0x54,0x20 }, /* 0x73 's' */
    { 0x04,0x3F,0x44,0x40,0x20 }, /* 0x74 't' */
    { 0x3C,0x40,0x40,0x20,0x7C }, /* 0x75 'u' */
    { 0x1C,0x20,0x40,0x20,0x1C }, /* 0x76 'v' */
    { 0x3C,0x40,0x30,0x40,0x3C }, /* 0x77 'w' */
    { 0x44,0x28,0x10,0x28,0x44 }, /* 0x78 'x' */
    { 0x0C,0x50,0x50,0x50,0x3C }, /* 0x79 'y' */
    { 0x44,0x64,0x54,0x4C,0x44 }, /* 0x7A 'z' */
    { 0x00,0x08,0x36,0x41,0x00 }, /* 0x7B '{' */
    { 0x00,0x00,0x7F,0x00,0x00 }, /* 0x7C '|' */
    { 0x00,0x41,0x36,0x08,0x00 }, /* 0x7D '}' */
    { 0x10,0x08,0x08,0x10,0x08 }, /* 0x7E '~' */
};

/* ------------------------------------------------------------------ */
/* Private struct (tĩnh, trong BSS)                                    */
/* ------------------------------------------------------------------ */
struct ili9341_priv {
    int            spi_fd;
    gpio_out_pin_t dc_pin;
    gpio_out_pin_t rst_pin;
    gpio_out_pin_t led_pin;
    uint32_t       spi_speed_hz;
    uint16_t       rotation;
    uint16_t       width;
    uint16_t       height;
    /* Bộ đệm vật lý: 240 trang (PASET) x 320 cột (CASET) x 2 byte */
    uint8_t        fb[ILI9341_FB_BYTES];
};

static struct ili9341_priv g_dev;

/* ------------------------------------------------------------------ */
/* libgpiod v2 helper functions                                        */
/* ------------------------------------------------------------------ */
static int32_t gpio_pin_request_output(gpio_out_pin_t *pin,
                                       uint32_t global_gpio,
                                       const char *consumer,
                                       int32_t initial_val)
{
    const char                  *chip_path;
    struct gpiod_line_settings  *settings = NULL;
    struct gpiod_line_config    *line_cfg = NULL;
    struct gpiod_request_config *req_cfg  = NULL;
    enum gpiod_line_value        val;
    unsigned int                 offset_u;
    int32_t                      rc = -1;

    memset(pin, 0, sizeof(*pin));
    pin->global_gpio = global_gpio;

    if (global_gpio < SUN60I_GPIOCHIP0_LINES) {
        chip_path   = "/dev/gpiochip0";
        pin->offset = global_gpio;
    } else {
        chip_path   = "/dev/gpiochip1";
        pin->offset = global_gpio - SUN60I_GPIOCHIP0_LINES;
    }
    offset_u = (unsigned int)pin->offset;

    pin->chip = gpiod_chip_open(chip_path);
    if (!pin->chip) {
        fprintf(stderr, "[GPIO] Không mở được %s (GPIO %u): %s\n",
                chip_path, global_gpio, strerror(errno));
        return -1;
    }

    settings = gpiod_line_settings_new();
    line_cfg = gpiod_line_config_new();
    req_cfg  = gpiod_request_config_new();
    if (!settings || !line_cfg || !req_cfg) {
        fprintf(stderr, "[GPIO] Lỗi khởi tạo cấu hình libgpiod v2\n");
        goto cleanup;
    }

    val = (initial_val != 0) ? GPIOD_LINE_VALUE_ACTIVE
                             : GPIOD_LINE_VALUE_INACTIVE;

    if (gpiod_line_settings_set_direction(settings,
                                          GPIOD_LINE_DIRECTION_OUTPUT) < 0) {
        goto cleanup;
    }
    if (gpiod_line_settings_set_output_value(settings, val) < 0) {
        goto cleanup;
    }
    if (gpiod_line_config_add_line_settings(line_cfg, &offset_u, 1U, settings) < 0) {
        goto cleanup;
    }

    gpiod_request_config_set_consumer(req_cfg, consumer);

    pin->req = gpiod_chip_request_lines(pin->chip, req_cfg, line_cfg);
    if (!pin->req) {
        fprintf(stderr,
                "[GPIO] Không request được GPIO %u (%s line %u, consumer=%s): %s\n",
                global_gpio, chip_path, pin->offset, consumer, strerror(errno));
        goto cleanup;
    }

    pin->active = true;
    rc = 0;

cleanup:
    if (req_cfg)  { gpiod_request_config_free(req_cfg); }
    if (line_cfg) { gpiod_line_config_free(line_cfg); }
    if (settings) { gpiod_line_settings_free(settings); }

    if (rc < 0 && pin->chip) {
        gpiod_chip_close(pin->chip);
        pin->chip = NULL;
    }
    return rc;
}

static inline void gpio_pin_set(const gpio_out_pin_t *pin, int32_t val)
{
    if (!pin->active || !pin->req) {
        return;
    }
    (void)gpiod_line_request_set_value(
        pin->req,
        (unsigned int)pin->offset,
        (val != 0) ? GPIOD_LINE_VALUE_ACTIVE : GPIOD_LINE_VALUE_INACTIVE);
}

static void gpio_pin_release(gpio_out_pin_t *pin)
{
    if (!pin) {
        return;
    }
    if (pin->req) {
        gpiod_line_request_release(pin->req);
        pin->req = NULL;
    }
    if (pin->chip) {
        gpiod_chip_close(pin->chip);
        pin->chip = NULL;
    }
    pin->active = false;
}

/* ------------------------------------------------------------------ */
/* Ánh xạ tọa độ logic (x, y) sang (phys_c: 0..319, phys_p: 0..239)   */
/*   phys_c: 0 (đầu cáp 14-pin) -> 319 (đầu 4-pin)                    */
/*   phys_p: 0 (mép trái khi cầm dọc đầu 14-pin ở trên) -> 239 (phải) */
/* ------------------------------------------------------------------ */
static inline void fb_set_pixel_raw(struct ili9341_priv *d,
                                     uint16_t x, uint16_t y,
                                     uint16_t color)
{
    uint16_t phys_c; /* 0..319 (CASET) */
    uint16_t phys_p; /* 0..239 (PASET) */
    uint32_t idx;

    if (x >= d->width || y >= d->height) {
        return;
    }

    switch (d->rotation) {
    case 90U:   /* Ngang 320x240: đầu cáp 14-pin ở TRÁI */
        phys_c = x;
        phys_p = (uint16_t)(HW_PAGE_MAX - 1U - y);
        break;
    case 180U:  /* Dọc 240x320: đầu cáp 14-pin ở DƯỚI */
        phys_c = (uint16_t)(HW_COL_MAX  - 1U - y);
        phys_p = (uint16_t)(HW_PAGE_MAX - 1U - x);
        break;
    case 270U:  /* Ngang 320x240: đầu cáp 14-pin ở PHẢI */
        phys_c = (uint16_t)(HW_COL_MAX  - 1U - x);
        phys_p = y;
        break;
    case 0U:    /* Dọc 240x320: đầu cáp 14-pin ở TRÊN */
    default:
        phys_c = y;
        phys_p = x;
        break;
    }

    idx = ((uint32_t)phys_p * (uint32_t)HW_COL_MAX + (uint32_t)phys_c) * 2U;
    d->fb[idx]      = (uint8_t)(color >> 8U);
    d->fb[idx + 1U] = (uint8_t)(color & 0xFFU);
}

/* ------------------------------------------------------------------ */
/* SPI: gửi nhiều byte, tự động chia chunk 4096 B                     */
/* ------------------------------------------------------------------ */
static int32_t spi_send_buf(int fd, uint32_t speed_hz,
                             const uint8_t *buf, size_t len)
{
    size_t offset = 0U;

    while (offset < len) {
        size_t chunk = len - offset;
        struct spi_ioc_transfer tr;
        int ret;

        if (chunk > SPI_CHUNK_BYTES) {
            chunk = SPI_CHUNK_BYTES;
        }

        memset(&tr, 0, sizeof(tr));
        tr.tx_buf        = (unsigned long)(uintptr_t)(buf + offset);
        tr.rx_buf        = 0UL;
        tr.len           = (uint32_t)chunk;
        tr.speed_hz      = speed_hz;
        tr.bits_per_word = 8U;
        tr.delay_usecs   = (len <= 64U) ? 5U : 0U;

        ret = ioctl(fd, SPI_IOC_MESSAGE(1), &tr);
        if (ret < 0) {
            perror("SPI_IOC_MESSAGE");
            return -1;
        }
        offset += chunk;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Gửi lệnh (DC = 0) hoặc dữ liệu (DC = 1)                           */
/* ------------------------------------------------------------------ */
static int32_t send_cmd(struct ili9341_priv *d, uint8_t cmd)
{
    int32_t ret;
    gpio_pin_set(&d->dc_pin, 0);
    usleep(10U);
    ret = spi_send_buf(d->spi_fd, SPI_CMD_SPEED_HZ, &cmd, 1U);
    usleep(10U);
    return ret;
}

static int32_t send_data(struct ili9341_priv *d,
                          const uint8_t *buf, size_t len)
{
    int32_t  ret;
    uint32_t speed = (len <= 64U) ? SPI_CMD_SPEED_HZ : d->spi_speed_hz;

    gpio_pin_set(&d->dc_pin, 1);
    if (len <= 64U) {
        usleep(10U);
    }
    ret = spi_send_buf(d->spi_fd, speed, buf, len);
    if (len <= 64U) {
        usleep(10U);
    }
    return ret;
}

static int32_t send_data_byte(struct ili9341_priv *d, uint8_t b)
{
    return send_data(d, &b, 1U);
}

/* ------------------------------------------------------------------ */
/* Hardware reset                                                      */
/* ------------------------------------------------------------------ */
static void hw_reset(struct ili9341_priv *d)
{
    gpio_pin_set(&d->rst_pin, 1);
    usleep(10000U);
    gpio_pin_set(&d->rst_pin, 0);
    usleep(50000U);
    gpio_pin_set(&d->rst_pin, 1);
    usleep(150000U);
}

/* ------------------------------------------------------------------ */
/* Đặt cửa sổ phần cứng thực tế: CASET = 0..319, PASET = 0..239       */
/* ------------------------------------------------------------------ */
static int32_t set_native_window(struct ili9341_priv *d)
{
    static const uint8_t caset[4U] = {
        0x00U, 0x00U,
        (uint8_t)((HW_COL_MAX  - 1U) >> 8U),
        (uint8_t)((HW_COL_MAX  - 1U) & 0xFFU)  /* 319 = 0x013F */
    };
    static const uint8_t paset[4U] = {
        0x00U, 0x00U,
        (uint8_t)((HW_PAGE_MAX - 1U) >> 8U),
        (uint8_t)((HW_PAGE_MAX - 1U) & 0xFFU)  /* 239 = 0x00EF */
    };
    int32_t ret;

    ret = send_cmd(d, REG_CASET);
    if (ret < 0) { return ret; }
    ret = send_data(d, caset, sizeof(caset));
    if (ret < 0) { return ret; }

    ret = send_cmd(d, REG_PASET);
    if (ret < 0) { return ret; }
    ret = send_data(d, paset, sizeof(paset));
    if (ret < 0) { return ret; }

    return send_cmd(d, REG_RAMWR);
}

/* ------------------------------------------------------------------ */
/* Init sequence                                                       */
/* ------------------------------------------------------------------ */
static int32_t init_display(struct ili9341_priv *d)
{
    static const uint8_t pwctrA[]   = { 0x39U, 0x2CU, 0x00U, 0x34U, 0x02U };
    static const uint8_t pwctrB[]   = { 0x00U, 0xC1U, 0x30U };
    static const uint8_t dtctrA[]   = { 0x85U, 0x00U, 0x78U };
    static const uint8_t dtctrB[]   = { 0x00U, 0x00U };
    static const uint8_t pwseq[]    = { 0x64U, 0x03U, 0x12U, 0x81U };
    static const uint8_t prctrl[]   = { 0x20U };
    static const uint8_t pwctr1[]   = { 0x23U };
    static const uint8_t pwctr2[]   = { 0x10U };
    static const uint8_t vmctr1[]   = { 0x3EU, 0x28U };
    static const uint8_t vmctr2[]   = { 0x86U };
    static const uint8_t frmctr1[]  = { 0x00U, 0x18U };
    static const uint8_t dfunctr[]  = { 0x08U, 0x82U, 0x27U };
    static const uint8_t three_g[]  = { 0x00U };
    static const uint8_t gammaset[] = { 0x01U };
    static const uint8_t pixfmt[]   = { 0x55U };
    static const uint8_t vscrsadd[] = { 0x00U, 0x00U };
    static const uint8_t gmctrp1[]  = {
        0x0FU,0x31U,0x2BU,0x0CU,0x0EU,0x08U,
        0x4EU,0xF1U,0x37U,0x07U,0x10U,0x03U,
        0x0EU,0x09U,0x00U
    };
    static const uint8_t gmctrn1[]  = {
        0x00U,0x0EU,0x14U,0x03U,0x11U,0x07U,
        0x31U,0xC1U,0x48U,0x08U,0x0FU,0x0CU,
        0x31U,0x36U,0x0FU
    };

    int32_t ret = 0;

    hw_reset(d);

#define CHK(expr) do { ret = (expr); if (ret < 0) { return ret; } } while (0)

    CHK(send_cmd(d, REG_SWRESET));
    usleep(150000U);

    CHK(send_cmd(d, REG_SLPOUT));
    usleep(150000U);

    CHK(send_cmd(d, 0xCBU));
    CHK(send_data(d, pwctrA, sizeof(pwctrA)));

    CHK(send_cmd(d, 0xCFU));
    CHK(send_data(d, pwctrB, sizeof(pwctrB)));

    CHK(send_cmd(d, 0xE8U));
    CHK(send_data(d, dtctrA, sizeof(dtctrA)));

    CHK(send_cmd(d, 0xEAU));
    CHK(send_data(d, dtctrB, sizeof(dtctrB)));

    CHK(send_cmd(d, 0xEDU));
    CHK(send_data(d, pwseq, sizeof(pwseq)));

    CHK(send_cmd(d, 0xF7U));
    CHK(send_data(d, prctrl, sizeof(prctrl)));

    CHK(send_cmd(d, REG_PWCTR1));
    CHK(send_data(d, pwctr1, sizeof(pwctr1)));

    CHK(send_cmd(d, REG_PWCTR2));
    CHK(send_data(d, pwctr2, sizeof(pwctr2)));

    CHK(send_cmd(d, REG_VMCTR1));
    CHK(send_data(d, vmctr1, sizeof(vmctr1)));

    CHK(send_cmd(d, REG_VMCTR2));
    CHK(send_data(d, vmctr2, sizeof(vmctr2)));

    CHK(send_cmd(d, REG_MADCTL));
    CHK(send_data_byte(d, MADCTL_NATIVE));

    CHK(send_cmd(d, REG_PIXFMT));
    CHK(send_data(d, pixfmt, sizeof(pixfmt)));

    CHK(send_cmd(d, REG_FRMCTR1));
    CHK(send_data(d, frmctr1, sizeof(frmctr1)));

    CHK(send_cmd(d, REG_DFUNCTR));
    CHK(send_data(d, dfunctr, sizeof(dfunctr)));

    CHK(send_cmd(d, 0xF2U));
    CHK(send_data(d, three_g, sizeof(three_g)));

    CHK(send_cmd(d, REG_GAMMASET));
    CHK(send_data(d, gammaset, sizeof(gammaset)));

    CHK(send_cmd(d, REG_GMCTRP1));
    CHK(send_data(d, gmctrp1, sizeof(gmctrp1)));

    CHK(send_cmd(d, REG_GMCTRN1));
    CHK(send_data(d, gmctrn1, sizeof(gmctrn1)));

    CHK(send_cmd(d, REG_VSCRSADD));
    CHK(send_data(d, vscrsadd, sizeof(vscrsadd)));

    CHK(send_cmd(d, REG_INVOFF));
    CHK(send_cmd(d, REG_NORON));
    usleep(10000U);

    /* Xóa toàn bộ 320x240 GRAM vật lý về đen */
    CHK(set_native_window(d));
    CHK(send_data(d, d->fb, ILI9341_FB_BYTES));

    CHK(send_cmd(d, REG_DISPON));
    usleep(50000U);

#undef CHK
    return 0;
}

/* ================================================================== */
/* PUBLIC API                                                          */
/* ================================================================== */

ili9341_t *ili9341_init(const ili9341_config_t *cfg)
{
    struct ili9341_priv *d = &g_dev;
    uint8_t  spi_mode = SPI_MODE_0;
    uint8_t  spi_bpw  = 8U;
    uint32_t speed_hz;
    int      ret;

    if (!cfg || !cfg->spi_dev) {
        return NULL;
    }

    memset(d, 0, sizeof(*d));
    d->spi_fd = -1;

    d->spi_fd = open(cfg->spi_dev, O_RDWR);
    if (d->spi_fd < 0) {
        fprintf(stderr, "[ILI9341] Không mở được %s: %s\n",
                cfg->spi_dev, strerror(errno));
        return NULL;
    }

    speed_hz = cfg->spi_speed_hz;
    ret  = ioctl(d->spi_fd, SPI_IOC_WR_MODE,          &spi_mode);
    ret |= ioctl(d->spi_fd, SPI_IOC_WR_BITS_PER_WORD, &spi_bpw);
    ret |= ioctl(d->spi_fd, SPI_IOC_WR_MAX_SPEED_HZ,  &speed_hz);
    if (ret < 0) {
        fprintf(stderr, "[ILI9341] SPI ioctl lỗi: %s\n", strerror(errno));
        close(d->spi_fd);
        d->spi_fd = -1;
        return NULL;
    }
    d->spi_speed_hz = cfg->spi_speed_hz;

    if (gpio_pin_request_output(&d->dc_pin, cfg->dc_gpio, "ili9341_dc", 0) < 0) {
        ili9341_deinit((ili9341_t *)d);
        return NULL;
    }

    if (gpio_pin_request_output(&d->rst_pin, cfg->rst_gpio, "ili9341_rst", 1) < 0) {
        ili9341_deinit((ili9341_t *)d);
        return NULL;
    }

    if (cfg->has_led) {
        if (gpio_pin_request_output(&d->led_pin, cfg->led_gpio, "ili9341_led", 1) < 0) {
            fprintf(stderr, "[ILI9341] Cảnh báo: không request được GPIO LED %u\n",
                    cfg->led_gpio);
        }
    }

    d->rotation = cfg->rotation;
    switch (d->rotation) {
    case 90U:
    case 270U:
        d->width  = HW_COL_MAX;   /* 320 */
        d->height = HW_PAGE_MAX;  /* 240 */
        break;
    case 0U:
    case 180U:
    default:
        d->rotation = (d->rotation == 180U) ? 180U : 0U;
        d->width    = HW_PAGE_MAX; /* 240 */
        d->height   = HW_COL_MAX;  /* 320 */
        break;
    }

    memset(d->fb, 0x00, sizeof(d->fb));

    if (init_display(d) < 0) {
        fprintf(stderr, "[ILI9341] Lỗi khởi tạo màn hình qua SPI\n");
        ili9341_deinit((ili9341_t *)d);
        return NULL;
    }

    printf("[ILI9341] OK: %s | Logical %ux%u (rot=%u deg -> HW CASET 0..319 x PASET 0..239, RGB) | DC=GPIO%u RST=GPIO%u\n",
           cfg->spi_dev, d->width, d->height, d->rotation,
           cfg->dc_gpio, cfg->rst_gpio);

    return (ili9341_t *)d;
}

void ili9341_deinit(ili9341_t *dev)
{
    struct ili9341_priv *d = (struct ili9341_priv *)dev;
    if (!d) {
        return;
    }

    if (d->led_pin.active) {
        gpio_pin_set(&d->led_pin, 0);
    }
    gpio_pin_release(&d->led_pin);
    gpio_pin_release(&d->dc_pin);
    if (d->rst_pin.active) {
        gpio_pin_set(&d->rst_pin, 1);
    }
    gpio_pin_release(&d->rst_pin);

    if (d->spi_fd >= 0) {
        close(d->spi_fd);
        d->spi_fd = -1;
    }
}

uint16_t ili9341_width(const ili9341_t *dev)
{
    const struct ili9341_priv *d = (const struct ili9341_priv *)dev;
    return d ? d->width : 0U;
}

uint16_t ili9341_height(const ili9341_t *dev)
{
    const struct ili9341_priv *d = (const struct ili9341_priv *)dev;
    return d ? d->height : 0U;
}

int32_t ili9341_push_fb(ili9341_t *dev)
{
    struct ili9341_priv *d = (struct ili9341_priv *)dev;
    int32_t ret;

    ret = send_cmd(d, REG_MADCTL);
    if (ret < 0) { return ret; }
    ret = send_data_byte(d, MADCTL_NATIVE);
    if (ret < 0) { return ret; }

    ret = send_cmd(d, REG_PIXFMT);
    if (ret < 0) { return ret; }
    ret = send_data_byte(d, 0x55U);
    if (ret < 0) { return ret; }

    ret = set_native_window(d);
    if (ret < 0) {
        return ret;
    }

    return send_data(d, d->fb, ILI9341_FB_BYTES);
}

void ili9341_fill_screen(ili9341_t *dev, uint16_t color)
{
    struct ili9341_priv *d = (struct ili9341_priv *)dev;
    uint8_t  hi = (uint8_t)(color >> 8U);
    uint8_t  lo = (uint8_t)(color & 0xFFU);
    uint32_t total_px = (uint32_t)HW_COL_MAX * (uint32_t)HW_PAGE_MAX;
    uint32_t i;

    for (i = 0U; i < total_px; i++) {
        d->fb[i * 2U]      = hi;
        d->fb[i * 2U + 1U] = lo;
    }
    (void)ili9341_push_fb(dev);
}

void ili9341_draw_pixel(ili9341_t *dev,
                         uint16_t x, uint16_t y, uint16_t color)
{
    fb_set_pixel_raw((struct ili9341_priv *)dev, x, y, color);
}

void ili9341_fill_rect(ili9341_t *dev,
                        uint16_t x, uint16_t y,
                        uint16_t w, uint16_t h,
                        uint16_t color)
{
    struct ili9341_priv *d = (struct ili9341_priv *)dev;
    uint16_t row, col;

    for (row = y; row < (uint16_t)(y + h); row++) {
        if (row >= d->height) {
            break;
        }
        for (col = x; col < (uint16_t)(x + w); col++) {
            if (col >= d->width) {
                break;
            }
            fb_set_pixel_raw(d, col, row, color);
        }
    }
}

void ili9341_draw_char(ili9341_t *dev,
                        uint16_t x, uint16_t y,
                        char c, uint16_t fg, uint16_t bg)
{
    struct ili9341_priv *d = (struct ili9341_priv *)dev;
    uint8_t  col_idx, row_idx;
    uint8_t  col_data;
    uint16_t px, py;

    if ((uint8_t)c < 0x20U || (uint8_t)c > 0x7EU) {
        c = '?';
    }

    for (col_idx = 0U; col_idx < FONT_W; col_idx++) {
        col_data = g_font5x7[(uint8_t)c - 0x20U][col_idx];
        px = (uint16_t)(x + col_idx);
        for (row_idx = 0U; row_idx < FONT_H; row_idx++) {
            py = (uint16_t)(y + row_idx);
            uint16_t pixel_color = (((col_data >> row_idx) & 0x01U) != 0U) ? fg : bg;
            fb_set_pixel_raw(d, px, py, pixel_color);
        }
    }
    for (row_idx = 0U; row_idx < FONT_H; row_idx++) {
        fb_set_pixel_raw(d, (uint16_t)(x + FONT_W), (uint16_t)(y + row_idx), bg);
    }
}

void ili9341_draw_string(ili9341_t *dev,
                          uint16_t x, uint16_t y,
                          const char *str,
                          uint16_t fg, uint16_t bg)
{
    struct ili9341_priv *d = (struct ili9341_priv *)dev;
    uint16_t cx = x;
    uint16_t cy = y;
    size_t   i  = 0U;

    while (str[i] != '\0') {
        char ch = str[i];
        if (ch == '\n') {
            cx = x;
            cy = (uint16_t)(cy + FONT_H + 2U);
        } else {
            if ((uint16_t)(cx + CHAR_W) > d->width) {
                cx = x;
                cy = (uint16_t)(cy + FONT_H + 2U);
            }
            ili9341_draw_char(dev, cx, cy, ch, fg, bg);
            cx = (uint16_t)(cx + CHAR_W);
        }
        i++;
    }
}
