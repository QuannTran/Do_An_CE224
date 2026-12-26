/*
 * ============================================================================
 * FILE:        ui_theme.h
 * MODULE:      CE224 v2 HMI (LVGL v9 — Màn hình TFT ILI9341/ILI9342 320x240)
 * VAI TRÒ:     Nguồn chân lý duy nhất (Single Source of Truth) cho toàn bộ
 *              Design Tokens của giao diện nhúng: bộ font Tiếng Việt tĩnh,
 *              kích thước độ phân giải, bảng màu chuẩn RGB888, thông số hình
 *              học (bo góc, viền) và tọa độ bố cục các màn hình chính.
 *
 * LUỒNG DỮ LIỆU & PHỐI HỢP TRONG KIẾN TRÚC HIỂN THỊ:
 *   [tools/gen_vn_font.c]
 *          │  (Sinh bảng bitmap glyph Tiếng Việt UTF-8 tĩnh tại build-time)
 *          ▼
 *   [ui/ui_font_vn_{14,18,22}.c] ──(LV_FONT_DECLARE)──► [ui/ui_theme.h]
 *                                                             │
 *                                                (#include "ui_theme.h")
 *                                                             ▼
 *                                                     [ui/ui_screens.c]
 *                                                             │
 *                                         (LVGL v9 dựng widget & render buffer)
 *                                                             ▼
 *                                            [src/ili9341_dma.c (SPI DMA RGB565)]
 *                                                             │
 *                                                             ▼
 *                                           [Màn hình TFT 320x240 Landscape]
 *
 * QUAN HỆ VỚI CÁC FILE KHÁC:
 *   - Được include bởi:  hmi_lvgl/ui/ui_screens.c (sử dụng toàn bộ macro màu,
 *                        font và tọa độ để dựng 10 màn hình LVGL).
 *   - Phụ thuộc vào:     lvgl.h (cung cấp lv_color_hex(), macro LV_FONT_DECLARE)
 *                        và các tệp nguồn font ui/ui_font_vn_14.c,
 *                        ui/ui_font_vn_18.c, ui/ui_font_vn_22.c khi link.
 *   - Đồng bộ thiết kế:  Khớp với hệ thống token màu tối (Dark Slate Industrial)
 *                        trong design-system/ce224-smart-irrigation/tokens.json.
 *
 * HƯỚNG DẪN CHỈNH SỬA GIAO DIỆN (UI DESIGN):
 *   Nếu muốn đổi màu nền, màu thẻ, bo góc, cỡ chữ hay vị trí thành phần
 *   trên màn hình 320x240, chỉ cần sửa các macro trong file này mà không
 *   cần đụng vào logic máy trạng thái (ui_screens.c) hay driver DMA SPI.
 * ============================================================================
 */

/* Include guard chuẩn C: ngăn biên dịch trùng lặp khi nhiều tệp include */
#ifndef UI_THEME_H
#define UI_THEME_H

/* Thư viện lõi LVGL v9: cung cấp kiểu lv_font_t, lv_color_t, lv_color_hex() */
#include "lvgl.h"

/* ============================================================================
 * 1. KHAI BÁO CÁC BỘ FONT TIẾNG VIỆT TĨNH (ZERO-MALLOC, FLASH/RODATA)
 * ----------------------------------------------------------------------------
 * Các ký tự Tiếng Việt có dấu đầy đủ (UTF-8) được công cụ tools/gen_vn_font.c
 * chuyển thành mảng C hằng (const) trong ui_font_vn_14/18/22.c để tránh phụ
 * thuộc FreeType tại runtime và đảm bảo thời gian render xác định (deterministic).
 * ============================================================================ */
LV_FONT_DECLARE(ui_font_vn_14);  /* Khai báo extern struct lv_font_t cỡ 14 px (nhãn phụ, footer, trục biểu đồ) */
LV_FONT_DECLARE(ui_font_vn_18);  /* Khai báo extern struct lv_font_t cỡ 18 px (tiêu đề, giá trị cảm biến, menu) */
LV_FONT_DECLARE(ui_font_vn_22);  /* Khai báo extern struct lv_font_t cỡ 22 px (số lớn bộ chọn giờ HH:MM:SS & ngày) */

/* Bí danh ngữ nghĩa (Semantic Font Tokens) dùng thống nhất trong ui_screens.c */
#define UI_FONT_SMALL   (&ui_font_vn_14)  /* Cỡ nhỏ 14 px: chú thích phím tắt, đơn vị, nhãn trục X/Y */
#define UI_FONT_MEDIUM  (&ui_font_vn_18)  /* Cỡ trung 18 px: tiêu đề màn hình, mục menu, chỉ số nhiệt/ẩm */
#define UI_FONT_LARGE   (&ui_font_vn_22)  /* Cỡ lớn 22 px: số đồng hồ trong màn chọn mốc thời gian & số ngày */

