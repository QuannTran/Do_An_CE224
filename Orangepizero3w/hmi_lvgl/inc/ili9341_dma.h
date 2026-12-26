/*
 * ============================================================================
 * FILE: ili9341_dma.h
 * VAI TRÒ: Giao diện công khai (Public Header) của Driver điều khiển màn hình
 *          LCD TFT 2.4 inch dùng chip ILI9341 / ILI9342 (320x240 RGB565) trên
 *          Linux userspace, kết nối trực tiếp với thư viện đồ họa LVGL v9.
 *
 * KIẾN TRÚC LUỒNG:
 *   - Chạy đồng bộ trên Luồng chính (Main Thread - LVGL).
 *   - Khi LVGL kết xuất xong một vùng hình chữ nhật thay đổi (dirty area),
 *     LVGL tự động gọi hàm callback ili9341_dma_lvgl_flush_cb().
 *   - Driver đảo hàng tọa độ Landscape, đảo byte Big-Endian, thiết lập cửa sổ
 *     GRAM (CASET/PASET/RAMWR) và đẩy pixel qua SPI theo từng gói chunk an toàn.
 *
 * PHẦN CỨNG & BUS TƯƠNG TÁC:
 *   - Bo mạch : Orange Pi Zero 3W (SoC Allwinner A733 / kiến trúc sun60iw2).
 *   - Bus SPI : /dev/spidev3.0 (bộ điều khiển sunxi-spi-v1.3) cho MOSI/SCK/CS.
 *   - Chân điều khiển phụ (qua libgpiod v2):
 *       DC  (Data/Command) : GPIO 139 (Pin 15 / PE11) — 0=Lệnh, 1=Dữ liệu.
 *       RST (Reset cứng)   : GPIO 96  (Pin 22 / PD0)  — tích cực mức thấp.
 *       LED (Đèn nền)      : Tùy chọn nếu has_led = true.
 *   - Hướng màn hình: Ngang (Landscape) 320x240 (xoay 90 độ, cáp ribbon 14 chân
 *     nằm bên TRÁI). Cấu hình gốc CASET (0x2A)=0..319, PASET (0x2B)=0..239,
 *     MADCTL=0x00 (thứ tự màu RGB).
 *
 * GHI CHÚ BẢN CHẤT LINUX KERNEL (drivers/spi/spidev.c):
 *   - Lệnh ioctl(SPI_IOC_MESSAGE) sẽ thực hiện copy_from_user() chép bộ đệm từ
 *     userspace vào kernel bounce buffer trước khi giao cho bộ DMA phần cứng
 *     của sunxi-spi truyền ra dây đồng. Đây là cơ chế Kernel-Buffered / Chunked
 *     SPI Transfer (gom syscall theo khối), KHÔNG phải Zero-Copy trực tiếp.
 * ============================================================================
 */

/* Include Guard: tránh nạp lặp file header khi biên dịch nhiều file .c */
#ifndef ILI9341_DMA_H
#define ILI9341_DMA_H

#include <stdint.h>   /* Kiểu nguyên cố định: uint16_t, uint32_t, uint64_t, int32_t */
#include <stdbool.h>  /* Kiểu logic bool */
#include "lvgl.h"     /* Kiểu lv_display_t, lv_area_t cho callback flush của LVGL v9 */

