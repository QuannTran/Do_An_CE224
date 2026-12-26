/*
 * ============================================================================
 * FILE: btn_irq.h
 * VAI TRÒ: Giao diện công khai (Public Header) của Driver đọc 4 nút nhấn vật lý
 *          dùng Ngắt phần cứng (Hardware Interrupt) với 2 chế độ Backend kép
 *          cho hệ thống CE224 Smart Irrigation HMI trên Orange Pi Zero 3W.
 *
 * KIẾN TRÚC LUỒNG (THREADING ARCHITECTURE):
 *   - Bên trong module (btn_irq.c) chạy 1 luồng nền riêng (btn_irq_thread_fn)
 *     ngủ hoàn toàn bằng lệnh hệ thống poll() (0% CPU khi không có ai nhấn nút).
 *   - Khi người dùng nhấn nút, luồng nền đẩy sự kiện (btn_event_t) vào hàng đợi
 *     vòng tĩnh (Static Ring Buffer, không dùng malloc) được bảo vệ bởi Mutex.
 *   - Luồng chính (Main Thread - LVGL) gọi hàm btn_irq_pop() theo kiểu không
 *     chặn (non-blocking) ở mỗi chu kỳ vòng lặp để lấy sự kiện nút nhấn.
 *
 * THIẾT BỊ PHẦN CỨNG / KÊNH KERNEL TƯƠNG TÁC:
 *   - Chế độ 1 (Ưu tiên — Linux Input Subsystem / evdev + DT Overlay):
 *       Khi đã nạp Device Tree Overlay (dts/ce224-gpio-keys.dts) và kernel có
 *       CONFIG_KEYBOARD_GPIO, driver mở /dev/input/eventX và đọc struct
 *       input_event (EV_KEY: KEY_UP, KEY_DOWN, KEY_ENTER/KEY_OK, KEY_ESC).
 *   - Chế độ 2 (Dự phòng mặc định — libgpiod v2 Character Device):
 *       Khi kernel stock Orange Pi không bật gpio-keys, driver tự động fallback
 *       sang /dev/gpiochip0 (Allwinner A733 / sun60iw2), cấu hình 4 chân GPIO
 *       PD1..PD4 với điện trở kéo lên nội (Internal Pull-Up), tích cực mức thấp
 *       (Active-Low), lọc dội phím phần cứng/kernel 20 ms + chống nhiễu phần mềm
 *       80 ms, chờ ngắt cạnh (Edge Interrupt) qua poll() 0% CPU.
 * ============================================================================
 */

/* Include Guard: ngăn trình biên dịch nạp trùng file header này nhiều lần */
#ifndef BTN_IRQ_H
#define BTN_IRQ_H

#include <stdint.h>   /* Kiểu số nguyên độ rộng cố định: uint32_t, int32_t, uint64_t */
#include <stdbool.h>  /* Kiểu logic chuẩn C99/C11: bool, true, false */

