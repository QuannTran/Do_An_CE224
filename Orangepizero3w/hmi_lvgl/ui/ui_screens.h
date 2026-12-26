/*
 * ============================================================================
 * FILE:        ui_screens.h
 * MODULE:      CE224 v2 HMI — Giao diện Công khai Máy trạng thái 10 Màn hình LVGL
 * THAM CHIẾU:  Architect.md §7.3 – §7.6 (HMI Finite State Machine & Layouts)
 *
 * VAI TRÒ:
 *   Định nghĩa tập trạng thái hữu hạn (ui_state_t gồm 10 màn hình) và 5 hàm
 *   API công khai điều khiển toàn bộ vòng đời giao diện người dùng (UI) của
 *   tiến trình ce224_hmi chạy trên Orange Pi Zero 3W.
 *
 * SƠ ĐỒ MÁY TRẠNG THÁI (10 MÀN HÌNH & PHÍM ĐIỀU HƯỚNG UP / DOWN / OK / ESC):
 *
 *   [0: UI_STATE_IDLE] (Sensor + Khuôn mặt + Mode/Bơm + Đồng hồ)
 *        │  OK                ▲ ESC
 *        ▼                    │
 *   [1: UI_STATE_MAIN_MENU] (1. Xem Data | 2. Tưới Cây)
 *        ├── (Chọn 1 + OK) ──────────────────────► [2: UI_STATE_CHART_MENU]
 *        │                                         (Nhiệt độ | Ẩm KK | Ẩm Đất)
 *        │                                              │ OK        ▲ ESC
 *        │                                              ▼           │
 *        │                                         [3: UI_STATE_CHART_RANGE_MENU]
 *        │                                         (1. HH:MM:SS | 2. N ngày 1..30)
 *        │                                            ├──(0)─► [4: CHART_TIME_PICK]
 *        │                                            │           (OKx3 -> gửi db.sock)
 *        │                                            └──(1)─► [5: CHART_DAYS_PICK]
 *        │                                                        (OK   -> gửi db.sock)
 *        │                                                           │
 *        │                                                           ▼
 *        │                                         [6: UI_STATE_CHART_LOADING]
 *        │                                         (Spinner chờ tối đa 5000 ms)
 *        │                                              │ CHART_READY (chart.bin OK)
 *        │                                              ▼
 *        │                                         [7: UI_STATE_CHART_VIEW]
 *        │                                         (lv_chart 120 điểm; ESC -> state 3)
 *        │
 *        └── (Chọn 2 + OK) ──────────────────────► [8: UI_STATE_WATERING_MENU]
 *                                                  (1. Thủ công | 2. Tự động)
 *                                                       │ OK (gửi SET_MODE -> ctrl.sock)
 *                                                       ▼
 *                                                  [9: UI_STATE_WATERING_CONTROL]
 *                                                  (UP/DN: đổi AUTO; OK: bật/tắt bơm)
 *
 * LUỒNG DỮ LIỆU & QUAN HỆ VỚI CÁC FILE KHÁC:
 *   - Caller duy nhất:  hmi_lvgl/src/main.c gọi ui_screens_init() 1 lần lúc boot,
 *                       sau đó trong vòng lặp chính LVGL tuần tự bơm sự kiện vào
 *                       ui_screens_handle_button(), ui_screens_handle_ipc(), và
 *                       ui_screens_tick() (đơn luồng, không cần mutex LVGL).
 *   - Driver nút nhấn:  hmi_lvgl/inc/btn_irq.h cung cấp kiểu btn_id_t (UP/DOWN/OK/ESC).
 *   - Lớp truyền thông: hmi_lvgl/inc/ce224_ipc.h cung cấp kiểu ipc_event_t và
 *                       các hàm đọc SHM (128B), đọc chart.bin (600B), gửi lệnh
 *                       trực tiếp tới ce224_tcp_server (/run/ce224/ctrl.sock) và
 *                       yêu cầu truy vấn tới Database_manager.py (/run/ce224/db.sock).
 *   - Hiện thực chi tiết: hmi_lvgl/ui/ui_screens.c (kết hợp token tại ui_theme.h).
 * ============================================================================
 */

