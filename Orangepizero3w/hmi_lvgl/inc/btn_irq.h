/*
 * btn_irq.h — Hardware-Interrupt GPIO Button Driver (libgpiod v2 + poll)
 *
 * Đặc tính kỹ thuật:
 *   - Hardware Edge Interrupt via poll() trên file descriptor của libgpiod v2
 *     (0% CPU khi không nhấn, phản hồi < 1 ms).
 *   - Internal Pull-Up (GPIOD_LINE_BIAS_PULL_UP) + Active-Low: chỉ cần nối nút
 *     giữa chân GPIO và GND, không cần điện trở kéo lên ngoài.
 *   - Chống dội 2 lớp: 20 ms Kernel Debounce + 80 ms Software Guard.
 *
 * Sơ đồ chân mặc định trên Orange Pi Zero 3W (Header 40-pin):
 *   - UP   : Pin 32 (PD1  / GPIO 97)
 *   - DOWN : Pin 36 (PD2  / GPIO 98)
 *   - OK   : Pin 33 (PD3  / GPIO 99)
 *   - ESC  : Pin 37 (PD4  / GPIO 100)
 */
#ifndef BTN_IRQ_H
#define BTN_IRQ_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BTN_NONE = 0,
    BTN_UP   = 1,
    BTN_DOWN = 2,
    BTN_OK   = 3,
    BTN_ESC  = 4
} btn_id_t;

typedef struct {
    btn_id_t id;
    uint64_t timestamp_ms;
} btn_event_t;

typedef struct {
    const char *gpiochip_path;  /* Mặc định: "/dev/gpiochip0" */
    uint32_t    pin_up;         /* Mặc định: 97  (Pin 32 - PD1) */
    uint32_t    pin_down;       /* Mặc định: 98  (Pin 36 - PD2) */
    uint32_t    pin_ok;         /* Mặc định: 99  (Pin 33 - PD3) */
    uint32_t    pin_esc;        /* Mặc định: 100 (Pin 37 - PD4) */
    uint32_t    debounce_us;    /* Mặc định: 20000 µs (20 ms) */
    uint32_t    cooldown_ms;    /* Mặc định: 80 ms SW guard */
} btn_config_t;

/**
 * btn_irq_init() - Cấu hình 4 chân Pull-Up + Edge Interrupt + Debounce
 *                  và khởi chạy thread lắng nghe sự kiện bằng poll().
 */
int32_t  btn_irq_init(const btn_config_t *cfg);

/**
 * btn_irq_deinit() - Đánh thức poll() qua wakeup pipe, join thread và giải
 *                    phóng toàn bộ tài nguyên GPIO.
 */
void     btn_irq_deinit(void);

/**
 * btn_irq_pop() - Lấy 1 sự kiện nhấn nút từ ring buffer (thread-safe).
 * @return: true nếu có sự kiện, false nếu hàng đợi rỗng.
 */
bool     btn_irq_pop(btn_event_t *out);

/**
 * btn_irq_inject() - Đưa sự kiện giả lập (từ Unix Socket test) vào cùng
 *                    hàng đợi với nút vật lý để kiểm thử end-to-end.
 */
void     btn_irq_inject(btn_id_t id);

const char *btn_id_name(btn_id_t id);

#ifdef __cplusplus
}
#endif

#endif /* BTN_IRQ_H */