/* ============================================================================
 * 2. KÍCH THƯỚC KHUNG HÌNH VẬT LÝ (LANDSCAPE 320 x 240 PIXEL)
 * ----------------------------------------------------------------------------
 * Khớp với cấu hình xoay ngang (MADCTL Landscape) của driver ili9341_dma.c
 * và độ phân giải lv_display_create(320, 240) trong hmi_lvgl/src/main.c.
 * ============================================================================ */
#define UI_SCR_W            320  /* Chiều rộng toàn màn hình theo trục X (pixel: 0..319) */
#define UI_SCR_H            240  /* Chiều cao toàn màn hình theo trục Y (pixel: 0..239) */

/* ============================================================================
 * 3. BẢNG MÀU CHUẨN CÔNG NGHIỆP (DARK SLATE — HEX RGB888)
 * ----------------------------------------------------------------------------
 * Ghi chú phần cứng: LVGL v9 nhận mã màu 24-bit RGB888 qua lv_color_hex() và
 * tự động chuyển đổi xuống 16-bit RGB565 (byte-swapped nếu cấu hình) trong bộ
 * đệm render trước khi đẩy ra bus SPI DMA tới panel TFT ILI9341/ILI9342.
 * Thiết kế nền tối độ tương phản cao giúp dễ đọc dưới ánh sáng vườn/nhà kính.
 * ============================================================================ */

/* --- Nhóm màu bề mặt (Surface), khung thẻ (Card) và đường kẻ --- */
#define UI_COL_BG           lv_color_hex(0x000000)  /* Đen tuyền (#000000): nền chính của 10 màn hình, tối ưu tương phản */
#define UI_COL_CARD         lv_color_hex(0x111827)  /* Slate 900 (#111827): nền thẻ cảm biến, nút menu chưa chọn, nền biểu đồ */
#define UI_COL_CARD_SEL     lv_color_hex(0x164E63)  /* Cyan 900  (#164E63): nền nổi bật cho mục menu / ô picker đang focus */
#define UI_COL_BORDER       lv_color_hex(0x1F2937)  /* Slate 800 (#1F2937): viền mảnh 1 px của thẻ ở trạng thái thường */
#define UI_COL_BORDER_SEL   lv_color_hex(0x06B6D4)  /* Cyan 500  (#06B6D4): viền sáng 2 px báo hiệu mục đang được con trỏ chọn */
#define UI_COL_DIVIDER      lv_color_hex(0x374151)  /* Slate 700 (#374151): đường kẻ ngang 1 px phân vùng header / body / footer */

/* --- Nhóm màu văn bản (Typography) theo cấp độ ưu tiên thị giác --- */
#define UI_COL_TEXT         lv_color_hex(0xF9FAFB)  /* Gray 50   (#F9FAFB): chữ trắng sáng cho nội dung chính và đồng hồ số */
#define UI_COL_TEXT_MUTED   lv_color_hex(0x9CA3AF)  /* Gray 400  (#9CA3AF): chữ xám dịu cho nhãn phụ, gợi ý phím [UP/DOWN] */
#define UI_COL_TEXT_TITLE   lv_color_hex(0x38BDF8)  /* Sky 400   (#38BDF8): màu tiêu đề đầu màn hình & thống kê nổi bật */

/* --- Nhóm màu ngữ nghĩa (Semantic Telemetry & Alert Colors) --- */
#define UI_COL_TEMP         lv_color_hex(0xFB923C)  /* Orange 400 (#FB923C): biểu thị Nhiệt độ (°C) & cảnh báo quá nóng (>35°C) */
#define UI_COL_AIR          lv_color_hex(0x38BDF8)  /* Sky 400    (#38BDF8): biểu thị Độ ẩm không khí (%) & trạng thái BÌNH THƯỜNG */
#define UI_COL_SOIL         lv_color_hex(0x4ADE80)  /* Green 400  (#4ADE80): biểu thị Độ ẩm đất (%) ở mức khỏe mạnh (>=30%) */
#define UI_COL_WARN         lv_color_hex(0xFACC15)  /* Yellow 400 (#FACC15): cảnh báo mức trung (ESP32 offline, gợi ý nhập liệu) */
#define UI_COL_DANGER       lv_color_hex(0xEF4444)  /* Red 500    (#EF4444): báo động đỏ (Đất khô <30%, lỗi cảm biến, mất kết nối) */
#define UI_COL_OK           lv_color_hex(0x22C55E)  /* Green 500  (#22C55E): trạng thái tốt (HAPPY - Đủ nước) & máy bơm ĐANG BẬT */
#define UI_COL_OFF          lv_color_hex(0x4B5563)  /* Gray 600   (#4B5563): trạng thái tắt (AUTO: TẮT / TƯỚI: OFF) trên màn điều khiển */

