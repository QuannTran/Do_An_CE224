/*
 * ui_screens.h — Giao diện Máy trạng thái Menu & Màn hình LVGL (Architect.md §7.3–7.6)
 */
#ifndef UI_SCREENS_H
#define UI_SCREENS_H

#include "btn_irq.h"
#include "ce224_ipc.h"
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UI_STATE_IDLE             = 0,  /* Màn hình chính: Sensor + Khuôn mặt + Ngày giờ */
    UI_STATE_MAIN_MENU        = 1,  /* Menu chính: Xem Data / Tưới Cây */
    UI_STATE_CHART_MENU       = 2,  /* Chọn biểu đồ: Nhiệt độ / Ẩm KK / Ẩm Đất */
    UI_STATE_CHART_RANGE_MENU = 3,  /* Chọn kiểu thời gian: Một thời gian / Theo số ngày */
    UI_STATE_CHART_TIME_PICK  = 4,  /* Chỉnh HH:MM:SS (Giờ -> Phút -> Giây -> Xem) */
    UI_STATE_CHART_DAYS_PICK  = 5,  /* Chỉnh số ngày 1..30 */
    UI_STATE_CHART_LOADING    = 6,  /* Spinner "Vui lòng chờ..." khi query SQLite */
    UI_STATE_CHART_VIEW       = 7,  /* Biểu đồ lv_chart 320x180 + Ngày tháng */
    UI_STATE_WATERING_MENU    = 8,  /* Chọn chế độ tưới: Thủ công / Tự động */
    UI_STATE_WATERING_CONTROL = 9   /* Điều khiển & giám sát tưới Manual / Auto */
} ui_state_t;

/**
 * ui_screens_init() - Khởi tạo toàn bộ 10 màn hình LVGL tĩnh (tạo 1 lần duy nhất
 *                     lúc khởi động để chuyển màn nhanh bằng lv_screen_load).
 */
void       ui_screens_init(void);

/**
 * ui_screens_handle_button() - Đưa sự kiện nhấn nút (UP/DOWN/OK/ESC) vào
 *                              máy trạng thái menu.
 */
void       ui_screens_handle_button(btn_id_t btn);

/**
 * ui_screens_handle_ipc() - Xử lý gói thông báo từ Database_manager.py
 *                           (SENSOR_UPD, CHART_READY, CHART_ERR).
 */
void       ui_screens_handle_ipc(const ipc_event_t *ev);

/**
 * ui_screens_tick() - Cập nhật đồng hồ thời gian thực, timeout màn chờ
 *                     biểu đồ, và đọc SHM định kỳ nếu có dữ liệu mới.
 */
void       ui_screens_tick(uint64_t now_ms);

ui_state_t ui_screens_get_state(void);

#ifdef __cplusplus
}
#endif

#endif /* UI_SCREENS_H */
