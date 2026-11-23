/*
 * ili9341_dma.h — ILI9341/ILI9342 SPI DMA Display Driver cho LVGL v9
 *
 * Target  : Orange Pi Zero 3W (Allwinner A733 / sun60iw2)
 * Bus     : /dev/spidev3.0 (sunxi-spi-v1.3 DMA channel) + libgpiod v2
 * Panel   : Landscape 320x240 (rot=90°, 14-pin ribbon ở bên TRÁI)
 *           CASET (0x2A) = 0..319, PASET (0x2B) = 0..239, MADCTL = 0x00 (RGB)
 */
#ifndef ILI9341_DMA_H
#define ILI9341_DMA_H

#include <stdint.h>
#include <stdbool.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ILI9341_HOR_RES    320U
#define ILI9341_VER_RES    240U
#define ILI9341_FB_PIXELS  (ILI9341_HOR_RES * ILI9341_VER_RES)
#define ILI9341_FB_BYTES   (ILI9341_FB_PIXELS * 2U)

typedef struct {
    const char *spi_dev;      /* Mặc định: "/dev/spidev3.0" */
    uint32_t    dc_gpio;      /* Mặc định: 139 (Pin 15 / PE11) */
    uint32_t    rst_gpio;     /* Mặc định: 96  (Pin 22 / PD0) */
    uint32_t    led_gpio;     /* Tùy chọn nếu has_led = true */
    bool        has_led;
    uint32_t    spi_speed_hz; /* Tốc độ đẩy pixel DMA (mặc định: 24000000 Hz) */
} ili9341_dma_config_t;

typedef struct {
    uint64_t total_flushes;   /* Số lần flush vùng bẩn (dirty rect) */
    uint64_t total_bytes;     /* Tổng byte pixel đã đẩy qua DMA */
    uint64_t total_ioctls;    /* Tổng số lệnh ioctl(SPI_IOC_MESSAGE) */
    uint64_t total_flush_us;  /* Tổng thời gian đẩy DMA (microseconds) */
    uint32_t spidev_bufsiz;   /* Giới hạn chunk mỗi ioctl của kernel */
} ili9341_dma_stats_t;

/**
 * ili9341_dma_init() - Mở SPI, request GPIO DC/RST (libgpiod v2), đọc
 *                      /sys/module/spidev/parameters/bufsiz, reset & init màn.
 */
int32_t  ili9341_dma_init(const ili9341_dma_config_t *cfg);

/**
 * ili9341_dma_deinit() - Giải phóng SPI và GPIO, giữ chân RST ở mức HIGH.
 */
void     ili9341_dma_deinit(void);

/**
 * ili9341_dma_flush_rect() - Đẩy trực tiếp vùng chữ nhật (x1..x2, y1..y2)
 *                            với pixel RGB565 little-endian ra SPI DMA.
 */
int32_t  ili9341_dma_flush_rect(uint16_t x1, uint16_t y1,
                                uint16_t x2, uint16_t y2,
                                const uint16_t *rgb565_le);

/**
 * ili9341_dma_lvgl_flush_cb() - Callback đăng ký vào lv_display_set_flush_cb().
 */
void     ili9341_dma_lvgl_flush_cb(lv_display_t *disp,
                                   const lv_area_t *area,
                                   uint8_t *px_map);

void     ili9341_dma_get_stats(ili9341_dma_stats_t *out);
void     ili9341_dma_reset_stats(void);
uint32_t ili9341_dma_get_bufsiz(void);

#ifdef __cplusplus
}
#endif

#endif /* ILI9341_DMA_H */