/* ============================================================================
 * 4. THÔNG SỐ HÌNH HỌC THẺ (RADIUS & BORDER WIDTH)
 * ----------------------------------------------------------------------------
 * Dùng trong helper create_card() và update_menu_highlight() để đảm bảo mọi
 * thẻ trên 10 màn hình có phong cách bo góc và độ dày viền đồng nhất.
 * ============================================================================ */
#define UI_CARD_RADIUS      8  /* Bán kính bo tròn 4 góc thẻ (8 px) tạo cảm giác hiện đại, gọn mắt */
#define UI_CARD_BORDER_W    1  /* Độ dày viền chuẩn (1 px) khi thẻ không được chọn */
#define UI_SEL_BORDER_W     2  /* Độ dày viền tăng cường (2 px) khi thẻ đang được chọn (focus highlight) */

/* ============================================================================
 * 5. TỌA ĐỘ PHÂN VÙNG MÀN HÌNH CHÍNH — IDLE SCREEN (Architect.md §7.4)
 * ----------------------------------------------------------------------------
 * Chia chiều dọc 240 px thành 3 băng ngang rõ ràng (tổng chiếm Y = 4..238):
 *   - Vùng trên (TOP):  Y = 4..66   (H = 62)  -> 3 thẻ cảm biến (Nhiệt, Ẩm KK, Ẩm Đất)
 *   - Kẻ phân cách 1:   Y = 70      (H = 1)
 *   - Vùng giữa (MID):  Y = 72..188 (H = 116) -> Khuôn mặt biểu cảm 76x76 + Pill Mode/Bơm
 *   - Kẻ phân cách 2:   Y = 190     (H = 1)
 *   - Vùng dưới (BOT):  Y = 194..238(H = 44)  -> Ngày tháng Tiếng Việt + Giờ + "[OK] Menu"
 * ============================================================================ */
#define UI_IDLE_TOP_Y       4    /* Tọa độ Y bắt đầu hàng 3 thẻ cảm biến trên cùng */
#define UI_IDLE_TOP_H       62   /* Chiều cao mỗi thẻ cảm biến (đủ chứa nhãn 14px + giá trị 18px) */
#define UI_IDLE_MID_Y       72   /* Tọa độ Y bắt đầu vùng thân giữa (khuôn mặt + pill trạng thái) */
#define UI_IDLE_MID_H       116  /* Chiều cao vùng thân giữa (72 + 116 = 188, chừa 2px tới kẻ Y=190) */
#define UI_IDLE_BOT_Y       194  /* Tọa độ Y bắt đầu vùng chân trang (đồng hồ thời gian thực) */
#define UI_IDLE_BOT_H       44   /* Chiều cao vùng chân trang (194 + 44 = 238, chừa lề dưới 2px) */

/* ============================================================================
 * 6. TỌA ĐỘ PHÂN VÙNG MÀN HÌNH BIỂU ĐỒ — CHART VIEW (Architect.md §7.5)
 * ----------------------------------------------------------------------------
 * Tối ưu diện tích vẽ đường cong lv_chart 120 điểm trên khung 320x240:
 *   - Tiêu đề (Header): Y = 0..28, kẻ ngang phân cách tại Y = 30
 *   - Trục Y bên trái:  X = 2..38  (rộng 38 px đủ hiển thị 3 chữ số "100")
 *   - Hộp đồ thị chính: X = 40..312 (W = 272), Y = 34..182 (H = 148)
 *   - Nhãn trục X:      Y = 185 (6 mốc thời gian HH:MM hoặc DD/MM)
 *   - Kẻ ngang & Footer:Y = 206 (line), Y = 212 (ngày/khoảng xem & Cuối/Min/Max)
 * ============================================================================ */
#define UI_CHART_HDR_H      28   /* Chiều cao vùng tiêu đề trên cùng của màn hình biểu đồ */
#define UI_CHART_BOX_X      40   /* Lề trái hộp lv_chart (chừa 40 px cho 3 nhãn trục Y: Max/Mid/Min) */
#define UI_CHART_BOX_Y      34   /* Lề trên hộp lv_chart (nằm dưới đường kẻ header Y=30 khoảng 4 px) */
#define UI_CHART_BOX_W      272  /* Chiều rộng hộp lv_chart (40 + 272 = 312, chừa lề phải 8 px) */
#define UI_CHART_BOX_H      148  /* Chiều cao hộp lv_chart (34 + 148 = 182, chừa chỗ trục X & footer) */
#define UI_CHART_FTR_Y      212  /* Tọa độ Y dòng chân trang hiển thị ngày và thống kê Min/Max/Cuối */

#endif /* UI_THEME_H */
