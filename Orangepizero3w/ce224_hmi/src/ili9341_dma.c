/*
 * ili9341_dma.c — ILI9341/ILI9342 High-Speed SPI DMA Display Driver (LVGL v9)
 *
 * Target  : Orange Pi Zero 3W (Allwinner A733 / sun60iw2)
 * Bus     : /dev/spidev3.0 (sunxi-spi-v1.3 hardware DMA) + libgpiod v2
 *
 * Tối ưu DMA & Không cấp phát động:
 *   - Đọc giới hạn /sys/module/spidev/parameters/bufsiz lúc khởi động (mặc định
 *     4096 B; sau khi cấu hình spidev.bufsiz=163840, cả 153,600 B khung hình
 *     hoặc mọi Dirty Rectangle đều được đẩy trong ĐÚNG 1 LỆNH ioctl DMA).
 *   - Tách tốc độ SPI: 2 MHz + setup time 10 µs cho lệnh thanh ghi (chống trượt
 *     thanh ghi trên dây DuPont), và 24 MHz DMA cho luồng pixel.
 *   - Phép xoay Landscape 320x240 (14-pin ribbon ở TRÁI):
 *       CASET = [x1 .. x2], PASET = [239 - y2 .. 239 - y1]
 *       Các hàng pixel được đảo thứ tự dọc + bswap16 vào bộ đệm DMA tĩnh
 *       g_dma_tx_buf[153,600 B].
 */

#include "ili9341_dma.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <sys/ioctl.h>
#include <linux/spi/spidev.h>
#include <gpiod.h>

/* Register Map */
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

#define MADCTL_NATIVE          0x00U  /* RGB order, CASET 0..319, PASET 0..239 */
#define SPI_CMD_SPEED_HZ       2000000U
#define SPIDEV_DEFAULT_BUFSIZ  4096U
#define DMA_SAFE_CHUNK_BYTES   4096U
#define SUN60I_GPIOCHIP0_LINES 352U

typedef struct {
    struct gpiod_chip         *chip;
    struct gpiod_line_request *req;
    uint32_t                   offset;
    bool                       active;
} dma_gpio_pin_t;

typedef struct {
    int                 spi_fd;
    uint32_t            spi_speed_hz;
    uint32_t            spidev_bufsiz;
    dma_gpio_pin_t      dc_pin;
    dma_gpio_pin_t      rst_pin;
    dma_gpio_pin_t      led_pin;
    ili9341_dma_stats_t stats;
    bool                initialized;
} ili9341_dma_ctx_t;

static ili9341_dma_ctx_t g_dma = {
    .spi_fd        = -1,
    .spidev_bufsiz = SPIDEV_DEFAULT_BUFSIZ,
};

/* Bộ đệm DMA tĩnh 153,600 bytes (trong BSS, không malloc) */
static uint8_t g_dma_tx_buf[ILI9341_FB_BYTES];

static uint64_t monotonic_us(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000000ULL) + ((uint64_t)ts.tv_nsec / 1000ULL);
}

static uint32_t read_kernel_spidev_bufsiz(void)
{
    char    buf[32];
    int     fd = open("/sys/module/spidev/parameters/bufsiz", O_RDONLY);
    ssize_t n;
    unsigned long val;

    if (fd < 0) {
        return SPIDEV_DEFAULT_BUFSIZ;
    }
    n = read(fd, buf, sizeof(buf) - 1U);
    close(fd);
    if (n <= 0) {
        return SPIDEV_DEFAULT_BUFSIZ;
    }
    buf[n] = '\0';
    val = strtoul(buf, NULL, 10);
    if (val < 4096UL) {
        return 4096U;
    }
    if (val > 262144UL) {
        return 262144U;
    }
    return (uint32_t)val;
}