/* Include guard chuẩn C: chống nạp trùng lặp tiêu đề */
#ifndef UI_SCREENS_H
#define UI_SCREENS_H

#include "btn_irq.h"    /* Định nghĩa enum btn_id_t (BTN_NONE/UP/DOWN/OK/ESC) */
#include "ce224_ipc.h"  /* Định nghĩa ipc_event_t, SHM snapshot, chart blob & IPC API */
#include <stdint.h>     /* Kiểu số nguyên cố định độ rộng uint64_t theo chuẩn MISRA/C99 */
#include <stdbool.h>    /* Kiểu logic bool (true/false) chuẩn C99 */

/* Hỗ trợ liên kết an toàn nếu tiêu đề được include từ mã nguồn C++ */
#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * ĐỊNH NGHĨA CÁC TRẠNG THÁI MÀN HÌNH (FINITE STATE MACHINE — 10 TRẠNG THÁI)
 * ----------------------------------------------------------------------------
 * Mỗi giá trị enum ánh xạ 1-1 với một đối tượng lv_obj_t *scr_* đã được cấp
 * phát tĩnh duy nhất một lần trong ui_screens_init() để chuyển màn không giật
 * và tuyệt đối không phân mảnh bộ nhớ heap khi vận hành 24/7.
 * ============================================================================ */
typedef enum {
    UI_STATE_IDLE             = 0,  /* Màn hình chính: 3 thẻ cảm biến + Khuôn mặt biểu cảm + Mode/Bơm + Ngày giờ thực */
    UI_STATE_MAIN_MENU        = 1,  /* Menu cấp 1: chọn nhánh "1. Xem Data (Biểu đồ)" hoặc "2. Tưới Cây" */
    UI_STATE_CHART_MENU       = 2,  /* Menu chọn đại lượng vẽ biểu đồ: Nhiệt độ (°C) / Ẩm KK (%) / Ẩm Đất (%) */
    UI_STATE_CHART_RANGE_MENU = 3,  /* Menu chọn kiểu khung thời gian: theo mốc HH:MM:SS hoặc theo số ngày (1..30) */
    UI_STATE_CHART_TIME_PICK  = 4,  /* Bộ chọn mốc thời gian trong ngày HH:MM:SS (duyệt tuần tự Giờ -> Phút -> Giây -> Xem) */
    UI_STATE_CHART_DAYS_PICK  = 5,  /* Bộ chọn cửa sổ số ngày lịch sử gần nhất (từ 1 đến 30 ngày, vòng tròn 1<->30) */
    UI_STATE_CHART_LOADING    = 6,  /* Màn chờ Spinner "Vui lòng chờ..." trong lúc Database_manager.py truy vấn SQLite */
    UI_STATE_CHART_VIEW       = 7,  /* Màn hiển thị biểu đồ đường lv_chart (tối đa 120 điểm) + Trục X/Y + Thống kê */
    UI_STATE_WATERING_MENU    = 8,  /* Menu chọn chế độ tưới trước khi vào điều khiển: Thủ công (Manual) / Tự động (Auto) */
    UI_STATE_WATERING_CONTROL = 9   /* Màn điều khiển & giám sát tưới trực tiếp (gửi SET_MODE/SET_MOTOR qua ctrl.sock) */
} ui_state_t;

/* ============================================================================
 * KHAI BÁO API CÔNG KHAI CỦA MODULE UI SCREENS
 * ----------------------------------------------------------------------------
 * Ngữ cảnh thực thi: Mọi hàm dưới đây PHẢI được gọi trên cùng luồng chính LVGL
 * (LVGL v9 không thread-safe). Không gọi trực tiếp từ ISR hay luồng nền khác.
 * ============================================================================ */

