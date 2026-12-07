/*
 * ui_theme.h — Tập trung toàn bộ Design Tokens (Màu sắc, Font, Tọa độ bố cục)
 *
 * CHỈNH SỬA GIAO DIỆN (UI DESIGN) TẠI ĐÂY:
 *   Nếu muốn đổi màu nền, màu thẻ, bo góc, cỡ chữ hay vị trí thành phần
 *   trên màn hình 320x240, bạn chỉ cần sửa các macro trong file này mà không
 *   cần đụng vào logic máy trạng thái hay driver DMA SPI.
 */
#ifndef UI_THEME_H
#define UI_THEME_H

#include "lvgl.h"

/* ------------------------------------------------------------------ */
/* Khai báo các bộ font Tiếng Việt tĩnh (sinh bởi tools/gen_vn_font)   */
/* ------------------------------------------------------------------ */
LV_FONT_DECLARE(ui_font_vn_14);
LV_FONT_DECLARE(ui_font_vn_18);
LV_FONT_DECLARE(ui_font_vn_22);

#define UI_FONT_SMALL   (&ui_font_vn_14)
#define UI_FONT_MEDIUM  (&ui_font_vn_18)
#define UI_FONT_LARGE   (&ui_font_vn_22)

/* ------------------------------------------------------------------ */
/* Kích thước màn hình (Landscape 320x240)                             */
/* ------------------------------------------------------------------ */
#define UI_SCR_W            320
#define UI_SCR_H            240

/* ------------------------------------------------------------------ */
/* Bảng màu (Hex RGB888 — LVGL tự chuyển xuống RGB565 cho SPI DMA)     */
/* ------------------------------------------------------------------ */
#define UI_COL_BG           lv_color_hex(0x000000)  /* Nền đen tuyền */
#define UI_COL_CARD         lv_color_hex(0x111827)  /* Nền thẻ tối (Slate 900) */
#define UI_COL_CARD_SEL     lv_color_hex(0x164E63)  /* Nền mục menu đang chọn */
#define UI_COL_BORDER       lv_color_hex(0x1F2937)  /* Viền thẻ bình thường */
#define UI_COL_BORDER_SEL   lv_color_hex(0x06B6D4)  /* Viền Cyan mục đang chọn */
#define UI_COL_DIVIDER      lv_color_hex(0x374151)  /* Đường kẻ phân cách */

#define UI_COL_TEXT         lv_color_hex(0xF9FAFB)  /* Chữ trắng chính */
#define UI_COL_TEXT_MUTED   lv_color_hex(0x9CA3AF)  /* Chữ xám phụ / gợi ý */
#define UI_COL_TEXT_TITLE   lv_color_hex(0x38BDF8)  /* Tiêu đề xanh dương sáng */

#define UI_COL_TEMP         lv_color_hex(0xFB923C)  /* Cam — Nhiệt độ */
#define UI_COL_AIR          lv_color_hex(0x38BDF8)  /* Xanh dương — Ẩm KK */
#define UI_COL_SOIL         lv_color_hex(0x4ADE80)  /* Xanh lá — Ẩm đất */
#define UI_COL_WARN         lv_color_hex(0xFACC15)  /* Vàng cảnh báo */
#define UI_COL_DANGER       lv_color_hex(0xEF4444)  /* Đỏ — Khát nước / Nóng */
#define UI_COL_OK           lv_color_hex(0x22C55E)  /* Xanh lá — Tốt / Đang bật */
#define UI_COL_OFF          lv_color_hex(0x4B5563)  /* Xám — Đang tắt */

/* ------------------------------------------------------------------ */
/* Thông số hình học (Radius, Border, Padding)                         */
/* ------------------------------------------------------------------ */
#define UI_CARD_RADIUS      8
#define UI_CARD_BORDER_W    1
#define UI_SEL_BORDER_W     2

/* Vùng bố cục IDLE Screen (Architect.md §7.4) */
#define UI_IDLE_TOP_Y       4
#define UI_IDLE_TOP_H       62
#define UI_IDLE_MID_Y       72
#define UI_IDLE_MID_H       116
#define UI_IDLE_BOT_Y       194
#define UI_IDLE_BOT_H       44

/* Vùng bố cục Chart View (Architect.md §7.5) */
#define UI_CHART_HDR_H      28
#define UI_CHART_BOX_X      40
#define UI_CHART_BOX_Y      34
#define UI_CHART_BOX_W      272
#define UI_CHART_BOX_H      148
#define UI_CHART_FTR_Y      212

#endif /* UI_THEME_H */