static int32_t gpio_req_out(dma_gpio_pin_t *pin, uint32_t global_gpio,
                            const char *consumer, int32_t init_val)
{
    const char                  *chip_path;
    struct gpiod_line_settings  *settings = NULL;
    struct gpiod_line_config    *line_cfg = NULL;
    struct gpiod_request_config *req_cfg  = NULL;
    enum gpiod_line_value        val;
    unsigned int                 off_u;
    int32_t                      rc = -1;

    memset(pin, 0, sizeof(*pin));
    if (global_gpio < SUN60I_GPIOCHIP0_LINES) {
        chip_path   = "/dev/gpiochip0";
        pin->offset = global_gpio;
    } else {
        chip_path   = "/dev/gpiochip1";
        pin->offset = global_gpio - SUN60I_GPIOCHIP0_LINES;
    }
    off_u = (unsigned int)pin->offset;

    pin->chip = gpiod_chip_open(chip_path);
    if (!pin->chip) {
        fprintf(stderr, "[LCD-DMA] Không mở được %s (GPIO %u): %s\n",
                chip_path, global_gpio, strerror(errno));
        return -1;
    }

    settings = gpiod_line_settings_new();
    line_cfg = gpiod_line_config_new();
    req_cfg  = gpiod_request_config_new();
    if (!settings || !line_cfg || !req_cfg) {
        goto cleanup;
    }

    val = (init_val != 0) ? GPIOD_LINE_VALUE_ACTIVE : GPIOD_LINE_VALUE_INACTIVE;
    if (gpiod_line_settings_set_direction(settings, GPIOD_LINE_DIRECTION_OUTPUT) < 0 ||
        gpiod_line_settings_set_output_value(settings, val) < 0 ||
        gpiod_line_config_add_line_settings(line_cfg, &off_u, 1U, settings) < 0) {
        goto cleanup;
    }

    gpiod_request_config_set_consumer(req_cfg, consumer);
    pin->req = gpiod_chip_request_lines(pin->chip, req_cfg, line_cfg);
    if (!pin->req) {
        fprintf(stderr, "[LCD-DMA] Không request được GPIO %u (%s): %s\n",
                global_gpio, consumer, strerror(errno));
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

static inline void gpio_set(const dma_gpio_pin_t *pin, int32_t val)
{
    if (!pin->active || !pin->req) {
        return;
    }
    (void)gpiod_line_request_set_value(
        pin->req,
        (unsigned int)pin->offset,
        (val != 0) ? GPIOD_LINE_VALUE_ACTIVE : GPIOD_LINE_VALUE_INACTIVE);
}

static void gpio_release(dma_gpio_pin_t *pin)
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

static int32_t spi_send_buf(uint32_t speed_hz, const uint8_t *buf, size_t len,
                            bool count_stats)
{
    size_t offset = 0U;
    size_t max_chunk = DMA_SAFE_CHUNK_BYTES;
    if ((size_t)g_dma.spidev_bufsiz < max_chunk) {
        max_chunk = (size_t)g_dma.spidev_bufsiz;
    }

    while (offset < len) {
        size_t chunk = len - offset;
        struct spi_ioc_transfer tr;
        int ret;

        if (chunk > max_chunk) {
            chunk = max_chunk;
        }

        memset(&tr, 0, sizeof(tr));
        tr.tx_buf        = (unsigned long)(uintptr_t)(buf + offset);
        tr.rx_buf        = 0UL;
        tr.len           = (uint32_t)chunk;
        tr.speed_hz      = speed_hz;
        tr.bits_per_word = 8U;
        tr.delay_usecs   = (len <= 64U) ? 10U : 0U;

        ret = ioctl(g_dma.spi_fd, SPI_IOC_MESSAGE(1), &tr);
        if (ret < 0) {
            perror("[LCD-DMA] SPI_IOC_MESSAGE");
            return -1;
        }
        if (count_stats) {
            g_dma.stats.total_ioctls++;
        }
        offset += chunk;
    }
    return 0;
}

static int32_t send_cmd(uint8_t cmd)
{
    int32_t ret;
    gpio_set(&g_dma.dc_pin, 0);
    usleep(15U);
    ret = spi_send_buf(SPI_CMD_SPEED_HZ, &cmd, 1U, false);
    usleep(15U);
    return ret;
}

static int32_t send_reg_data(const uint8_t *buf, size_t len)
{
    int32_t ret;
    gpio_set(&g_dma.dc_pin, 1);
    usleep(15U);
    ret = spi_send_buf(SPI_CMD_SPEED_HZ, buf, len, false);
    usleep(15U);
    return ret;
}

static int32_t set_window_raw(uint16_t c0, uint16_t p0, uint16_t c1, uint16_t p1)
{
    uint8_t caset[4U] = {
        (uint8_t)(c0 >> 8U), (uint8_t)(c0 & 0xFFU),
        (uint8_t)(c1 >> 8U), (uint8_t)(c1 & 0xFFU)
    };
    uint8_t paset[4U] = {
        (uint8_t)(p0 >> 8U), (uint8_t)(p0 & 0xFFU),
        (uint8_t)(p1 >> 8U), (uint8_t)(p1 & 0xFFU)
    };
    int32_t ret;

    ret = send_cmd(REG_CASET);
    if (ret < 0) { return ret; }
    ret = send_reg_data(caset, sizeof(caset));
    if (ret < 0) { return ret; }

    ret = send_cmd(REG_PASET);
    if (ret < 0) { return ret; }
    ret = send_reg_data(paset, sizeof(paset));
    if (ret < 0) { return ret; }

    return send_cmd(REG_RAMWR);
}

static void hw_reset(void)
{
    gpio_set(&g_dma.rst_pin, 1);
    usleep(10000U);
    gpio_set(&g_dma.rst_pin, 0);
    usleep(50000U);
    gpio_set(&g_dma.rst_pin, 1);
    usleep(150000U);
}

static int32_t init_panel_hw(void)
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
    static const uint8_t madctl[]   = { MADCTL_NATIVE };
    static const uint8_t pixfmt[]   = { 0x55U };
    static const uint8_t frmctr1[]  = { 0x00U, 0x18U };
    static const uint8_t dfunctr[]  = { 0x08U, 0x82U, 0x27U };
    static const uint8_t three_g[]  = { 0x00U };
    static const uint8_t gammaset[] = { 0x01U };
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

    int32_t ret;
    hw_reset();

#define CHK(expr) do { ret = (expr); if (ret < 0) { return ret; } } while (0)

    CHK(send_cmd(REG_SWRESET));
    usleep(150000U);
    CHK(send_cmd(REG_SLPOUT));
    usleep(150000U);

    CHK(send_cmd(0xCBU)); CHK(send_reg_data(pwctrA, sizeof(pwctrA)));
    CHK(send_cmd(0xCFU)); CHK(send_reg_data(pwctrB, sizeof(pwctrB)));
    CHK(send_cmd(0xE8U)); CHK(send_reg_data(dtctrA, sizeof(dtctrA)));
    CHK(send_cmd(0xEAU)); CHK(send_reg_data(dtctrB, sizeof(dtctrB)));
    CHK(send_cmd(0xEDU)); CHK(send_reg_data(pwseq,  sizeof(pwseq)));
    CHK(send_cmd(0xF7U)); CHK(send_reg_data(prctrl, sizeof(prctrl)));

    CHK(send_cmd(REG_PWCTR1)); CHK(send_reg_data(pwctr1, sizeof(pwctr1)));
    CHK(send_cmd(REG_PWCTR2)); CHK(send_reg_data(pwctr2, sizeof(pwctr2)));
    CHK(send_cmd(REG_VMCTR1)); CHK(send_reg_data(vmctr1, sizeof(vmctr1)));
    CHK(send_cmd(REG_VMCTR2)); CHK(send_reg_data(vmctr2, sizeof(vmctr2)));

    CHK(send_cmd(REG_MADCTL));  CHK(send_reg_data(madctl,  sizeof(madctl)));
    CHK(send_cmd(REG_PIXFMT));  CHK(send_reg_data(pixfmt,  sizeof(pixfmt)));
    CHK(send_cmd(REG_FRMCTR1)); CHK(send_reg_data(frmctr1, sizeof(frmctr1)));
    CHK(send_cmd(REG_DFUNCTR)); CHK(send_reg_data(dfunctr, sizeof(dfunctr)));
    CHK(send_cmd(0xF2U));       CHK(send_reg_data(three_g, sizeof(three_g)));
    CHK(send_cmd(REG_GAMMASET)); CHK(send_reg_data(gammaset, sizeof(gammaset)));
    CHK(send_cmd(REG_GMCTRP1)); CHK(send_reg_data(gmctrp1, sizeof(gmctrp1)));
    CHK(send_cmd(REG_GMCTRN1)); CHK(send_reg_data(gmctrn1, sizeof(gmctrn1)));
    CHK(send_cmd(REG_VSCRSADD)); CHK(send_reg_data(vscrsadd, sizeof(vscrsadd)));

    CHK(send_cmd(REG_INVOFF));
    CHK(send_cmd(REG_NORON));
    usleep(10000U);
    CHK(send_cmd(REG_DISPON));
    usleep(20000U);

    /* Xóa đen 100% GRAM vật lý (CASET 0..319 x PASET 0..239) */
    memset(g_dma_tx_buf, 0x00, sizeof(g_dma_tx_buf));
    CHK(set_window_raw(0U, 0U, (uint16_t)(ILI9341_HOR_RES - 1U),
                       (uint16_t)(ILI9341_VER_RES - 1U)));
    gpio_set(&g_dma.dc_pin, 1);
    usleep(15U);
    CHK(spi_send_buf(g_dma.spi_speed_hz, g_dma_tx_buf, sizeof(g_dma_tx_buf), false));
    usleep(15U);

    CHK(send_cmd(REG_DISPON));
    usleep(50000U);

#undef CHK
    return 0;
}

int32_t ili9341_dma_init(const ili9341_dma_config_t *cfg)
{
    uint8_t     spi_mode = SPI_MODE_0;
    uint8_t     spi_bpw  = 8U;
    uint32_t    speed_hz;
    const char *spi_path = "/dev/spidev3.0";
    int         ret;

    if (!cfg) {
        return -1;
    }

    memset(&g_dma, 0, sizeof(g_dma));
    g_dma.spi_fd        = -1;
    g_dma.spidev_bufsiz = read_kernel_spidev_bufsiz();
    g_dma.stats.spidev_bufsiz = g_dma.spidev_bufsiz;

    if (cfg->spi_dev && cfg->spi_dev[0] != '\0') {
        spi_path = cfg->spi_dev;
    }
    g_dma.spi_speed_hz = (cfg->spi_speed_hz > 0U) ? cfg->spi_speed_hz : 16000000U;

    g_dma.spi_fd = open(spi_path, O_RDWR);
    if (g_dma.spi_fd < 0) {
        fprintf(stderr, "[LCD-DMA] Không mở được %s: %s\n",
                spi_path, strerror(errno));
        return -1;
    }

    speed_hz = g_dma.spi_speed_hz;
    ret  = ioctl(g_dma.spi_fd, SPI_IOC_WR_MODE,          &spi_mode);
    ret |= ioctl(g_dma.spi_fd, SPI_IOC_WR_BITS_PER_WORD, &spi_bpw);
    ret |= ioctl(g_dma.spi_fd, SPI_IOC_WR_MAX_SPEED_HZ,  &speed_hz);
    if (ret < 0) {
        fprintf(stderr, "[LCD-DMA] SPI ioctl lỗi: %s\n", strerror(errno));
        ili9341_dma_deinit();
        return -1;
    }

    if (gpio_req_out(&g_dma.dc_pin, cfg->dc_gpio, "ce224_lcd_dc", 0) < 0 ||
        gpio_req_out(&g_dma.rst_pin, cfg->rst_gpio, "ce224_lcd_rst", 1) < 0) {
        ili9341_dma_deinit();
        return -1;
    }

    if (cfg->has_led) {
        if (gpio_req_out(&g_dma.led_pin, cfg->led_gpio, "ce224_lcd_led", 1) < 0) {
            fprintf(stderr, "[LCD-DMA] Cảnh báo: không mở được LED GPIO %u\n",
                    cfg->led_gpio);
        }
    }

    if (init_panel_hw() < 0) {
        fprintf(stderr, "[LCD-DMA] Lỗi khởi tạo ILI9341 qua SPI\n");
        ili9341_dma_deinit();
        return -1;
    }

    g_dma.initialized = true;
    printf("[LCD-DMA] OK: %s @ %u Hz (cmd %u Hz) | spidev.bufsiz=%u B | 320x240 RGB565\n",
           spi_path, g_dma.spi_speed_hz, SPI_CMD_SPEED_HZ, g_dma.spidev_bufsiz);
    return 0;
}

void ili9341_dma_deinit(void)
{
    if (g_dma.led_pin.active) {
        gpio_set(&g_dma.led_pin, 0);
    }
    gpio_release(&g_dma.led_pin);
    gpio_release(&g_dma.dc_pin);
    if (g_dma.rst_pin.active) {
        gpio_set(&g_dma.rst_pin, 1);
    }
    gpio_release(&g_dma.rst_pin);

    if (g_dma.spi_fd >= 0) {
        close(g_dma.spi_fd);
        g_dma.spi_fd = -1;
    }
    g_dma.initialized = false;
}

int32_t ili9341_dma_flush_rect(uint16_t x1, uint16_t y1,
                               uint16_t x2, uint16_t y2,
                               const uint16_t *rgb565_le)
{
    uint16_t  w;
    uint16_t  h;
    uint16_t  phys_p0;
    uint16_t  phys_p1;
    uint16_t  r;
    uint16_t  c;
    size_t    total_bytes;
    uint16_t *dst_u16;
    uint64_t  t0;
    int32_t   ret;

    if (!g_dma.initialized || !rgb565_le) {
        return -1;
    }
    if (x2 >= ILI9341_HOR_RES) { x2 = (uint16_t)(ILI9341_HOR_RES - 1U); }
    if (y2 >= ILI9341_VER_RES) { y2 = (uint16_t)(ILI9341_VER_RES - 1U); }
    if (x1 > x2 || y1 > y2) {
        return 0;
    }

    w = (uint16_t)(x2 - x1 + 1U);
    h = (uint16_t)(y2 - y1 + 1U);
    total_bytes = (size_t)w * (size_t)h * 2U;

    /*
     * Ánh xạ Landscape 320x240 (rot=90°, 14-pin ribbon ở TRÁI):
     *   phys_c = x  (0..319)
     *   phys_p = 239 - y (0..239)
     * => PASET = [239 - y2 .. 239 - y1], các hàng trong DMA buffer xếp từ y2 về y1
     *    kèm __builtin_bswap16 để đúng Big-Endian trên dây SPI.
     */
    phys_p0 = (uint16_t)((ILI9341_VER_RES - 1U) - y2);
    phys_p1 = (uint16_t)((ILI9341_VER_RES - 1U) - y1);

    dst_u16 = (uint16_t *)(void *)g_dma_tx_buf;
    for (r = 0U; r < h; r++) {
        const uint16_t *src_row = rgb565_le + ((size_t)(h - 1U - r) * (size_t)w);
        uint16_t       *dst_row = dst_u16 + ((size_t)r * (size_t)w);
        for (c = 0U; c < w; c++) {
            dst_row[c] = __builtin_bswap16(src_row[c]);
        }
    }

    t0 = monotonic_us();

    ret = set_window_raw(x1, phys_p0, x2, phys_p1);
    if (ret < 0) {
        return ret;
    }

    gpio_set(&g_dma.dc_pin, 1);
    usleep(15U);
    ret = spi_send_buf(g_dma.spi_speed_hz, g_dma_tx_buf, total_bytes, true);
    usleep(15U);
    if (ret == 0) {
        g_dma.stats.total_flushes++;
        g_dma.stats.total_bytes += (uint64_t)total_bytes;
        g_dma.stats.total_flush_us += (monotonic_us() - t0);
    }
    return ret;
}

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
    lv_display_flush_ready(disp);
}

void ili9341_dma_get_stats(ili9341_dma_stats_t *out)
{
    if (out) {
        *out = g_dma.stats;
    }
}

void ili9341_dma_reset_stats(void)
{
    uint32_t bufsiz = g_dma.spidev_bufsiz;
    memset(&g_dma.stats, 0, sizeof(g_dma.stats));
    g_dma.stats.spidev_bufsiz = bufsiz;
}

uint32_t ili9341_dma_get_bufsiz(void)
{
    return g_dma.spidev_bufsiz;
}