/**
 * @brief  Khởi tạo toàn bộ 10 màn hình LVGL tĩnh và đồng bộ trạng thái ban đầu.
 * @details
 *   - Xóa sạch ngữ cảnh toàn cục g_ui, dựng trước toàn bộ cây widget của 10 màn
 *     hình để khi chuyển trạng thái chỉ cần gọi lv_screen_load() tức thời.
 *   - Đọc thử bản chụp đầu tiên từ SHM (/dev/shm/ce224_shm) và chart.bin (nếu
 *     ce224_tcp_server / Database_manager.py đã khởi chạy trước).
 *   - Chuyển màn hình hoạt động về UI_STATE_IDLE.
 */
void       ui_screens_init(void);

/**
 * @brief  Đưa sự kiện nhấn nút phần cứng/mô phỏng vào máy trạng thái 10 màn hình.
 * @param  btn  Mã nút nhấn từ driver btn_irq hoặc gói IPC_EV_BTN_INJECT
 *              (BTN_UP, BTN_DOWN, BTN_OK, BTN_ESC; BTN_NONE sẽ bị bỏ qua).
 * @details
 *   Xử lý điều hướng menu, tăng/giảm giá trị bộ chọn thời gian/ngày, phát yêu
 *   cầu truy vấn biểu đồ tới ce224-db, hoặc gửi lệnh SET_MODE / SET_MOTOR trực
 *   tiếp tới ce224_tcp_server và phản hồi lỗi tức thời nếu không có ACK.
 */
void       ui_screens_handle_button(btn_id_t btn);

/**
 * @brief  Xử lý gói thông báo bất đồng bộ nhận từ Unix DGRAM /run/ce224/hmi.sock.
 * @param  ev  Con trỏ hằng tới cấu trúc sự kiện IPC (bỏ qua an toàn nếu NULL).
 * @details
 *   Hỗ trợ các sự kiện:
 *   - IPC_EV_SENSOR_UPD:  Đọc lại SHM C11 Atomic và vẽ lại IDLE / WATERING_CONTROL.
 *   - IPC_EV_CHART_READY: Đọc /run/ce224/chart.bin (kiểm CRC32) và mở CHART_VIEW.
 *   - IPC_EV_CHART_ERR:   Hiển thị thông báo "Không có dữ liệu!" trên màn Loading.
 *   - IPC_EV_BTN_INJECT:  Bơm nút nhấn từ xa phục vụ kiểm thử tự động E2E.
 */
void       ui_screens_handle_ipc(const ipc_event_t *ev);

/**
 * @brief  Hàm nhịp định kỳ (tick) cập nhật trạng thái thời gian thực cho HMI.
 * @param  now_ms  Thời gian đơn điệu (CLOCK_MONOTONIC) tính bằng mili-giây do
 *                 vòng lặp chính truyền vào (miễn nhiễm với bước nhảy giờ NTP).
 * @details
 *   Thực hiện 3 tác vụ nền không khóa (non-blocking):
 *   1. Mỗi 250 ms: đồng bộ SHM dự phòng, phát hiện ESP32 OFFLINE > 15 giây, và
 *      kiểm tra dự phòng chart.bin nếu gói wakeup DGRAM bị thất lạc.
 *   2. Kiểm tra guard timeout 5000 ms khi đang kẹt ở màn UI_STATE_CHART_LOADING.
 *   3. Mỗi 1 giây: cập nhật ngày tháng Tiếng Việt & đồng hồ HH:MM:SS trên IDLE.
 */
void       ui_screens_tick(uint64_t now_ms);

/**
 * @brief  Truy vấn trạng thái màn hình hiện tại của máy trạng thái UI.
 * @return Giá trị enum ui_state_t đang được hiển thị (0..9).
 */
ui_state_t ui_screens_get_state(void);

#ifdef __cplusplus
}
#endif

#endif /* UI_SCREENS_H */