/* Bảo vệ liên kết C nếu có mã nguồn C++ sử dụng header này */
#ifdef __cplusplus
extern "C" {
#endif

/*
 * ----------------------------------------------------------------------------
 * HẰNG SỐ ĐỘ PHÂN GIẢI & KÍCH THƯỚC KHUNG HÌNH (FRAMEBUFFER)
 * Màn hình 320x240 dùng định dạng màu RGB565 (5 bit Đỏ, 6 bit Lục, 5 bit Lam):
 * mỗi điểm ảnh chiếm đúng 2 byte -> toàn màn hình = 76,800 pixel = 153,600 B.
 * ----------------------------------------------------------------------------
 */
#define ILI9341_HOR_RES    320U                                 /* Chiều ngang màn hình Landscape (320 pixel) */
#define ILI9341_VER_RES    240U                                 /* Chiều dọc màn hình Landscape (240 pixel) */
#define ILI9341_FB_PIXELS  (ILI9341_HOR_RES * ILI9341_VER_RES)  /* Tổng số điểm ảnh toàn màn: 76,800 pixel */
#define ILI9341_FB_BYTES   (ILI9341_FB_PIXELS * 2U)             /* Tổng dung lượng khung hình RGB565: 153,600 bytes */

/*
 * ----------------------------------------------------------------------------
 * STRUCT: ili9341_dma_config_t
 * Mục đích: Bộ tham số phần cứng dùng để khởi tạo bus SPI và các chân GPIO
 *           điều khiển màn hình ILI9341 trong hàm ili9341_dma_init().
 * ----------------------------------------------------------------------------
 */
typedef struct {
    const char *spi_dev;          /* Đường dẫn thiết bị SPI (mặc định: "/dev/spidev3.0") */
    uint32_t    dc_gpio;          /* Số GPIO toàn cục của chân DC  (mặc định: 139 = Pin 15 / PE11) */
    uint32_t    rst_gpio;         /* Số GPIO toàn cục của chân RST (mặc định: 96  = Pin 22 / PD0) */
    uint32_t    led_gpio;         /* Số GPIO chân đèn nền Backlight (chỉ dùng khi has_led == true) */
    bool        has_led;          /* true nếu mạch có nối chân LED điều khiển qua GPIO */
    uint32_t    spi_speed_hz;     /* Xung nhịp SPI gửi pixel (mặc định: 16000000 Hz an toàn dây DuPont) */
    uint32_t    max_chunk_bytes;  /* Kích thước gói tối đa mỗi ioctl (mặc định: 4096 B; PCB chuẩn SI: 163840 B) */
} ili9341_dma_config_t;

/*
 * ----------------------------------------------------------------------------
 * STRUCT: ili9341_dma_stats_t
 * Mục đích: Thống kê hiệu năng truyền dẫn SPI (phục vụ chế độ --bench đo FPS,
 *           băng thông MB/s, số lần gọi ioctl và thời gian flush trung bình).
 * ----------------------------------------------------------------------------
 */
typedef struct {
    uint64_t total_flushes;    /* Tổng số lần gọi flush hình chữ nhật thành công */
    uint64_t total_bytes;      /* Tổng số byte dữ liệu pixel đã đẩy ra bus SPI */
    uint64_t total_ioctls;     /* Tổng số lần gọi syscall ioctl(SPI_IOC_MESSAGE) cho pixel */
    uint64_t total_flush_us;   /* Tổng thời gian thực thi flush tính bằng micro-giây (us) */
    uint32_t spidev_bufsiz;    /* Giới hạn bộ đệm kernel đọc từ /sys/module/spidev/parameters/bufsiz */
    uint32_t effective_chunk;  /* Kích thước chunk thực tế sau khi kẹp theo spidev_bufsiz */
} ili9341_dma_stats_t;

/*
 * Khởi tạo bus SPI, xin quyền điều khiển các chân GPIO (DC/RST/LED),
 * thực hiện reset cứng, nạp chuỗi thanh ghi khởi tạo ILI9341, xóa sạch GRAM đen
 * rồi mới bật hiển thị (REG_DISPON).
 * @param cfg  Con trỏ tới cấu hình phần cứng màn hình.
 * @return     0 nếu thành công; -1 nếu lỗi mở SPI, GPIO hoặc ghi thanh ghi.
 */
int32_t  ili9341_dma_init(const ili9341_dma_config_t *cfg);

/*
 * Tắt đèn nền (nếu có), giải phóng toàn bộ chân GPIO về cho hệ điều hành
 * và đóng file descriptor /dev/spidevX.Y an toàn.
 */
void     ili9341_dma_deinit(void);

/*
 * Đẩy một vùng hình chữ nhật pixel định dạng RGB565 Little-Endian ra màn hình.
 * Hàm tự thực hiện xoay ánh xạ tọa độ Landscape (239 - y), đảo byte Big-Endian
 * bằng __builtin_bswap16, đặt cửa sổ GRAM (CASET/PASET/RAMWR) và gửi chunked SPI.
 * @param x1, y1     Tọa độ góc trên-trái (0..319, 0..239).
 * @param x2, y2     Tọa độ góc dưới-phải (bao gồm cả điểm biên).
 * @param rgb565_le  Mảng pixel nguồn dạng Little-Endian kích thước (x2-x1+1)*(y2-y1+1).
 * @return           0 nếu thành công; -1 nếu chưa init hoặc lỗi truyền SPI.
 */
int32_t  ili9341_dma_flush_rect(uint16_t x1, uint16_t y1,
                                uint16_t x2, uint16_t y2,
                                const uint16_t *rgb565_le);

/*
 * Hàm callback đăng ký trực tiếp với LVGL v9 qua lv_display_set_flush_cb().
 * Gọi ili9341_dma_flush_rect() cho vùng dirty area rồi gọi lv_display_flush_ready()
 * để báo cho LVGL biết bộ đệm vẽ đã sẵn sàng cho khung hình tiếp theo.
 * @param disp    Đối tượng màn hình của LVGL.
 * @param area    Vùng chữ nhật thay đổi cần cập nhật ra LCD.
 * @param px_map  Con trỏ vùng nhớ chứa dữ liệu màu RGB565 do LVGL vừa vẽ xong.
 */
void     ili9341_dma_lvgl_flush_cb(lv_display_t *disp,
                                   const lv_area_t *area,
                                   uint8_t *px_map);

/*
 * Lấy bản sao bộ đếm thống kê hiệu năng SPI hiện tại.
 * @param out  Con trỏ nhận struct ili9341_dma_stats_t.
 */
void     ili9341_dma_get_stats(ili9341_dma_stats_t *out);

/*
 * Đặt lại toàn bộ bộ đếm thống kê hiệu năng về 0 (giữ nguyên giá trị spidev_bufsiz).
 */
void     ili9341_dma_reset_stats(void);

/*
 * Trả về kích thước bộ đệm spidev của nhân Linux (spidev.bufsiz) đã đọc lúc init.
 * @return  Dung lượng bộ đệm tính theo byte (4096 .. 262144).
 */
uint32_t ili9341_dma_get_bufsiz(void);

#ifdef __cplusplus
}
#endif

#endif /* ILI9341_DMA_H */