/* Đảm bảo tương thích nếu file header này được #include từ mã nguồn C++ */
#ifdef __cplusplus
extern "C" {
#endif

/*
 * ----------------------------------------------------------------------------
 * ENUM: btn_id_t
 * Mục đích: Định danh logic cho 4 nút nhấn điều hướng trên giao diện HMI LVGL.
 * ----------------------------------------------------------------------------
 */
typedef enum {
    BTN_NONE = 0,  /* Không có nút nào được nhấn / giá trị không hợp lệ */
    BTN_UP   = 1,  /* Nút LÊN (Pin 32 - PD1 - GPIO 97 / KEY_UP) */
    BTN_DOWN = 2,  /* Nút XUỐNG (Pin 36 - PD2 - GPIO 98 / KEY_DOWN) */
    BTN_OK   = 3,  /* Nút XÁC NHẬN / CHỌN (Pin 33 - PD3 - GPIO 99 / KEY_ENTER) */
    BTN_ESC  = 4   /* Nút THOÁT / QUAY LẠI (Pin 37 - PD4 - GPIO 100 / KEY_ESC) */
} btn_id_t;

/*
 * ----------------------------------------------------------------------------
 * STRUCT: btn_event_t
 * Mục đích: Đóng gói 1 sự kiện nhấn nút trong hàng đợi vòng tĩnh (Ring Buffer).
 * ----------------------------------------------------------------------------
 */
typedef struct {
    btn_id_t id;            /* Mã nút vừa được nhấn (BTN_UP / DOWN / OK / ESC) */
    uint64_t timestamp_ms;  /* Dấu thời gian đơn điệu CLOCK_MONOTONIC (mili-giây) */
} btn_event_t;

/*
 * ----------------------------------------------------------------------------
 * STRUCT: btn_config_t
 * Mục đích: Cấu hình phần cứng truyền vào btn_irq_init() khi khởi động HMI.
 * Lưu ý:    Nếu evdev_path khác NULL và khác rỗng, driver sẽ thử mở evdev
 *           trước; nếu mở thất bại sẽ tự động chuyển sang libgpiod v2.
 * ----------------------------------------------------------------------------
 */
typedef struct {
    const char *evdev_path;     /* Tùy chọn: "/dev/input/eventX" khi nạp DT gpio-keys */
    const char *gpiochip_path;  /* Đường dẫn chip GPIO cho libgpiod v2 (mặc định: "/dev/gpiochip0") */
    uint32_t    pin_up;         /* Số line offset chân nút UP   (mặc định: 97  = Pin 32 - PD1) */
    uint32_t    pin_down;       /* Số line offset chân nút DOWN (mặc định: 98  = Pin 36 - PD2) */
    uint32_t    pin_ok;         /* Số line offset chân nút OK   (mặc định: 99  = Pin 33 - PD3) */
    uint32_t    pin_esc;        /* Số line offset chân nút ESC  (mặc định: 100 = Pin 37 - PD4) */
    uint32_t    debounce_us;    /* Thời gian lọc dội phím tầng kernel (mặc định: 20000 us = 20 ms) */
    uint32_t    cooldown_ms;    /* Cửa sổ chặn nhấn đúp tầng phần mềm (mặc định: 80 ms) */
} btn_config_t;

/*
 * Khởi tạo driver nút nhấn (mở evdev hoặc xin 4 line IRQ libgpiod v2),
 * tạo stop_pipe và khởi chạy luồng nền chờ ngắt poll().
 * @param cfg  Con trỏ tới cấu hình nút nhấn (không được NULL).
 * @return     0 nếu thành công; -1 nếu lỗi (tài nguyên đã được dọn sạch).
 */
int32_t     btn_irq_init(const btn_config_t *cfg);

/*
 * Dừng luồng nền chờ ngắt một cách tức thời (qua stop_pipe), chờ pthread_join,
 * sau đó đóng toàn bộ file descriptor, giải phóng line GPIO và hủy Mutex.
 */
void        btn_irq_deinit(void);

/*
 * Lấy 1 sự kiện nhấn nút cũ nhất (FIFO) ra khỏi hàng đợi vòng (Thread-Safe).
 * Hàm chạy không chặn (non-blocking), phù hợp gọi trong vòng lặp LVGL.
 * @param out  Con trỏ nhận sự kiện nút nhấn.
 * @return     true nếu lấy được sự kiện; false nếu hàng đợi rỗng hoặc out == NULL.
 */
bool        btn_irq_pop(btn_event_t *out);

/*
 * Bơm giả lập (inject) 1 sự kiện nhấn nút trực tiếp vào hàng đợi từ phần mềm
 * (dùng khi điều khiển từ xa qua IPC socket /run/ce224/hmi.sock hoặc test tự động).
 * @param id   Mã nút cần bơm (bỏ qua nếu là BTN_NONE).
 */
void        btn_irq_inject(btn_id_t id);

/*
 * Chuyển đổi mã enum btn_id_t thành chuỗi tên ngắn ("UP", "DOWN", "OK", "ESC", "NONE")
 * để in log chẩn đoán ra terminal / systemd journal.
 * @param id   Mã nút cần lấy tên.
 * @return     Chuỗi hằng tĩnh (không cần giải phóng).
 */
const char *btn_id_name(btn_id_t id);

#ifdef __cplusplus
}
#endif

#endif /* BTN_IRQ_H */
