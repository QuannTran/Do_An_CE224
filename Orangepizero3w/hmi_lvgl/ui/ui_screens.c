/*
 * ============================================================================
 * FILE:        ui_screens.c
 * MODULE:      CE224 v2 HMI — Máy trạng thái Menu & 10 Màn hình LVGL v9
 * ĐỘ PHÂN GIẢI:320x240 Landscape (ILI9341/ILI9342 SPI DMA — RGB565)
 *
 * VAI TRÒ:
 *   Hiện thực toàn bộ giao diện người dùng nhúng (HMI) theo kiến trúc CE224 v2
 *   chuẩn công nghiệp: cấp phát tĩnh 10 màn hình một lần duy nhất khi khởi động,
 *   vận hành máy trạng thái 4 nút bấm (UP/DOWN/OK/ESC), hiển thị telemetry thời
 *   gian thực với cơ chế Fail-Safe (phát hiện mất kết nối ESP32 > 15s & lỗi cảm
 *   biến), điều khiển bơm trực tiếp qua TCP server (không qua Python/SQLite), và
 *   vẽ biểu đồ lịch sử 120 điểm đọc nguyên tử từ RAM tmpfs.
 *
 * KIẾN TRÚC 3 MẶT PHẲNG DỮ LIỆU TƯƠNG TÁC VỚI UI:
 *   1. Real-Time Telemetry Plane (Đọc mỗi 250 ms hoặc theo sự kiện SENSOR_UPD):
 *      [ESP32] ─TCP─► [ce224_tcp_server] ─C11 Atomic Write─► [/dev/shm/ce224_shm (128B)]
 *                                                                    │
 *                                                 (ipc_read_shm_snapshot, Seqlock)
 *                                                                    ▼
 *                                                             [ui_screens.c]
 *   2. Safety-Critical Control Plane (Phản hồi ACK < 50 ms, bỏ qua Python/SQLite):
 *      [Nút UP/DN/OK] ─► [ui_screens.c] ─SOCK_STREAM─► [/run/ce224/ctrl.sock]
 *                                                                    │
 *                                                        [ce224_tcp_server] ─► [ESP32]
 *   3. History / Chart Plane (Không làm chậm vòng lặp LVGL):
 *      [Picker OK] ─SOCK_STREAM─► [/run/ce224/db.sock] ─► [Database_manager.py]
 *                                                               │ (SQLite WAL)
 *                                                               ▼ (atomic rename)
 *      [ui_screens.c] ◄─(CRC32 verify)─ [/run/ce224/chart.bin (600B)]
 *            ▲
 *            └────────── DGRAM wakeup (CHART_READY/ERR) ◄─ [/run/ce224/hmi.sock]
 *
 * AN TOÀN HIỂN THỊ (FAIL-SAFE UI):
 *   - Dùng đồng hồ đơn điệu CLOCK_MONOTONIC (sensor_mono_ms) đối chiếu với
 *     now_ms để phát hiện ESP32 OFFLINE quá 15 giây (CE224_ESP_STALE_MS),
 *     hoàn toàn miễn nhiễm với bước nhảy đồng hồ hệ thống khi NTP đồng bộ.
 *   - Khi phát hiện mất kết nối hoặc cờ CE224_FLAG_SENSOR_FAULT (NaN/Inf, vượt
 *     biên vật lý, nghi tuột dây cảm biến đất), lập tức chuyển khuôn mặt sang
 *     FACE_FAULT màu đỏ và ẩn giá trị cũ để người vận hành không bị đánh lừa.
 *
 * QUAN HỆ VỚI CÁC FILE KHÁC:
 *   - ui_screens.h  : Khai báo enum ui_state_t và 5 hàm API công khai.
 *   - ui_theme.h    : Cung cấp toàn bộ Design Tokens (font VN, màu sắc, tọa độ).
 *   - ce224_ipc.h / src/ipc_client.c : Tầng IPC đọc SHM, đọc chart.bin, gọi socket.
 *   - btn_irq.h / src/btn_irq.c      : Driver nút nhấn phần cứng (evdev/libgpiod).
 *   - src/main.c                     : Vòng lặp chính LVGL bơm sự kiện & tick.
 * ============================================================================
 */

#include "ui_screens.h"  /* API công khai & enum ui_state_t (10 trạng thái màn hình) */
#include "ui_theme.h"    /* Design tokens: font Tiếng Việt, bảng màu, tọa độ 320x240 */

#include <stdio.h>       /* Hỗ trợ kiểu/hàm định dạng chuẩn C (nếu cần) */
#include <string.h>      /* Cung cấp memset(), memcpy() thao tác bộ nhớ an toàn */
#include <time.h>        /* Cung cấp time(), localtime_r(), struct tm cho đồng hồ IDLE */

/* ============================================================================
 * HẰNG SỐ THỜI GIAN VÀ NGƯỠNG CẢNH BÁO CỤC BỘ
 * ============================================================================ */
#define CHART_LOAD_TIMEOUT_MS   5000ULL  /* Thời gian chờ tối đa (5 giây) cho truy vấn SQLite từ ce224-db trước khi báo timeout */
#define SHM_SYNC_PERIOD_MS      250ULL   /* Chu kỳ quét dự phòng SHM & chart.bin (4 Hz = 250 ms) trong ui_screens_tick() */
#define SOIL_DRY_WARN_THRESH    30.0f    /* Ngưỡng độ ẩm đất khô (< 30.0%): tô đỏ số độ ẩm đất trên màn hình IDLE */

/* ============================================================================
 * BẢNG ÁNH XẠ THỨ TRONG TUẦN SANG TIẾNG VIỆT
 * ----------------------------------------------------------------------------
 * Khớp chuẩn trường tm_wday của struct tm trong POSIX/C:
 *   0 = Chủ Nhật, 1 = Thứ Hai, ..., 6 = Thứ Bảy.
 * Lưu trong phân vùng hằng .rodata (static const) — không tiêu tốn RAM động.
 * ============================================================================ */
static const char * const g_vn_weekdays[7] = {
    "Chủ Nhật", "Thứ Hai", "Thứ Ba", "Thứ Tư",
    "Thứ Năm",  "Thứ Sáu", "Thứ Bảy"
};

/* ============================================================================
 * NGỮ CẢNH TRẠNG THÁI & CÂY WIDGET TOÀN CỤC (STATIC SINGLETON CONTEXT)
 * ----------------------------------------------------------------------------
 * Gom toàn bộ biến trạng thái FSM, dữ liệu IPC và con trỏ widget LVGL của 10
 * màn hình vào 1 struct tĩnh duy nhất (Zero-malloc sau init, tránh biến rời rạc).
 * ============================================================================ */
typedef struct {
    /* --- Biến điều khiển Máy trạng thái hữu hạn (FSM) & con trỏ menu --- */
    ui_state_t         state;             /* Trạng thái màn hình đang hiển thị hiện tại (0..9) */
    ui_state_t         chart_back_state;  /* Màn picker cần quay lại khi bấm ESC trong CHART_LOADING (TIME_PICK hoặc DAYS_PICK) */
    uint8_t            main_idx;          /* Con trỏ mục đang chọn ở MAIN_MENU: 0 = Xem Data, 1 = Tưới Cây */
    uint8_t            chart_idx;         /* Con trỏ mục đang chọn ở CHART_MENU: 0 = Nhiệt độ, 1 = Ẩm KK, 2 = Ẩm Đất */
    uint8_t            range_idx;         /* Con trỏ mục đang chọn ở CHART_RANGE_MENU: 0 = Một thời gian, 1 = Theo số ngày */
    uint8_t            water_idx;         /* Con trỏ mục đang chọn ở WATERING_MENU: 0 = Thủ công, 1 = Tự động */
    uint8_t            pick_hh;           /* Giá trị Giờ đang chọn ở TIME_PICK (0..23) */
    uint8_t            pick_mm;           /* Giá trị Phút đang chọn ở TIME_PICK (0..59) */
    uint8_t            pick_ss;           /* Giá trị Giây đang chọn ở TIME_PICK (0..59) */
    uint8_t            pick_field;        /* Trường đang focus ở TIME_PICK: 0 = Giờ, 1 = Phút, 2 = Giây */
    uint8_t            pick_days;         /* Số ngày lịch sử đang chọn ở DAYS_PICK (1..30 ngày) */
    ce224_chart_type_t req_chart_type;    /* Loại biểu đồ người dùng vừa chọn để gửi truy vấn tới Database_manager.py */
    uint32_t           prev_chart_seq;    /* Số thứ tự chart_seq trước khi gửi yêu cầu, dùng phát hiện chart.bin mới khi polling */
    uint64_t             load_start_ms;   /* Mốc CLOCK_MONOTONIC (ms) bắt đầu vào CHART_LOADING (0 = đã dừng đếm timeout) */
    uint64_t             last_shm_ms;     /* Mốc CLOCK_MONOTONIC (ms) của lần đồng bộ SHM định kỳ gần nhất */
    uint64_t             last_now_ms;     /* Mốc CLOCK_MONOTONIC (ms) mới nhất nhận từ ui_screens_tick() */
    time_t               last_clock_sec;  /* Giá trị epoch (giây) lần cập nhật đồng hồ IDLE gần nhất để chỉ vẽ lại khi đổi giây */

    /* --- Bản sao dữ liệu cảm biến (128B Atomic SHM) & biểu đồ (600B tmpfs chart.bin) --- */
    ce224_shm_snapshot_t shm;             /* Bản chụp không-atomic của /dev/shm/ce224_shm đọc qua C11 Acquire Seqlock */
    ce224_chart_blob_t   chart_blob;      /* Khối dữ liệu 120 điểm biểu đồ đã vượt qua kiểm tra Magic & IEEE CRC32 */
    bool                 has_shm;         /* Cờ báo đã từng đọc thành công ít nhất 1 bản chụp SHM hợp lệ */
    bool                 has_chart;       /* Cờ báo đã từng đọc thành công ít nhất 1 file chart.bin hợp lệ */
    bool                 local_auto;      /* Trạng thái chế độ TỰ ĐỘNG hiện hành hiển thị trên UI (đồng bộ từ SHM & ACK) */
    bool                 local_motor;     /* Trạng thái máy BƠM hiện hành hiển thị trên UI (true = ON, false = OFF) */
    bool                 ctrl_err;        /* Cờ báo lỗi truyền lệnh điều khiển tới /run/ce224/ctrl.sock (không có ACK) */
    bool                 last_stale_state;/* Trạng thái stale kỳ trước để bắt cạnh chuyển đổi ONLINE <-> OFFLINE (>15s) */
    uint32_t             last_shm_seq;    /* Số thứ tự seq của SHM kỳ trước nhằm tránh vẽ lại LVGL khi dữ liệu chưa đổi */

    /* --- Con trỏ gốc tới 10 màn hình LVGL (cấp phát tĩnh 1 lần lúc boot) --- */
    lv_obj_t *scr_idle;                   /* Màn 0: Màn hình chính IDLE (cảm biến, khuôn mặt, mode/bơm, đồng hồ) */
    lv_obj_t *scr_main_menu;              /* Màn 1: Menu chính (Xem Data / Tưới Cây) */
    lv_obj_t *scr_chart_menu;             /* Màn 2: Menu chọn loại biểu đồ (Nhiệt / Ẩm KK / Ẩm Đất) */
    lv_obj_t *scr_chart_range;            /* Màn 3: Menu chọn khung thời gian (HH:MM:SS / Số ngày) */
    lv_obj_t *scr_chart_time;             /* Màn 4: Bộ chọn mốc thời gian trong ngày HH:MM:SS */
    lv_obj_t *scr_chart_days;             /* Màn 5: Bộ chọn số ngày xem biểu đồ (1..30 ngày) */
    lv_obj_t *scr_chart_load;             /* Màn 6: Màn hình chờ Spinner / thông báo lỗi truy vấn SQLite */
    lv_obj_t *scr_chart_view;             /* Màn 7: Màn hiển thị đồ thị lv_chart 120 điểm */
    lv_obj_t *scr_water_menu;             /* Màn 8: Menu chọn chế độ tưới (Thủ công / Tự động) */
    lv_obj_t *scr_water_ctrl;             /* Màn 9: Màn điều khiển & giám sát tưới trực tiếp */

    /* --- Các widget động trên màn hình IDLE (UI_STATE_IDLE) --- */
    lv_obj_t *lbl_idle_temp;              /* Nhãn giá trị Nhiệt độ (°C) trên thẻ góc trái */
    lv_obj_t *lbl_idle_air;               /* Nhãn giá trị Độ ẩm không khí (%) trên thẻ giữa */
    lv_obj_t *lbl_idle_soil;              /* Nhãn giá trị Độ ẩm đất (%) trên thẻ góc phải */
    lv_obj_t *face_ring;                  /* Vòng tròn viền khuôn mặt biểu cảm (76x76 px) */
    lv_obj_t *face_eye_l;                 /* Chấm tròn mắt trái bên trong khuôn mặt */
    lv_obj_t *face_eye_r;                 /* Chấm tròn mắt phải bên trong khuôn mặt */
    lv_obj_t *face_mouth;                 /* Cung tròn lv_arc biểu diễn miệng (cười / buồn / mếu) */
    lv_obj_t *lbl_face_state;             /* Nhãn mô tả trạng thái cây/lỗi bên phải khuôn mặt */
    lv_obj_t *pill_idle_mode;             /* Thẻ pill hiển thị chế độ tưới (TỰ ĐỘNG / THỦ CÔNG) */
    lv_obj_t *lbl_idle_mode;              /* Chữ bên trong pill chế độ tưới trên màn IDLE */
    lv_obj_t *pill_idle_pump;             /* Thẻ pill hiển thị trạng thái máy bơm (ĐANG BẬT / ĐANG TẮT) */
    lv_obj_t *lbl_idle_pump;              /* Chữ bên trong pill máy bơm trên màn IDLE */
    lv_obj_t *lbl_idle_date;              /* Nhãn ngày tháng Tiếng Việt ("Thứ ..., DD/MM/YYYY") */
    lv_obj_t *lbl_idle_time;              /* Nhãn đồng hồ số thời gian thực ("HH:MM:SS") */

    /* --- Mảng con trỏ thẻ mục chọn cho 4 màn hình Menu (phục vụ tô sáng focus) --- */
    lv_obj_t *main_items[2];              /* 2 thẻ mục trên MAIN_MENU */
    lv_obj_t *chart_items[3];             /* 3 thẻ mục trên CHART_MENU */
    lv_obj_t *range_items[2];             /* 2 thẻ mục trên CHART_RANGE_MENU */
    lv_obj_t *water_items[2];             /* 2 thẻ mục trên WATERING_MENU */

    /* --- Các widget trên màn hình chọn giờ (UI_STATE_CHART_TIME_PICK) --- */
    lv_obj_t *lbl_time_chart_name;        /* Dòng phụ nêu rõ đại lượng biểu đồ đang chọn mốc giờ */
    lv_obj_t *time_cards[3];              /* 3 ô thẻ số tương ứng [0]=Giờ, [1]=Phút, [2]=Giây */
    lv_obj_t *lbl_time_vals[3];           /* 3 nhãn số 2 chữ số ("00".."23"/"59") nằm trong 3 ô thẻ */
    lv_obj_t *lbl_time_field;             /* Dòng nhắc vàng cho biết đang chỉnh trường nào [1/3..3/3] */

    /* --- Các widget trên màn hình chọn số ngày (UI_STATE_CHART_DAYS_PICK) --- */
    lv_obj_t *lbl_days_chart_name;        /* Dòng phụ nêu rõ đại lượng biểu đồ đang chọn số ngày */
    lv_obj_t *lbl_days_val;               /* Nhãn số lớn hiển thị "01 ngày" .. "30 ngày" */

    /* --- Các widget trên màn hình chờ tải dữ liệu (UI_STATE_CHART_LOADING) --- */
    lv_obj_t *spinner_load;               /* Vòng xoay lv_spinner (ẩn đi khi chuyển sang thông báo lỗi) */
    lv_obj_t *lbl_load_msg;               /* Thông điệp chính ("Vui lòng chờ..." hoặc thông báo lỗi) */
    lv_obj_t *lbl_load_sub;               /* Thông điệp phụ hướng dẫn kiểm tra service / nhấn ESC */

    /* --- Các widget trên màn hình xem biểu đồ (UI_STATE_CHART_VIEW) --- */
    lv_obj_t          *lbl_chart_title;   /* Tiêu đề loại biểu đồ ở đầu màn hình */
    lv_obj_t          *chart_obj;         /* Widget biểu đồ đường lv_chart chính (272x148 px) */
    lv_chart_series_t *chart_ser;         /* Chuỗi dữ liệu (series) duy nhất vẽ đường cong giá trị */
    lv_obj_t          *lbl_y_max;         /* Nhãn biên trên trục Y (giá trị vmax) */
    lv_obj_t          *lbl_y_mid;         /* Nhãn điểm giữa trục Y ((vmin + vmax) / 2) */
    lv_obj_t          *lbl_y_min;         /* Nhãn biên dưới trục Y (giá trị vmin) */
    lv_obj_t          *lbl_x_ticks[CE224_CHART_X_TICKS]; /* 6 nhãn mốc thời gian dọc trục X */
    lv_obj_t          *lbl_chart_date;    /* Nhãn ngày/khoảng thời gian ở góc trái dưới */
    lv_obj_t          *lbl_chart_stats;   /* Nhãn thống kê "Cuối:... Min:... Max:..." ở góc phải dưới */

    /* --- Các widget trên màn hình điều khiển tưới (UI_STATE_WATERING_CONTROL) --- */
    lv_obj_t *pill_ctrl_auto;             /* Khối trạng thái chế độ AUTO: BẬT / TẮT (góc trái trên) */
    lv_obj_t *lbl_ctrl_auto;              /* Chữ bên trong khối AUTO */
    lv_obj_t *pill_ctrl_pump;             /* Khối trạng thái máy bơm TƯỚI: ON / OFF (góc phải trên) */
    lv_obj_t *lbl_ctrl_pump;              /* Chữ bên trong khối máy bơm */
    lv_obj_t *lbl_ctrl_temp;              /* Dòng hiển thị Nhiệt độ trực tiếp trong hộp cảm biến */
    lv_obj_t *lbl_ctrl_air;               /* Dòng hiển thị Độ ẩm không khí trong hộp cảm biến */
    lv_obj_t *lbl_ctrl_soil;              /* Dòng hiển thị Độ ẩm đất trong hộp cảm biến */
    lv_obj_t *lbl_ctrl_thresh;            /* Dòng thông báo trạng thái / cảnh báo offline / lỗi ACK */
} ui_ctx_t;

/* Thực thể ngữ cảnh giao diện duy nhất (nằm trong phân vùng .bss, khởi tạo 0 lúc tải) */
static ui_ctx_t g_ui;

/* ============================================================================
 * NHÓM HÀM PHỤ TRỢ DỰNG WIDGET LVGL CƠ BẢN (STATIC INTERNAL HELPERS)
 * ----------------------------------------------------------------------------
 * Đóng gói cấu hình phong cách lặp lại (màu nền, viền, bỏ thanh cuộn, font VN)
 * giúp mã dựng 10 màn hình gọn gàng, nhất quán với design tokens tại ui_theme.h.
 * ============================================================================ */

/**
 * @brief  Trả về tên Tiếng Việt rút gọn kèm đơn vị cho từng loại biểu đồ.
 * @param  t  Mã loại biểu đồ (CHART_TEMP / CHART_AIR_HUM / CHART_SOIL_HUM).
 * @return Con trỏ chuỗi hằng tĩnh dùng trên tiêu đề phụ màn chọn giờ & chọn ngày.
 */
static const char *chart_short_name(ce224_chart_type_t t)
{
    switch (t) {
    case CHART_AIR_HUM:
        return "Độ Ẩm Không Khí (%)";
    case CHART_SOIL_HUM:
        return "Độ Ẩm Đất (%)";
    case CHART_TEMP:
    default:
        /* Nhánh mặc định đảm bảo luôn trả chuỗi hợp lệ (không trả NULL) */
        return "Nhiệt Độ (°C)";
    }
}

/**
 * @brief  Tạo một màn hình gốc LVGL trống (parent = NULL) kích thước 320x240.
 * @return Con trỏ lv_obj_t tới màn hình mới đã cấu hình nền đen, không viền/cuộn.
 */
static lv_obj_t *create_base_screen(void)
{
    /* lv_obj_create(NULL) tạo đối tượng màn hình gốc độc lập (screen object) */
    lv_obj_t *scr = lv_obj_create(NULL);
    /* Tắt cờ SCROLLABLE để giao diện nhúng dùng nút bấm không bị trượt lệch khung */
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    /* Tô nền đen tuyền UI_COL_BG với độ đục 100% (LV_OPA_COVER) */
    lv_obj_set_style_bg_color(scr, UI_COL_BG, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);
    /* Xóa sạch viền và padding mặc định của theme LVGL để đặt tọa độ tuyệt đối chính xác từng pixel */
    lv_obj_set_style_border_width(scr, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(scr, 0, LV_PART_MAIN);
    return scr;
}

/**
 * @brief  Tạo thẻ bo góc chuẩn (Card) để chứa thông số cảm biến hoặc mục menu.
 * @param  parent  Đối tượng cha (thường là một màn hình scr_*).
 * @param  x, y    Tọa độ góc trên-trái theo pixel trong hệ tọa độ của parent.
 * @param  w, h    Chiều rộng và chiều cao của thẻ (pixel).
 * @return Con trỏ lv_obj_t tới thẻ đã áp sẵn màu nền, viền 1 px và bo góc 8 px.
 */
static lv_obj_t *create_card(lv_obj_t *parent, int32_t x, int32_t y,
                             int32_t w, int32_t h)
{
    lv_obj_t *obj = lv_obj_create(parent);
    /* Khóa cuộn nội bộ để không sinh thanh scrollbar khi chữ sát mép thẻ */
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    /* Đặt vị trí và kích thước tuyệt đối trên lưới 320x240 */
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    /* Áp nền tối Slate 900 và độ đục tuyệt đối */
    lv_obj_set_style_bg_color(obj, UI_COL_CARD, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, LV_PART_MAIN);
    /* Áp viền mặc định (trạng thái chưa chọn) và bo góc UI_CARD_RADIUS = 8 px */
    lv_obj_set_style_border_color(obj, UI_COL_BORDER, LV_PART_MAIN);
    lv_obj_set_style_border_width(obj, UI_CARD_BORDER_W, LV_PART_MAIN);
    lv_obj_set_style_radius(obj, UI_CARD_RADIUS, LV_PART_MAIN);
    /* Loại bỏ padding mặc định để con trỏ tọa độ các label con khớp 1-1 */
    lv_obj_set_style_pad_all(obj, 0, LV_PART_MAIN);
    return obj;
}

/**
 * @brief  Tạo nhãn văn bản Tiếng Việt (lv_label) với vị trí, font và màu chỉ định.
 * @param  parent  Widget cha chứa nhãn.
 * @param  x, y    Tọa độ góc trên-trái tương đối so với parent.
 * @param  font    Con trỏ tới bộ font Tiếng Việt tĩnh (UI_FONT_SMALL/MEDIUM/LARGE).
 * @param  col     Màu chữ RGB888 từ ui_theme.h.
 * @param  text    Chuỗi UTF-8 khởi tạo ban đầu.
 * @return Con trỏ lv_obj_t tới nhãn vừa dựng.
 */
static lv_obj_t *create_label(lv_obj_t *parent, int32_t x, int32_t y,
                              const lv_font_t *font, lv_color_t col,
                              const char *text)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_obj_set_pos(lbl, x, y);
    lv_obj_set_style_text_font(lbl, font, LV_PART_MAIN);
    lv_obj_set_style_text_color(lbl, col, LV_PART_MAIN);
    /* Gán chuỗi UTF-8 hiển thị ban đầu (LVGL tự sao chép vào bộ nhớ nội bộ của label) */
    lv_label_set_text(lbl, text);
    return lbl;
}

/**
 * @brief  Vẽ đường kẻ ngang mảnh 1 pixel ngăn cách các phân vùng giao diện.
 * @param  parent  Màn hình cha cần vẽ đường kẻ.
 * @param  y       Tọa độ trục tung (pixel) đặt đường kẻ (căn lề trái/phải 4 px).
 */
static void create_hline(lv_obj_t *parent, int32_t y)
{
    /* Dùng lv_obj hình chữ nhật cao 1 px thay vì lv_line để nhẹ RAM & render nhanh */
    lv_obj_t *line = lv_obj_create(parent);
    lv_obj_remove_flag(line, LV_OBJ_FLAG_SCROLLABLE);
    /* Kéo dài từ X = 4 đến X = 316 (rộng UI_SCR_W - 8 = 312 px) */
    lv_obj_set_pos(line, 4, y);
    lv_obj_set_size(line, UI_SCR_W - 8, 1);
    lv_obj_set_style_bg_color(line, UI_COL_DIVIDER, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(line, 0, LV_PART_MAIN);
}

/**
 * @brief  Dựng khung chuẩn Header (tiêu đề trên) & Footer (gợi ý phím dưới) cho menu.
 * @param  scr    Màn hình menu đích.
 * @param  title  Chuỗi tiêu đề in hoa căn giữa tại Y = 8 (cỡ 18 px).
 * @param  hint   Chuỗi hướng dẫn nút bấm căn giữa tại Y = 218 (cỡ 14 px).
 */
static void create_menu_header(lv_obj_t *scr, const char *title, const char *hint)
{
    /* Tiêu đề đầu trang trải rộng hết 320 px để căn giữa chính xác */
    lv_obj_t *hdr = create_label(scr, 0, 8, UI_FONT_MEDIUM, UI_COL_TEXT_TITLE, title);
    lv_obj_set_width(hdr, UI_SCR_W);
    lv_obj_set_style_text_align(hdr, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    /* Đường kẻ ngang phân tách tiêu đề khỏi vùng thân danh sách (Y = 36) */
    create_hline(scr, 36);

    /* Đường kẻ ngang phân tách vùng thân khỏi thanh gợi ý phím tắt dưới đáy (Y = 212) */
    create_hline(scr, 212);
    /* Dòng chú thích phím tắt [UP/DOWN] [OK] [ESC] căn giữa ở đáy màn hình */
    lv_obj_t *ftr = create_label(scr, 0, 218, UI_FONT_SMALL, UI_COL_TEXT_MUTED, hint);
    lv_obj_set_width(ftr, UI_SCR_W);
    lv_obj_set_style_text_align(ftr, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
}

/**
 * @brief  Cập nhật hiệu ứng tô sáng (Focus Highlight) cho mảng các thẻ chọn.
 * @param  items     Mảng con trỏ tới các thẻ card (menu item hoặc 3 ô HH/MM/SS).
 * @param  count     Số lượng phần tử hợp lệ trong mảng items (vòng lặp hữu hạn).
 * @param  selected  Chỉ số phần tử đang được chọn (0 .. count-1).
 */
static void update_menu_highlight(lv_obj_t * const items[], uint8_t count,
                                  uint8_t selected)
{
    uint8_t i;
    /* Duyệt tuần tự toàn bộ mảng thẻ, tô nổi bật mục trùng chỉ số selected */
    for (i = 0U; i < count; i++) {
        bool sel = (i == selected);
        /* Mục được chọn đổi sang nền xanh Cyan đậm (UI_COL_CARD_SEL), mục khác về Slate 900 */
        lv_obj_set_style_bg_color(items[i], sel ? UI_COL_CARD_SEL : UI_COL_CARD,
                                  LV_PART_MAIN);
        /* Mục được chọn đổi màu viền sáng Cyan 500 (UI_COL_BORDER_SEL) */
        lv_obj_set_style_border_color(items[i],
                                      sel ? UI_COL_BORDER_SEL : UI_COL_BORDER,
                                      LV_PART_MAIN);
        /* Tăng độ dày viền từ 1 px lên 2 px để dễ nhận diện ngay cả khi ánh sáng chói */
        lv_obj_set_style_border_width(items[i],
                                      sel ? UI_SEL_BORDER_W : UI_CARD_BORDER_W,
                                      LV_PART_MAIN);
    }
}

/* ============================================================================
 * NHÓM HÀM CẬP NHẬT TRẠNG THÁI GIAO DIỆN PICKER, KHUÔN MẶT & CẢM BIẾN / BƠM
 * ----------------------------------------------------------------------------
 * Chịu trách nhiệm đồng bộ hóa trạng thái nội bộ (g_ui) lên các widget LVGL,
 * đồng thời thi hành chính sách Fail-Safe UI (mất kết nối > 15s / lỗi cảm biến).
 * ============================================================================ */

/**
 * @brief  Cập nhật hiển thị cho màn hình chọn mốc giờ HH:MM:SS (TIME_PICK).
 * @details
 *   - Cập nhật tên loại biểu đồ đang truy vấn.
 *   - Đổ giá trị số 2 chữ số (zero-padded) cho 3 ô Giờ / Phút / Giây.
 *   - Tô sáng ô đang được chỉnh (g_ui.pick_field) và đổi chuỗi gợi ý tương ứng.
 */
static void refresh_time_picker_ui(void)
{
    /* Mảng gợi ý tĩnh tương ứng 3 bước chỉnh: 0=Giờ, 1=Phút, 2=Giây */
    static const char * const field_hints[3] = {
        "Đang chỉnh: GIỜ (00-23) [1/3]",
        "Đang chỉnh: PHÚT (00-59) [2/3]",
        "Đang chỉnh: GIÂY (00-59) [3/3 -> Xem]"
    };

    /* Cập nhật dòng phụ báo rõ loại cảm biến nào sẽ được vẽ từ mốc HH:MM:SS -> hiện tại */
    lv_label_set_text_fmt(g_ui.lbl_time_chart_name, "%s | Từ mốc -> Hiện tại",
                          chart_short_name(g_ui.req_chart_type));
    /* Định dạng 2 chữ số cố định "%02u" cho 3 ô Giờ, Phút, Giây */
    lv_label_set_text_fmt(g_ui.lbl_time_vals[0], "%02u", (unsigned int)g_ui.pick_hh);
    lv_label_set_text_fmt(g_ui.lbl_time_vals[1], "%02u", (unsigned int)g_ui.pick_mm);
    lv_label_set_text_fmt(g_ui.lbl_time_vals[2], "%02u", (unsigned int)g_ui.pick_ss);

    /* Chuyển khung viền Cyan sáng sang ô đang chỉnh (0, 1 hoặc 2) */
    update_menu_highlight(g_ui.time_cards, 3U, g_ui.pick_field);
    /* Phép chia dư % 3U phòng thủ chống truy cập ngoài biên mảng field_hints[3] */
    lv_label_set_text(g_ui.lbl_time_field,
                      field_hints[g_ui.pick_field % 3U]);
}

/**
 * @brief  Cập nhật hiển thị cho màn hình chọn số ngày lịch sử (DAYS_PICK: 1..30).
 */
static void refresh_days_picker_ui(void)
{
    /* Hiển thị đại lượng biểu đồ kèm chú thích cửa sổ "N ngày trước -> Nay" */
    lv_label_set_text_fmt(g_ui.lbl_days_chart_name, "%s | N ngày trước -> Nay",
                          chart_short_name(g_ui.req_chart_type));
    /* Hiển thị số ngày với định dạng 2 chữ số (vd: "01 ngày" .. "30 ngày") */
    lv_label_set_text_fmt(g_ui.lbl_days_val, "%02u ngày",
                          (unsigned int)g_ui.pick_days);
}

/**
 * @brief  Vẽ lại biểu cảm khuôn mặt vector (vòng mặt, 2 mắt, cung miệng, chữ trạng thái).
 * @param  fs            Mã trạng thái khuôn mặt (HAPPY / SAD / HOT / FAULT / NORMAL).
 * @param  override_txt  Chuỗi mô tả ưu tiên ghi đè nhãn mặc định (vd: chuỗi chẩn đoán từ
 *                       SHM status_text hoặc "MẤT KẾT NỐI ESP32"); truyền NULL nếu dùng mặc định.
 * @details
 *   Trong hệ tọa độ góc của lv_arc (0° = hướng 3 giờ, quay theo chiều kim đồng hồ):
 *     - Cung dưới (20°..160° hoặc 40°..140°): tạo nét miệng CƯỜI vòng xuống.
 *     - Cung trên (180°..360° hoặc 200°..340°): tạo nét miệng MẾU / BUỒN vòng lên,
 *       kết hợp dịch Y của face_mouth xuống thấp hơn (24 -> 40/42) để cân đối trong vòng 76x76.
 */
static void update_face_widget(ce224_face_state_t fs, const char *override_txt)
{
    lv_color_t  col;
    const char *label_txt;

    switch (fs) {
    case FACE_HAPPY:
        /* Đủ nước (soil > 60%): màu xanh lá tươi + miệng cười rộng (20°..160°) */
        col       = UI_COL_OK;
        label_txt = "HAPPY - Đủ nước";
        lv_obj_set_pos(g_ui.face_mouth, 14, 24);
        lv_arc_set_angles(g_ui.face_mouth, 20, 160);
        break;
    case FACE_SAD:
        /* Khát nước (soil < 30%): màu đỏ cảnh báo + miệng mếu ngược (200°..340°) */
        col       = UI_COL_DANGER;
        label_txt = "KHÁT NƯỚC!";
        lv_obj_set_pos(g_ui.face_mouth, 14, 42);
        lv_arc_set_angles(g_ui.face_mouth, 200, 340);
        break;
    case FACE_HOT:
        /* Nhiệt độ cao (> 35°C): màu cam nóng + cung miệng lo lắng rộng (190°..350°) */
        col       = UI_COL_TEMP;
        label_txt = "NÓNG (>35°C)";
        lv_obj_set_pos(g_ui.face_mouth, 14, 40);
        lv_arc_set_angles(g_ui.face_mouth, 190, 350);
        break;
    case FACE_FAULT:
        /* Lỗi cảm biến hoặc mất kết nối ESP32: màu đỏ + vòm mếu hẳn (180°..360°) */
        col       = UI_COL_DANGER;
        /* Nếu có chuỗi lỗi chi tiết (không rỗng) thì ưu tiên hiển thị để dễ khoanh vùng sự cố */
        label_txt = (override_txt && override_txt[0] != '\0')
                        ? override_txt
                        : "LỖI / MẤT ESP32!";
        lv_obj_set_pos(g_ui.face_mouth, 14, 42);
        lv_arc_set_angles(g_ui.face_mouth, 180, 360);
        break;
    case FACE_NORMAL:
    default:
        /* Trạng thái bình thường (hoặc đang chờ gói đầu tiên sau boot): xanh dương + cười nhẹ */
        col       = UI_COL_AIR;
        label_txt = (override_txt && override_txt[0] != '\0')
                        ? override_txt
                        : "BÌNH THƯỜNG";
        lv_obj_set_pos(g_ui.face_mouth, 14, 24);
        lv_arc_set_angles(g_ui.face_mouth, 40, 140);
        break;
    }

    /* Đồng bộ màu chủ đạo cho cả 5 thành phần khuôn mặt & dòng chữ chẩn đoán */
    lv_obj_set_style_border_color(g_ui.face_ring, col, LV_PART_MAIN);
    lv_obj_set_style_bg_color(g_ui.face_eye_l, col, LV_PART_MAIN);
    lv_obj_set_style_bg_color(g_ui.face_eye_r, col, LV_PART_MAIN);
    lv_obj_set_style_arc_color(g_ui.face_mouth, col, LV_PART_INDICATOR);
    lv_obj_set_style_text_color(g_ui.lbl_face_state, col, LV_PART_MAIN);
    lv_label_set_text(g_ui.lbl_face_state, label_txt);
}

/**
 * @brief  Đánh giá dữ liệu cảm biến từ ESP32 có bị "cũ / mất kết nối" (stale) hay không.
 * @param  now_ms  Thời gian CLOCK_MONOTONIC hiện tại (ms) từ vòng lặp chính.
 * @return true  nếu mất kết nối ESP32 hoặc SHM chưa mở được (cần bật cảnh báo Fail-Safe).
 * @return false nếu ESP32 đang trực tuyến bình thường hoặc vừa boot đang chờ gói đầu tiên.
 * @details
 *   Sử dụng hoàn toàn CLOCK_MONOTONIC (`now_ms` và `sensor_mono_ms`) để phép trừ
 *   tuổi gói tin miễn nhiễm 100% khi NTP kéo đồng hồ hệ thống tiến/lùi đột ngột.
 */
static bool compute_esp_stale(uint64_t now_ms)
{
    /* Chưa mở hoặc chưa đọc được SHM từ ce224_tcp_server -> coi như mất tín hiệu */
    if (!g_ui.has_shm) {
        return true;
    }
    /* Vừa khởi động: TCP server đã tạo SHM nhưng chưa nhận gói nào (esp_rx_count == 0)
     * -> trả false để UI hiển thị trạng thái chờ nhẹ nhàng "CHỜ ESP32..." thay vì báo động đỏ */
    if (g_ui.shm.payload.esp_rx_count == 0U) {
        return false; /* Đang chờ gói đầu tiên lúc mới boot */
    }
    /* Nếu ce224_tcp_server đã chủ động hạ cờ CE224_FLAG_ESP_CONNECTED (ngắt socket TCP) -> stale ngay lập tức */
    if ((g_ui.shm.payload.sensor_flags & CE224_FLAG_ESP_CONNECTED) == 0U) {
        return true;
    }
    /* Kiểm tra tuổi dữ liệu theo CLOCK_MONOTONIC:
     * Điều kiện (now_ms > sensor_mono_ms) chống tràn âm số không dấu uint64_t khi lệch pha nhỏ */
    if (now_ms > g_ui.shm.payload.sensor_mono_ms &&
        (now_ms - g_ui.shm.payload.sensor_mono_ms) > CE224_ESP_STALE_MS) {
        /* Quá ngưỡng 15,000 ms (15 giây) không nhận telemetry mới -> xác nhận OFFLINE */
        return true;
    }
    return false;
}

/**
 * @brief  Đồng bộ toàn bộ dữ liệu cảm biến, chẩn đoán lỗi, chế độ tưới & bơm
 *         lên cả 2 màn hình giám sát trực tiếp: IDLE và WATERING_CONTROL.
 * @details
 *   Cây ưu tiên hiển thị Fail-Safe trên màn IDLE (từ nghiêm trọng nhất xuống bình thường):
 *     1. Không có SHM hoặc quá hạn 15s (stale) -> ẩn số "--.-", mặt đỏ "MẤT KẾT NỐI ESP32".
 *     2. Mới boot chờ gói đầu tiên (wait_first)-> hiện "--.-", mặt xanh dương "CHỜ ESP32...".
 *     3. Có lỗi cảm biến (CE224_FLAG_SENSOR_FAULT: NaN/biên/tuột dây) -> hiện số thô + mặt đỏ status_text.
 *     4. Bình thường -> hiện đủ 3 số thực 1 chữ số thập phân; tô đỏ Ẩm đất nếu < 30%.
 */
static void refresh_sensor_and_pump_ui(void)
{
    /* Lấy con trỏ hằng tới payload 120 bytes đã chụp an toàn qua Seqlock */
    const ce224_shm_payload_t *p     = &g_ui.shm.payload;
    /* Đánh giá trạng thái mất kết nối (> 15s CLOCK_MONOTONIC) tại thời điểm tick mới nhất */
    bool                       stale = compute_esp_stale(g_ui.last_now_ms);
    /* Trạng thái vừa khởi động: SHM đã tồn tại nhưng ESP32 chưa gửi gói đầu tiên */
    bool                       wait_first = g_ui.has_shm && (p->esp_rx_count == 0U);
    /* Kiểm tra bit cờ lỗi cảm biến do tcp/sensor_diag.c chẩn đoán */
    bool                       fault = g_ui.has_shm &&
                                       ((p->sensor_flags & CE224_FLAG_SENSOR_FAULT) != 0U);
    /* Đọc 3 đại lượng vật lý (mặc định 0.0f nếu chưa có bản chụp SHM) */
    float                      temp  = g_ui.has_shm ? p->temperature   : 0.0f;
    float                      air   = g_ui.has_shm ? p->air_humidity  : 0.0f;
    float                      soil  = g_ui.has_shm ? p->soil_humidity : 0.0f;
    /* Lấy mã khuôn mặt tính sẵn trong SHM (rơi về FACE_FAULT nếu không có SHM) */
    ce224_face_state_t         face  = g_ui.has_shm ? (ce224_face_state_t)p->face_state
                                                    : FACE_FAULT;

    /* Lưu lại trạng thái stale để ui_screens_tick() phát hiện cạnh chuyển ONLINE <-> OFFLINE */
    g_ui.last_stale_state = stale;

    /* --- PHẦN 1: 3 THẺ CẢM BIẾN TRÊN CÙNG & KHUÔN MẶT CHẨN ĐOÁN (MÀN IDLE) --- */
    if (!g_ui.has_shm || stale) {
        /* Fail-Safe: xóa số cũ bằng "--.-" tránh người dùng tưởng nhầm dữ liệu chết là đang sống */
        lv_label_set_text(g_ui.lbl_idle_temp, "--.-°C");
        lv_label_set_text(g_ui.lbl_idle_air,  "--.-%");
        lv_label_set_text(g_ui.lbl_idle_soil, "--.-%");
        lv_obj_set_style_text_color(g_ui.lbl_idle_soil, UI_COL_DANGER, LV_PART_MAIN);
        update_face_widget(FACE_FAULT, "MẤT KẾT NỐI ESP32");
    } else if (wait_first) {
        /* Đang khởi động: chưa báo lỗi đỏ để tránh cảnh báo giả trong vài giây đầu chờ WiFi ESP32 */
        lv_label_set_text(g_ui.lbl_idle_temp, "--.-°C");
        lv_label_set_text(g_ui.lbl_idle_air,  "--.-%");
        lv_label_set_text(g_ui.lbl_idle_soil, "--.-%");
        lv_obj_set_style_text_color(g_ui.lbl_idle_soil, UI_COL_TEXT_MUTED, LV_PART_MAIN);
        update_face_widget(FACE_NORMAL, "CHỜ ESP32...");
    } else if (fault) {
        /* Cảm biến có bất thường (vượt ngưỡng / nghi đứt dây): vẫn hiện trị số đo để kỹ sư gỡ lỗi + bật mặt đỏ */
        lv_label_set_text_fmt(g_ui.lbl_idle_temp, "%.1f°C", (double)temp);
        lv_label_set_text_fmt(g_ui.lbl_idle_air,  "%.1f%%", (double)air);
        lv_label_set_text_fmt(g_ui.lbl_idle_soil, "%.1f%%", (double)soil);
        lv_obj_set_style_text_color(g_ui.lbl_idle_soil, UI_COL_DANGER, LV_PART_MAIN);
        update_face_widget(FACE_FAULT, p->status_text);
    } else {
        /* Trạng thái hoạt động bình thường: hiển thị trị số 1 chữ số thập phân */
        lv_label_set_text_fmt(g_ui.lbl_idle_temp, "%.1f°C", (double)temp);
        lv_label_set_text_fmt(g_ui.lbl_idle_air,  "%.1f%%", (double)air);
        lv_label_set_text_fmt(g_ui.lbl_idle_soil, "%.1f%%", (double)soil);
        /* Đổi màu chữ Độ ẩm đất sang đỏ nếu dưới ngưỡng khô 30%, ngược lại giữ màu xanh lá */
        lv_obj_set_style_text_color(
            g_ui.lbl_idle_soil,
            (soil < SOIL_DRY_WARN_THRESH) ? UI_COL_DANGER : UI_COL_SOIL,
            LV_PART_MAIN);
        update_face_widget(face, NULL);
    }

    /* --- PHẦN 2: 2 THẺ PILL TRẠNG THÁI CHẾ ĐỘ & BƠM TRÊN MÀN IDLE --- */
    /* Pill Chế độ: nổi bật màu Cyan khi đang chạy TỰ ĐỘNG, tối nền khi THỦ CÔNG */
    lv_obj_set_style_bg_color(g_ui.pill_idle_mode,
                              g_ui.local_auto ? UI_COL_CARD_SEL : UI_COL_CARD,
                              LV_PART_MAIN);
    lv_obj_set_style_border_color(g_ui.pill_idle_mode,
                                  g_ui.local_auto ? UI_COL_BORDER_SEL : UI_COL_BORDER,
                                  LV_PART_MAIN);
    lv_label_set_text(g_ui.lbl_idle_mode,
                      g_ui.local_auto ? "Chế độ: TỰ ĐỘNG" : "Chế độ: THỦ CÔNG");

    /* Pill Bơm: nền xanh ngọc đậm (#064E3B) + viền xanh lá khi máy bơm ĐANG BẬT */
    lv_obj_set_style_bg_color(g_ui.pill_idle_pump,
                              g_ui.local_motor ? lv_color_hex(0x064E3B) : UI_COL_CARD,
                              LV_PART_MAIN);
    lv_obj_set_style_border_color(g_ui.pill_idle_pump,
                                  g_ui.local_motor ? UI_COL_OK : UI_COL_BORDER,
                                  LV_PART_MAIN);
    lv_label_set_text(g_ui.lbl_idle_pump,
                      g_ui.local_motor ? "Bơm: ĐANG BẬT" : "Bơm: ĐANG TẮT");

    /* --- PHẦN 3: CÁC WIDGET TRÊN MÀN HÌNH ĐIỀU KHIỂN TƯỚI (WATERING_CONTROL) --- */
    /* Khối nút trạng thái AUTO ở góc trên-trái: Cyan 700 (#0E7490) khi bật, xám khi tắt */
    lv_obj_set_style_bg_color(g_ui.pill_ctrl_auto,
                              g_ui.local_auto ? lv_color_hex(0x0E7490) : UI_COL_OFF,
                              LV_PART_MAIN);
    lv_label_set_text(g_ui.lbl_ctrl_auto,
                      g_ui.local_auto ? "AUTO: BẬT" : "AUTO: TẮT");

    /* Khối nút trạng thái TƯỚI ở góc trên-phải: Xanh lá sáng khi ON, xám khi OFF */
    lv_obj_set_style_bg_color(g_ui.pill_ctrl_pump,
                              g_ui.local_motor ? UI_COL_OK : UI_COL_OFF,
                              LV_PART_MAIN);
    lv_label_set_text(g_ui.lbl_ctrl_pump,
                      g_ui.local_motor ? "TƯỚI: ON" : "TƯỚI: OFF");

    /* Cập nhật 3 dòng số đo cảm biến trong khung hộp giữa màn WATERING_CONTROL */
    if (!g_ui.has_shm || stale || wait_first) {
        lv_label_set_text(g_ui.lbl_ctrl_temp, "Nhiệt độ : --.- °C");
        lv_label_set_text(g_ui.lbl_ctrl_air,  "Ẩm KK    : --.- %");
        lv_label_set_text(g_ui.lbl_ctrl_soil, "Ẩm Đất   : --.- %");
    } else {
        lv_label_set_text_fmt(g_ui.lbl_ctrl_temp, "Nhiệt độ : %.1f °C", (double)temp);
        lv_label_set_text_fmt(g_ui.lbl_ctrl_air,  "Ẩm KK    : %.1f %%", (double)air);
        lv_label_set_text_fmt(g_ui.lbl_ctrl_soil, "Ẩm Đất   : %.1f %%", (double)soil);
    }

    /* Dòng thông báo chẩn đoán cuối hộp cảm biến theo thứ tự ưu tiên: Lỗi ACK -> ESP32 Offline -> Gợi ý chế độ */
    if (g_ui.ctrl_err) {
        lv_obj_set_style_text_color(g_ui.lbl_ctrl_thresh, UI_COL_DANGER, LV_PART_MAIN);
        lv_label_set_text(g_ui.lbl_ctrl_thresh, "LỖI: Không có ACK từ ce224-tcp!");
    } else if (stale) {
        lv_obj_set_style_text_color(g_ui.lbl_ctrl_thresh, UI_COL_WARN, LV_PART_MAIN);
        lv_label_set_text(g_ui.lbl_ctrl_thresh, "Cảnh báo: ESP32 đang OFFLINE (>15s)");
    } else {
        lv_obj_set_style_text_color(g_ui.lbl_ctrl_thresh, UI_COL_TEXT_MUTED, LV_PART_MAIN);
        lv_label_set_text(g_ui.lbl_ctrl_thresh,
                          g_ui.local_auto
                              ? "AUTO: ESP32 tự chạy tưới cục bộ"
                              : "Thủ công: [OK] gửi trực tiếp TCP");
    }
}

/**
 * @brief  Đổ dữ liệu từ khối nhị phân 600 bytes (`g_ui.chart_blob`) lên widget `lv_chart`.
 * @details
 *   - Đổi tiêu đề và màu đường vẽ theo đại lượng (Cam=Nhiệt, Xanh dương=Ẩm KK, Xanh lá=Ẩm Đất).
 *   - Vì `lv_chart` của LVGL lưu trục Y bằng số nguyên `int32_t`, hàm nhân toàn bộ dải Y
 *     và mảng điểm với hệ số 10 (`v * 10.0f` — fixed-point 0.1) để giữ độ phân giải 1 chữ số
 *     thập phân mà không tốn chi phí vẽ số thực.
 *   - Tự mở rộng biên `[vmin - 1, vmax + 1]` khi biên độ `< 2.0` để tránh đường phẳng dính mép.
 *   - Tự ẩn chấm tròn tại từng điểm (`LV_PART_INDICATOR` size = 0) khi có > 28 điểm để đường
 *     đồ thị 120 điểm mượt mà, không bị rối mắt trên khung rộng 272 px.
 *   - Sao chép an toàn 6 nhãn trục X kèm ép byte NUL kết chuỗi, đồng thời cập nhật footer
 *     ngày xem và thống kê "Cuối / Min / Max".
 */
static void populate_chart_from_blob(void)
{
    /* Trỏ tới khối dữ liệu biểu đồ đã được ipc_read_chart_blob() kiểm chứng CRC32 */
    const ce224_chart_blob_t *cb = &g_ui.chart_blob;
    const char *title_txt;
    lv_color_t  line_col;
    uint32_t    cnt;
    uint32_t    i;
    float       vmin;
    float       vmax;
    float       vlast;
    int32_t    *y_arr;

    /* Chọn tiêu đề Tiếng Việt và màu nét vẽ tương ứng loại cảm biến trong blob */
    switch ((ce224_chart_type_t)cb->chart_type) {
    case CHART_AIR_HUM:
        title_txt = "Biểu Đồ Độ Ẩm Không Khí (%)";
        line_col  = UI_COL_AIR;
        break;
    case CHART_SOIL_HUM:
        title_txt = "Biểu Đồ Độ Ẩm Đất (%)";
        line_col  = UI_COL_SOIL;
        break;
    case CHART_TEMP:
    default:
        title_txt = "Biểu Đồ Nhiệt Độ (°C)";
        line_col  = UI_COL_TEMP;
        break;
    }

    /* Cập nhật tiêu đề, màu đường nối (LV_PART_ITEMS) và màu chấm điểm (LV_PART_INDICATOR) */
    lv_label_set_text(g_ui.lbl_chart_title, title_txt);
    lv_obj_set_style_line_color(g_ui.chart_obj, line_col, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(g_ui.chart_obj, line_col, LV_PART_INDICATOR);

    /* Kẹp số lượng điểm vào phạm vi an toàn [1 .. CE224_MAX_CHART_POINTS (120)]
     * tránh lv_chart nhận 0 điểm hoặc tràn mảng cb->chart_values[120] */
    cnt = cb->chart_count;
    if (cnt == 0U) {
        cnt = 1U;
    }
    if (cnt > CE224_MAX_CHART_POINTS) {
        cnt = CE224_MAX_CHART_POINTS;
    }

    /* Chống suy biến thang đo trục Y (vd tất cả điểm đều bằng 25.5°C -> vmax == vmin):
     * nới rộng tối thiểu +/- 1.0 đơn vị để đường thẳng nằm gọn ở giữa khung lưới */
    vmin = cb->chart_min;
    vmax = cb->chart_max;
    if ((vmax - vmin) < 2.0f) {
        vmin -= 1.0f;
        vmax += 1.0f;
    }

    /* Cấu hình số điểm và khoảng giá trị trục Y chính theo tỷ lệ x10 (fixed-point 0.1) */
    lv_chart_set_point_count(g_ui.chart_obj, cnt);
    lv_chart_set_range(g_ui.chart_obj, LV_CHART_AXIS_PRIMARY_Y,
                       (int32_t)(vmin * 10.0f), (int32_t)(vmax * 10.0f));

    /* Tối ưu mật độ hiển thị: > 28 điểm ẩn chấm tròn (chỉ giữ đường nối liền mạch);
     * <= 28 điểm hiện chấm tròn 4x4 px để thấy rõ vị trí từng mẫu lẻ */
    if (cnt > 28U) {
        lv_obj_set_style_size(g_ui.chart_obj, 0, 0, LV_PART_INDICATOR);
    } else {
        lv_obj_set_style_size(g_ui.chart_obj, 4, 4, LV_PART_INDICATOR);
    }

    /* Ghi trực tiếp mảng int32_t nội bộ của series (zero-copy API của LVGL v9) */
    y_arr = lv_chart_get_y_array(g_ui.chart_obj, g_ui.chart_ser);
    if (y_arr != NULL) {
        for (i = 0U; i < cnt; i++) {
            /* Nếu chart_count == 0 (dự phòng), điền điểm giả 0.0f */
            float v = (cb->chart_count > 0U) ? cb->chart_values[i] : 0.0f;
            /* Nhân 10 để khớp thang lv_chart_set_range ở trên */
            y_arr[i] = (int32_t)(v * 10.0f);
        }
    }
    /* Đánh dấu vùng đồ thị bẩn (invalidate) để LVGL vẽ lại ở frame kế tiếp */
    lv_chart_refresh(g_ui.chart_obj);

    /* Cập nhật 3 nhãn thang đo trục Y bên trái (Max / Trung bình thang / Min) */
    lv_label_set_text_fmt(g_ui.lbl_y_max, "%.0f", (double)vmax);
    lv_label_set_text_fmt(g_ui.lbl_y_mid, "%.0f", (double)((vmin + vmax) * 0.5f));
    lv_label_set_text_fmt(g_ui.lbl_y_min, "%.0f", (double)vmin);

    /* Cập nhật 6 nhãn mốc thời gian dọc trục X (HH:MM cho trong ngày hoặc DD/MM cho nhiều ngày) */
    for (i = 0U; i < CE224_CHART_X_TICKS; i++) {
        /* Bộ đệm cục bộ +1 byte NUL đảm bảo phòng thủ kể cả khi chuỗi trong blob chưa kết NUL */
        char tick_buf[CE224_CHART_TICK_LEN + 1U];
        memcpy(tick_buf, cb->chart_x_ticks[i], CE224_CHART_TICK_LEN);
        tick_buf[CE224_CHART_TICK_LEN] = '\0';
        lv_label_set_text(g_ui.lbl_x_ticks[i], tick_buf);
    }

    /* Lấy giá trị điểm mới nhất (phần tử cuối cùng của dãy đã sắp xếp tăng dần theo thời gian) */
    vlast = (cb->chart_count > 0U) ? cb->chart_values[cnt - 1U] : 0.0f;

    /* Định dạng an toàn "%.31s" giới hạn đọc tối đa 31 byte từ cb->chart_date[32] */
    lv_label_set_text_fmt(g_ui.lbl_chart_date, "%.31s", cb->chart_date);
    /* Hiển thị bộ thống kê nhanh Cuối / Min / Max ở góc phải dưới */
    lv_label_set_text_fmt(g_ui.lbl_chart_stats,
                          "Cuối:%.1f Min:%.1f Max:%.1f",
                          (double)vlast, (double)cb->chart_min,
                          (double)cb->chart_max);
}

/**
 * @brief  Chuyển màn hình UI_STATE_CHART_LOADING từ trạng thái xoay Spinner sang báo lỗi.
 * @param  msg  Thông báo lỗi chính (vd: "Không có dữ liệu!", "Quá thời gian chờ SQLite!").
 * @param  sub  Thông báo hướng dẫn khắc phục cho người vận hành (vd: "Nhấn ESC để chọn lại").
 */
static void show_chart_error_msg(const char *msg, const char *sub)
{
    /* Dừng đồng hồ đếm timeout (0ULL) để ui_screens_tick() không ghi đè lại lỗi sau 5s */
    g_ui.load_start_ms = 0ULL;
    /* Ẩn vòng xoay animation nhằm tiết kiệm CPU và báo rõ quá trình chờ đã kết thúc */
    lv_obj_add_flag(g_ui.spinner_load, LV_OBJ_FLAG_HIDDEN);
    /* Cập nhật văn bản lỗi & hướng dẫn lên 2 nhãn trung tâm màn Loading */
    lv_label_set_text(g_ui.lbl_load_msg, msg);
    lv_label_set_text(g_ui.lbl_load_sub, sub);
}

/**
 * @brief  Hàm chuyển trạng thái trung tâm của Máy trạng thái 10 màn hình.
 * @param  next  Trạng thái màn hình đích cần nạp (ui_state_t: 0..9).
 * @details
 *   Trước khi gọi `lv_screen_load()` chuyển sang màn hình tĩnh tương ứng, luôn
 *   đồng bộ lại dữ liệu / highlight mới nhất của màn hình đó để người dùng không
 *   bao giờ thấy khung hình chứa dữ liệu cũ nhấp nháy trong 1 frame đầu tiên.
 */
static void switch_state(ui_state_t next)
{
    /* Ghi nhận trạng thái hiện tại trước khi nạp màn hình */
    g_ui.state = next;
    switch (next) {
    case UI_STATE_IDLE:
        /* Cập nhật số đo cảm biến, khuôn mặt & trạng thái bơm trước khi về màn chính */
        refresh_sensor_and_pump_ui();
        lv_screen_load(g_ui.scr_idle);
        break;
    case UI_STATE_MAIN_MENU:
        /* Đồng bộ viền sáng Cyan về đúng mục main_idx đang chọn (0 hoặc 1) */
        update_menu_highlight(g_ui.main_items, 2U, g_ui.main_idx);
        lv_screen_load(g_ui.scr_main_menu);
        break;
    case UI_STATE_CHART_MENU:
        /* Đồng bộ viền sáng Cyan cho 3 lựa chọn loại biểu đồ */
        update_menu_highlight(g_ui.chart_items, 3U, g_ui.chart_idx);
        lv_screen_load(g_ui.scr_chart_menu);
        break;
    case UI_STATE_CHART_RANGE_MENU:
        /* Đồng bộ viền sáng Cyan cho 2 lựa chọn khung thời gian */
        update_menu_highlight(g_ui.range_items, 2U, g_ui.range_idx);
        lv_screen_load(g_ui.scr_chart_range);
        break;
    case UI_STATE_CHART_TIME_PICK:
        /* Nạp lại 3 ô số HH:MM:SS và gợi ý trường đang chỉnh */
        refresh_time_picker_ui();
        lv_screen_load(g_ui.scr_chart_time);
        break;
    case UI_STATE_CHART_DAYS_PICK:
        /* Nạp lại số ngày 01..30 và tên loại biểu đồ */
        refresh_days_picker_ui();
        lv_screen_load(g_ui.scr_chart_days);
        break;
    case UI_STATE_CHART_LOADING:
        /* Hiện lại vòng xoay (phòng lần trước bị ẩn do báo lỗi) và đặt chữ chờ mặc định */
        lv_obj_remove_flag(g_ui.spinner_load, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(g_ui.lbl_load_msg, "Vui lòng chờ...");
        lv_label_set_text(g_ui.lbl_load_sub, "Đang truy vấn dữ liệu SQLite...");
        lv_screen_load(g_ui.scr_chart_load);
        break;
    case UI_STATE_CHART_VIEW:
        /* Nạp toàn bộ 120 điểm, trục X/Y và thống kê từ g_ui.chart_blob rồi mở đồ thị */
        populate_chart_from_blob();
        lv_screen_load(g_ui.scr_chart_view);
        break;
    case UI_STATE_WATERING_MENU:
        /* Đồng bộ viền sáng Cyan cho 2 lựa chọn chế độ tưới (Thủ công / Tự động) */
        update_menu_highlight(g_ui.water_items, 2U, g_ui.water_idx);
        lv_screen_load(g_ui.scr_water_menu);
        break;
    case UI_STATE_WATERING_CONTROL:
        /* Cập nhật tức thì trạng thái AUTO, BƠM, cảm biến và dòng thông báo ACK/Offline */
        refresh_sensor_and_pump_ui();
        lv_screen_load(g_ui.scr_water_ctrl);
        break;
    default:
        /* Nhánh phòng thủ chuẩn MISRA: nếu state ngoài biên -> hồi phục an toàn về IDLE */
        g_ui.state = UI_STATE_IDLE;
        lv_screen_load(g_ui.scr_idle);
        break;
    }
}

/* ============================================================================
 * NHÓM HÀM DỰNG 10 MÀN HÌNH LVGL TĨNH (GỌI 1 LẦN DUY NHẤT TRONG INIT)
 * ----------------------------------------------------------------------------
 * Thiết kế Static Screen Pre-Allocation (Zero-Malloc tại runtime):
 *   Toàn bộ 10 màn hình và widget con được khởi tạo một lần lúc boot để tránh
 *   tạo/xóa object liên tục gây phân mảnh heap LVGL khi chạy 24/7 và đảm bảo
 *   chuyển màn tức thời qua lv_screen_load().
 * ============================================================================ */

/**
 * @brief  Dựng Màn hình 0 — IDLE (Màn hình giám sát chính, Architect.md §7.4).
 * @details
 *   Bố cục 320x240 chia làm 3 tầng theo chiều dọc:
 *     - Tầng trên (Y=4..66):   3 thẻ cảm biến ngang bằng nhau (100x62 px, cách nhau 6 px):
 *                              [X=4: Nhiệt độ] [X=110: Ẩm KK] [X=216: Ẩm đất].
 *     - Tầng giữa (Y=72..188): Bên trái là Khuôn mặt vector tròn 76x76 (vòng + 2 mắt + cung miệng);
 *                              Bên phải (X=104) là nhãn trạng thái cây + 2 thẻ pill Chế độ & Bơm.
 *     - Tầng dưới (Y=194..238):Ngày Tiếng Việt + Đồng hồ HH:MM:SS (trái) & gợi ý "[OK] Menu" (phải).
 */
static void build_idle_screen(void)
{
    lv_obj_t *card_t;  /* Thẻ hiển thị Nhiệt độ (°C) */
    lv_obj_t *card_a;  /* Thẻ hiển thị Độ ẩm không khí (%) */
    lv_obj_t *card_s;  /* Thẻ hiển thị Độ ẩm đất (%) */

    /* Tạo nền màn hình gốc đen tuyền 320x240 cho UI_STATE_IDLE */
    g_ui.scr_idle = create_base_screen();

    /* --- HÀNG TRÊN: 3 THẺ CẢM BIẾN (Y = 4..66, tổng rộng: 4+100+6+100+6+100+4 = 320 px) --- */
    card_t = create_card(g_ui.scr_idle, 4,   UI_IDLE_TOP_Y, 100, UI_IDLE_TOP_H);
    card_a = create_card(g_ui.scr_idle, 110, UI_IDLE_TOP_Y, 100, UI_IDLE_TOP_H);
    card_s = create_card(g_ui.scr_idle, 216, UI_IDLE_TOP_Y, 100, UI_IDLE_TOP_H);

    /* Thẻ 1 (Nhiệt độ): nhãn phụ màu xám ở trên, giá trị màu cam ở dưới */
    create_label(card_t, 8, 6, UI_FONT_SMALL, UI_COL_TEXT_MUTED, "Nhiệt độ");
    g_ui.lbl_idle_temp = create_label(card_t, 8, 28, UI_FONT_MEDIUM, UI_COL_TEMP, "--.-°C");

    /* Thẻ 2 (Độ ẩm không khí): nhãn phụ màu xám ở trên, giá trị xanh dương ở dưới */
    create_label(card_a, 8, 6, UI_FONT_SMALL, UI_COL_TEXT_MUTED, "Ẩm KK");
    g_ui.lbl_idle_air = create_label(card_a, 8, 28, UI_FONT_MEDIUM, UI_COL_AIR, "--.-%");

    /* Thẻ 3 (Độ ẩm đất): nhãn phụ màu xám ở trên, giá trị xanh lá (đổi đỏ nếu < 30%) */
    create_label(card_s, 8, 6, UI_FONT_SMALL, UI_COL_TEXT_MUTED, "Ẩm đất");
    g_ui.lbl_idle_soil = create_label(card_s, 8, 28, UI_FONT_MEDIUM, UI_COL_SOIL, "--.-%");

    /* Đường kẻ ngang phân vùng trên và vùng giữa tại Y = 70 */
    create_hline(g_ui.scr_idle, 70);

    /* --- VÙNG GIỮA: KHUÔN MẶT VECTOR 76x76 (TRÁI) + TRẠNG THÁI CÂY & BƠM (PHẢI) --- */
    /* Khung tròn khuôn mặt (LV_RADIUS_CIRCLE bo thành hình tròn hoàn hảo, viền 3 px đổi màu theo cảm xúc) */
    g_ui.face_ring = lv_obj_create(g_ui.scr_idle);
    lv_obj_remove_flag(g_ui.face_ring, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(g_ui.face_ring, 14, 86);
    lv_obj_set_size(g_ui.face_ring, 76, 76);
    lv_obj_set_style_bg_color(g_ui.face_ring, UI_COL_CARD, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(g_ui.face_ring, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(g_ui.face_ring, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_border_width(g_ui.face_ring, 3, LV_PART_MAIN);
    lv_obj_set_style_border_color(g_ui.face_ring, UI_COL_AIR, LV_PART_MAIN);
    lv_obj_set_style_pad_all(g_ui.face_ring, 0, LV_PART_MAIN);

    /* Mắt trái: chấm tròn đường kính 9x9 px nằm bên trong face_ring tại (18, 20) */
    g_ui.face_eye_l = lv_obj_create(g_ui.face_ring);
    lv_obj_set_pos(g_ui.face_eye_l, 18, 20);
    lv_obj_set_size(g_ui.face_eye_l, 9, 9);
    lv_obj_set_style_radius(g_ui.face_eye_l, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_border_width(g_ui.face_eye_l, 0, LV_PART_MAIN);

    /* Mắt phải: chấm tròn đường kính 9x9 px đối xứng tại (43, 20) */
    g_ui.face_eye_r = lv_obj_create(g_ui.face_ring);
    lv_obj_set_pos(g_ui.face_eye_r, 43, 20);
    lv_obj_set_size(g_ui.face_eye_r, 9, 9);
    lv_obj_set_style_radius(g_ui.face_eye_r, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_border_width(g_ui.face_eye_r, 0, LV_PART_MAIN);

    /* Miệng vector dựng bằng lv_arc: ẩn vòng nền (MAIN) và ẩn núm kéo (KNOB),
     * chỉ vẽ duy nhất cung chỉ thị (INDICATOR) dày 4 px đổi góc theo 5 biểu cảm */
    g_ui.face_mouth = lv_arc_create(g_ui.face_ring);
    lv_obj_remove_flag(g_ui.face_mouth, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(g_ui.face_mouth, 42, 34);
    lv_obj_set_pos(g_ui.face_mouth, 14, 24);
    lv_arc_set_bg_angles(g_ui.face_mouth, 0, 360);
    lv_arc_set_angles(g_ui.face_mouth, 40, 140);
    lv_obj_set_style_arc_opa(g_ui.face_mouth, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_width(g_ui.face_mouth, 4, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(g_ui.face_mouth, LV_OPA_TRANSP, LV_PART_KNOB);

    /* Nhãn mô tả trạng thái sinh lý cây hoặc cảnh báo lỗi đặt ngay phía trên 2 thẻ pill */
    g_ui.lbl_face_state = create_label(g_ui.scr_idle, 104, 80,
                                       UI_FONT_MEDIUM, UI_COL_AIR, "BÌNH THƯỜNG");

    /* Thẻ pill 1: hiển thị chế độ tưới hiện tại (TỰ ĐỘNG / THỦ CÔNG), rộng 206 px */
    g_ui.pill_idle_mode = create_card(g_ui.scr_idle, 104, 114, 206, 30);
    g_ui.lbl_idle_mode  = create_label(g_ui.pill_idle_mode, 10, 4,
                                       UI_FONT_SMALL, UI_COL_TEXT, "Chế độ: THỦ CÔNG");

    /* Thẻ pill 2: hiển thị trạng thái đóng/ngắt thực tế của relay máy bơm (ĐANG BẬT / ĐANG TẮT) */
    g_ui.pill_idle_pump = create_card(g_ui.scr_idle, 104, 150, 206, 30);
    g_ui.lbl_idle_pump  = create_label(g_ui.pill_idle_pump, 10, 4,
                                       UI_FONT_SMALL, UI_COL_TEXT, "Bơm: ĐANG TẮT");

    /* --- HÀNG DƯỚI: NGÀY THÁNG TIẾNG VIỆT + ĐỒNG HỒ SỐ + GỢI Ý PHÍM [OK] MENU --- */
    create_hline(g_ui.scr_idle, 190);
    /* Dòng ngày tháng (cập nhật mỗi giây bởi ui_screens_tick qua localtime_r) */
    g_ui.lbl_idle_date = create_label(g_ui.scr_idle, 8, 195,
                                      UI_FONT_SMALL, UI_COL_TEXT_MUTED,
                                      "Đang đồng bộ ngày...");
    /* Dòng đồng hồ số HH:MM:SS chữ trắng nổi bật cỡ 18 px */
    g_ui.lbl_idle_time = create_label(g_ui.scr_idle, 8, 214,
                                      UI_FONT_MEDIUM, UI_COL_TEXT, "--:--:--");
    /* Nhắc thao tác mở menu chính tại góc dưới bên phải */
    create_label(g_ui.scr_idle, 226, 216, UI_FONT_SMALL, UI_COL_TEXT_TITLE, "[OK] Menu");
}

/**
 * @brief  Dựng 4 màn hình Menu danh sách chọn dọc (Màn 1, 2, 3 và 8).
 * @details
 *   Gồm:
 *     - Màn 1 (`scr_main_menu`):   2 mục (Xem Data / Tưới Cây)
 *     - Màn 2 (`scr_chart_menu`):  3 mục (Nhiệt độ / Ẩm KK / Ẩm Đất)
 *     - Màn 3 (`scr_chart_range`): 2 mục (Một thời gian HH:MM:SS / Theo số ngày 1-30)
 *     - Màn 8 (`scr_water_menu`):  2 mục (Thủ công Manual / Tự động ESP32 Auto)
 *   Con trỏ từng thẻ mục được lưu vào mảng `*_items[]` để update_menu_highlight()
 *   cập nhật viền/nền Cyan khi người dùng bấm nút UP/DOWN.
 */
static void build_menu_screens(void)
{
    /* Mảng nhãn văn bản tĩnh lưu tại .rodata cho 4 màn hình menu */
    static const char * const main_labels[2] = {
        "1. Xem Data (Biểu đồ)",
        "2. Tưới Cây"
    };
    static const char * const chart_labels[3] = {
        "1. Biểu đồ Nhiệt độ (°C)",
        "2. Biểu đồ Ẩm Không khí (%)",
        "3. Biểu đồ Ẩm Đất (%)"
    };
    static const char * const range_labels[2] = {
        "1. Một thời gian (HH:MM:SS)",
        "2. Theo số ngày (1 - 30 ngày)"
    };
    static const char * const water_labels[2] = {
        "1. Thủ công (Manual)",
        "2. Tự động (ESP32 Auto)"
    };
    uint8_t i;

    /* --- MÀN 1: MAIN MENU (2 thẻ lớn cao 52 px, bước nhảy dọc 68 px) --- */
    g_ui.scr_main_menu = create_base_screen();
    create_menu_header(g_ui.scr_main_menu, "MENU CHÍNH",
                       "[UP/DOWN] Chọn   [OK] Vào   [ESC] Thoát");
    for (i = 0U; i < 2U; i++) {
        /* Căn giữa ngang: X = 18, W = 284 (18 + 284 + 18 = 320 px) */
        g_ui.main_items[i] = create_card(g_ui.scr_main_menu, 18,
                                         58 + ((int32_t)i * 68), 284, 52);
        create_label(g_ui.main_items[i], 16, 13, UI_FONT_MEDIUM, UI_COL_TEXT,
                     main_labels[i]);
    }

    /* --- MÀN 2: CHART MENU (3 thẻ cao 44 px, bước nhảy dọc 52 px để vừa khít Y=48..196) --- */
    g_ui.scr_chart_menu = create_base_screen();
    create_menu_header(g_ui.scr_chart_menu, "XEM DỮ LIỆU BIỂU ĐỒ",
                       "[UP/DOWN] Chọn   [OK] Tiếp   [ESC] Quay lại");
    for (i = 0U; i < 3U; i++) {
        g_ui.chart_items[i] = create_card(g_ui.scr_chart_menu, 18,
                                          48 + ((int32_t)i * 52), 284, 44);
        create_label(g_ui.chart_items[i], 14, 9, UI_FONT_MEDIUM, UI_COL_TEXT,
                     chart_labels[i]);
    }

    /* --- MÀN 3: CHART RANGE MENU (2 thẻ rộng 288 px đủ chứa chữ Tiếng Việt dài) --- */
    g_ui.scr_chart_range = create_base_screen();
    create_menu_header(g_ui.scr_chart_range, "KHOẢNG THỜI GIAN",
                       "[UP/DN] Chọn   [OK] Chỉnh   [ESC] Quay lại");
    for (i = 0U; i < 2U; i++) {
        /* Căn giữa ngang: X = 16, W = 288 (16 + 288 + 16 = 320 px) */
        g_ui.range_items[i] = create_card(g_ui.scr_chart_range, 16,
                                          58 + ((int32_t)i * 68), 288, 52);
        create_label(g_ui.range_items[i], 14, 13, UI_FONT_MEDIUM, UI_COL_TEXT,
                     range_labels[i]);
    }

    /* --- MÀN 8: WATERING MENU (2 thẻ chọn chế độ Manual / ESP32 Auto) --- */
    g_ui.scr_water_menu = create_base_screen();
    create_menu_header(g_ui.scr_water_menu, "CHẾ ĐỘ TƯỚI CÂY",
                       "[UP/DOWN] Chọn   [OK] Vào   [ESC] Quay lại");
    for (i = 0U; i < 2U; i++) {
        g_ui.water_items[i] = create_card(g_ui.scr_water_menu, 18,
                                          58 + ((int32_t)i * 68), 284, 52);
        create_label(g_ui.water_items[i], 14, 13, UI_FONT_MEDIUM, UI_COL_TEXT,
                     water_labels[i]);
    }
}

/**
 * @brief  Dựng 4 màn hình nhánh Biểu đồ (Màn 4: TIME_PICK, Màn 5: DAYS_PICK,
 *         Màn 6: CHART_LOADING, Màn 7: CHART_VIEW — Architect.md §7.5).
 * @details
 *   - Màn 4 (`scr_chart_time`): 3 thẻ số lớn 64x62 px cách nhau bởi 2 dấu ':' tại
 *     X = 38 / 128 / 218 để chỉnh từng trường Giờ -> Phút -> Giây.
 *   - Màn 5 (`scr_chart_days`): 1 thẻ trung tâm nổi bật 200x68 px chỉnh 01..30 ngày.
 *   - Màn 6 (`scr_chart_load`): Spinner xoay 54x54 px (chu kỳ 900 ms, cung 220°) cùng
 *     nhãn thông báo chờ hoặc lỗi khi timeout / rỗng.
 *   - Màn 7 (`scr_chart_view`): Đồ thị đường `lv_chart` 272x148 px có lưới 4x5,
 *     3 nhãn trục Y (Max/Mid/Min), 6 nhãn trục X chia đều và footer ngày + thống kê.
 */
static void build_chart_screens(void)
{
    /* Tọa độ X của 3 ô số Giờ (38), Phút (128), Giây (218) — cân đối hai bên lề 38 px */
    static const int32_t      box_x[3]     = { 38, 128, 218 };
    static const char * const unit_lbl[3]  = { "Giờ", "Phút", "Giây" };
    lv_obj_t                 *days_card;
    lv_obj_t                 *colon1;
    lv_obj_t                 *colon2;
    lv_obj_t                 *days_info;
    uint32_t                  i;

    /* --- MÀN 4: CHART TIME PICKER (CHỌN MỐC THỜI GIAN HH:MM:SS) --- */
    g_ui.scr_chart_time = create_base_screen();
    create_menu_header(g_ui.scr_chart_time, "CHỌN MỐC THỜI GIAN",
                       "[UP/DN] Chỉnh   [OK] Tiếp/Xem   [ESC] Lùi");

    /* Dòng phụ nêu tên biểu đồ đang cấu hình, căn giữa ngang toàn màn hình */
    g_ui.lbl_time_chart_name = create_label(g_ui.scr_chart_time, 0, 44,
                                            UI_FONT_SMALL, UI_COL_TEXT_MUTED,
                                            "Nhiệt Độ (°C) | Từ mốc -> Hiện tại");
    lv_obj_set_width(g_ui.lbl_time_chart_name, UI_SCR_W);
    lv_obj_set_style_text_align(g_ui.lbl_time_chart_name, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    /* Dựng vòng lặp 3 ô số [Giờ, Phút, Giây] và nhãn đơn vị ngay bên dưới mỗi ô */
    for (i = 0U; i < 3U; i++) {
        lv_obj_t *ulbl;
        g_ui.time_cards[i] = create_card(g_ui.scr_chart_time, box_x[i], 70, 64, 62);
        /* Số lớn 22 px căn giữa bên trong ô rộng 64 px */
        g_ui.lbl_time_vals[i] = create_label(g_ui.time_cards[i], 0, 14,
                                             UI_FONT_LARGE, UI_COL_TEXT, "00");
        lv_obj_set_width(g_ui.lbl_time_vals[i], 64);
        lv_obj_set_style_text_align(g_ui.lbl_time_vals[i], LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

        /* Nhãn đơn vị "Giờ" / "Phút" / "Giây" căn giữa ngay dưới đáy thẻ (Y = 136) */
        ulbl = create_label(g_ui.scr_chart_time, box_x[i], 136,
                            UI_FONT_SMALL, UI_COL_TEXT_MUTED, unit_lbl[i]);
        lv_obj_set_width(ulbl, 64);
        lv_obj_set_style_text_align(ulbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    }

    /* Hai dấu hai chấm ":" phân tách HH : MM : SS nằm trong khe hở giữa 3 ô thẻ */
    colon1 = create_label(g_ui.scr_chart_time, 104, 84, UI_FONT_LARGE, UI_COL_TEXT_TITLE, ":");
    lv_obj_set_width(colon1, 22);
    lv_obj_set_style_text_align(colon1, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    colon2 = create_label(g_ui.scr_chart_time, 194, 84, UI_FONT_LARGE, UI_COL_TEXT_TITLE, ":");
    lv_obj_set_width(colon2, 22);
    lv_obj_set_style_text_align(colon2, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    /* Dòng nhắc màu vàng báo rõ bước hiện tại [1/3], [2/3] hay [3/3 -> Xem] */
    g_ui.lbl_time_field = create_label(g_ui.scr_chart_time, 0, 170,
                                       UI_FONT_SMALL, UI_COL_WARN,
                                       "Đang chỉnh: GIỜ (00-23) [1/3]");
    lv_obj_set_width(g_ui.lbl_time_field, UI_SCR_W);
    lv_obj_set_style_text_align(g_ui.lbl_time_field, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    /* --- MÀN 5: CHART DAYS PICKER (CHỌN SỐ NGÀY 1..30) --- */
    g_ui.scr_chart_days = create_base_screen();
    create_menu_header(g_ui.scr_chart_days, "CHỌN SỐ NGÀY XEM",
                       "[UP/DN] +/- ngày   [OK] Xem   [ESC] Lùi");

    g_ui.lbl_days_chart_name = create_label(g_ui.scr_chart_days, 0, 48,
                                            UI_FONT_SMALL, UI_COL_TEXT_MUTED,
                                            "Nhiệt Độ (°C) | N ngày trước -> Nay");
    lv_obj_set_width(g_ui.lbl_days_chart_name, UI_SCR_W);
    lv_obj_set_style_text_align(g_ui.lbl_days_chart_name, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    /* Thẻ chọn số ngày duy nhất ở giữa màn hình -> luôn giữ phong cách focus Cyan nổi bật */
    days_card = create_card(g_ui.scr_chart_days, 60, 78, 200, 68);
    lv_obj_set_style_bg_color(days_card, UI_COL_CARD_SEL, LV_PART_MAIN);
    lv_obj_set_style_border_color(days_card, UI_COL_BORDER_SEL, LV_PART_MAIN);
    lv_obj_set_style_border_width(days_card, UI_SEL_BORDER_W, LV_PART_MAIN);

    g_ui.lbl_days_val = create_label(days_card, 0, 20, UI_FONT_LARGE, UI_COL_TEXT, "01 ngày");
    lv_obj_set_width(g_ui.lbl_days_val, 200);
    lv_obj_set_style_text_align(g_ui.lbl_days_val, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    /* Dòng nhắc phạm vi hợp lệ 1..30 ngày màu vàng */
    days_info = create_label(g_ui.scr_chart_days, 0, 166, UI_FONT_SMALL, UI_COL_WARN,
                             "Phạm vi hợp lệ: 1 đến 30 ngày");
    lv_obj_set_width(days_info, UI_SCR_W);
    lv_obj_set_style_text_align(days_info, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    /* --- MÀN 6: CHART LOADING (CHỜ TRUY VẤN SQLITE / HIỂN THỊ LỖI) --- */
    g_ui.scr_chart_load = create_base_screen();
    /* Spinner xoay 54x54 px căn giữa ngang: X = (320 - 54) / 2 = 133; tốc độ 900 ms/vòng, cung 220° */
    g_ui.spinner_load = lv_spinner_create(g_ui.scr_chart_load);
    lv_spinner_set_anim_params(g_ui.spinner_load, 900, 220);
    lv_obj_set_size(g_ui.spinner_load, 54, 54);
    lv_obj_set_pos(g_ui.spinner_load, (UI_SCR_W - 54) / 2, 56);

    /* Thông điệp chính ("Vui lòng chờ..." hoặc tiêu đề lỗi khi show_chart_error_msg() được gọi) */
    g_ui.lbl_load_msg = create_label(g_ui.scr_chart_load, 0, 128,
                                     UI_FONT_MEDIUM, UI_COL_TEXT_TITLE,
                                     "Vui lòng chờ...");
    lv_obj_set_width(g_ui.lbl_load_msg, UI_SCR_W);
    lv_obj_set_style_text_align(g_ui.lbl_load_msg, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    /* Thông điệp phụ mô tả chi tiết tiến trình hoặc hướng dẫn khắc phục lỗi */
    g_ui.lbl_load_sub = create_label(g_ui.scr_chart_load, 0, 160,
                                     UI_FONT_SMALL, UI_COL_TEXT_MUTED,
                                     "Đang truy vấn dữ liệu SQLite...");
    lv_obj_set_width(g_ui.lbl_load_sub, UI_SCR_W);
    lv_obj_set_style_text_align(g_ui.lbl_load_sub, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    /* Nút gợi ý hủy chờ ở đáy màn hình */
    create_label(g_ui.scr_chart_load, 112, 214, UI_FONT_SMALL,
                 UI_COL_TEXT_MUTED, "[ESC] Hủy bỏ");

    /* --- MÀN 7: CHART VIEW (ĐỒ THỊ LV_CHART 120 ĐIỂM — Architect.md §7.5) --- */
    g_ui.scr_chart_view = create_base_screen();
    /* Tiêu đề loại biểu đồ ở đỉnh màn hình (được populate_chart_from_blob cập nhật động) */
    g_ui.lbl_chart_title = create_label(g_ui.scr_chart_view, 0, 4,
                                        UI_FONT_MEDIUM, UI_COL_TEXT_TITLE,
                                        "Biểu Đồ");
    lv_obj_set_width(g_ui.lbl_chart_title, UI_SCR_W);
    lv_obj_set_style_text_align(g_ui.lbl_chart_title, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    create_hline(g_ui.scr_chart_view, 30);

    /* 3 nhãn thang đo trục Y đặt sát mép trái hộp đồ thị (X = 2, rộng vùng chừa 38 px) */
    g_ui.lbl_y_max = create_label(g_ui.scr_chart_view, 2, UI_CHART_BOX_Y,
                                  UI_FONT_SMALL, UI_COL_TEXT_MUTED, "100");
    g_ui.lbl_y_mid = create_label(g_ui.scr_chart_view, 2,
                                  UI_CHART_BOX_Y + (UI_CHART_BOX_H / 2) - 8,
                                  UI_FONT_SMALL, UI_COL_TEXT_MUTED, "50");
    g_ui.lbl_y_min = create_label(g_ui.scr_chart_view, 2,
                                  UI_CHART_BOX_Y + UI_CHART_BOX_H - 16,
                                  UI_FONT_SMALL, UI_COL_TEXT_MUTED, "0");

    /* Dựng widget biểu đồ đường lv_chart chính tại (40, 34), kích thước 272 x 148 px */
    g_ui.chart_obj = lv_chart_create(g_ui.scr_chart_view);
    lv_obj_set_pos(g_ui.chart_obj, UI_CHART_BOX_X, UI_CHART_BOX_Y);
    lv_obj_set_size(g_ui.chart_obj, UI_CHART_BOX_W, UI_CHART_BOX_H);
    lv_chart_set_type(g_ui.chart_obj, LV_CHART_TYPE_LINE);          /* Kiểu đồ thị đường gấp khúc */
    lv_chart_set_div_line_count(g_ui.chart_obj, 4, 5);              /* Lưới chia 4 dòng ngang x 5 cột dọc */
    lv_obj_set_style_bg_color(g_ui.chart_obj, UI_COL_CARD, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(g_ui.chart_obj, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(g_ui.chart_obj, UI_COL_BORDER, LV_PART_MAIN);
    lv_obj_set_style_border_width(g_ui.chart_obj, 1, LV_PART_MAIN);
    lv_obj_set_style_line_color(g_ui.chart_obj, lv_color_hex(0x1F2937), LV_PART_MAIN); /* Màu đường lưới chìm */
    lv_obj_set_style_line_width(g_ui.chart_obj, 2, LV_PART_ITEMS);  /* Độ dày đường đồ thị = 2 px cho rõ nét */
    lv_obj_set_style_pad_all(g_ui.chart_obj, 4, LV_PART_MAIN);      /* Đệm trong 4 px tránh đường sát viền khung */

    /* Đăng ký 1 chuỗi dữ liệu duy nhất gắn trục Y chính (màu nét sẽ đổi động theo đại lượng) */
    g_ui.chart_ser = lv_chart_add_series(g_ui.chart_obj, UI_COL_TEMP,
                                         LV_CHART_AXIS_PRIMARY_Y);

    /* Tạo 6 nhãn trục X trải đều bên dưới hộp biểu đồ (Y = 34 + 148 + 3 = 185);
     * trừ 36 px chiều rộng chữ nhãn cuối để nhãn thứ 6 không tràn ra ngoài mép phải 320 px */
    for (i = 0U; i < CE224_CHART_X_TICKS; i++) {
        int32_t tx = UI_CHART_BOX_X +
                     (int32_t)((i * (UI_CHART_BOX_W - 36U)) / (CE224_CHART_X_TICKS - 1U));
        g_ui.lbl_x_ticks[i] = create_label(g_ui.scr_chart_view, tx,
                                           UI_CHART_BOX_Y + UI_CHART_BOX_H + 3,
                                           UI_FONT_SMALL, UI_COL_TEXT_MUTED, "--:--");
    }

    /* Thanh chân trang biểu đồ: kẻ ngang Y = 206, ngày xem bên trái và thống kê căn phải */
    create_hline(g_ui.scr_chart_view, 206);
    g_ui.lbl_chart_date = create_label(g_ui.scr_chart_view, 4, 212,
                                       UI_FONT_SMALL, UI_COL_TEXT, "--/--");
    g_ui.lbl_chart_stats = create_label(g_ui.scr_chart_view, 112, 212,
                                        UI_FONT_SMALL, UI_COL_TEXT_TITLE,
                                        "Cuối:--");
    /* Căn lề phải trong vùng 204 px (112 + 204 = 316) để thống kê không bao giờ đè lên ngày */
    lv_obj_set_width(g_ui.lbl_chart_stats, 204);
    lv_obj_set_style_text_align(g_ui.lbl_chart_stats, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
}

/**
 * @brief  Dựng Màn hình 9 — WATERING CONTROL (Điều khiển & Giám sát tưới, Architect.md §7.6).
 * @details
 *   Bố cục trực quan cho người vận hành tại vườn:
 *     - Hàng trên (Y=8..48):    2 khối nút lớn ngang hàng (148x40 px): [AUTO: BẬT/TẮT] | [TƯỚI: ON/OFF].
 *     - Hộp giữa (Y=56..166):   Thẻ cảm biến rộng 304 px cập nhật live Nhiệt / Ẩm KK / Ẩm Đất
 *                               và dòng chẩn đoán trạng thái ACK / ESP32 Offline ở đáy hộp.
 *     - Chân trang (Y=174..234):3 dòng hướng dẫn phím cứng [UP/DOWN], [OK] và [ESC].
 */
static void build_watering_control_screen(void)
{
    lv_obj_t *sensor_box;

    /* Tạo màn hình gốc cho UI_STATE_WATERING_CONTROL */
    g_ui.scr_water_ctrl = create_base_screen();

    /* Khối chỉ thị trạng thái AUTO bên trái (X=8..156, Y=8..48) */
    g_ui.pill_ctrl_auto = create_card(g_ui.scr_water_ctrl, 8, 8, 148, 40);
    g_ui.lbl_ctrl_auto  = create_label(g_ui.pill_ctrl_auto, 0, 8,
                                       UI_FONT_MEDIUM, UI_COL_TEXT, "AUTO: TẮT");
    lv_obj_set_width(g_ui.lbl_ctrl_auto, 148);
    lv_obj_set_style_text_align(g_ui.lbl_ctrl_auto, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    /* Khối chỉ thị trạng thái máy bơm TƯỚI bên phải (X=164..312, Y=8..48) */
    g_ui.pill_ctrl_pump = create_card(g_ui.scr_water_ctrl, 164, 8, 148, 40);
    g_ui.lbl_ctrl_pump  = create_label(g_ui.pill_ctrl_pump, 0, 8,
                                       UI_FONT_MEDIUM, UI_COL_TEXT, "TƯỚI: OFF");
    lv_obj_set_width(g_ui.lbl_ctrl_pump, 148);
    lv_obj_set_style_text_align(g_ui.lbl_ctrl_pump, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    /* Hộp giám sát telemetry thời gian thực (giúp người vận hành vừa bật bơm vừa theo dõi độ ẩm đất tăng) */
    sensor_box = create_card(g_ui.scr_water_ctrl, 8, 56, 304, 110);
    g_ui.lbl_ctrl_temp   = create_label(sensor_box, 12, 8,  UI_FONT_MEDIUM, UI_COL_TEMP, "Nhiệt độ : --.- °C");
    g_ui.lbl_ctrl_air    = create_label(sensor_box, 12, 36, UI_FONT_MEDIUM, UI_COL_AIR,  "Ẩm KK    : --.- %");
    g_ui.lbl_ctrl_soil   = create_label(sensor_box, 12, 64, UI_FONT_MEDIUM, UI_COL_SOIL, "Ẩm Đất   : --.- %");
    /* Dòng chẩn đoán cuối hộp: báo lỗi ACK đỏ, cảnh báo ESP32 offline vàng hoặc hướng dẫn chế độ */
    g_ui.lbl_ctrl_thresh = create_label(sensor_box, 12, 89, UI_FONT_SMALL, UI_COL_TEXT_MUTED, "");

    /* Đường kẻ ngang và 3 dòng chú thích phím thao tác trực tiếp tại đáy màn hình */
    create_hline(g_ui.scr_water_ctrl, 174);
    create_label(g_ui.scr_water_ctrl, 8, 180, UI_FONT_SMALL, UI_COL_TEXT_MUTED,
                 "[UP/DOWN] Chuyển chế độ AUTO / Thủ công");
    create_label(g_ui.scr_water_ctrl, 8, 198, UI_FONT_SMALL, UI_COL_TEXT_MUTED,
                 "[OK] Bật/Tắt tưới (Thủ công)");
    create_label(g_ui.scr_water_ctrl, 8, 216, UI_FONT_SMALL, UI_COL_TEXT_TITLE,
                 "[ESC] Quay lại menu trước");
}

/* ============================================================================
 * HIỆN THỰC API CÔNG KHAI (PUBLIC API — KHAI BÁO TẠI ui_screens.h)
 * ============================================================================ */

/**
 * @brief  Khởi tạo toàn bộ 10 màn hình tĩnh LVGL và nạp trạng thái ban đầu từ IPC.
 * @details
 *   1. Xóa trắng toàn bộ struct ngữ cảnh g_ui về 0 bằng memset().
 *   2. Cấp phát tĩnh cây widget cho cả 10 màn hình (IDLE, 4 Menu, 4 Chart, 1 Water Ctrl).
 *   3. Thử đọc trước bản chụp SHM và file chart.bin (nếu các service kia đã chạy sẵn)
 *      để ngay frame đầu tiên trên LCD đã có số liệu thật thay vì trống rỗng.
 *   4. Nạp màn hình mặc định UI_STATE_IDLE lên LVGL display.
 */
void ui_screens_init(void)
{
    /* Đưa toàn bộ trạng thái FSM, cờ boolean và con trỏ widget về 0/NULL xác định */
    memset(&g_ui, 0, sizeof(g_ui));
    g_ui.state            = UI_STATE_IDLE;
    g_ui.chart_back_state = UI_STATE_CHART_RANGE_MENU;
    /* Giá trị mặc định cho bộ chọn số ngày là 1 (phạm vi hợp lệ 1..30, không được là 0) */
    g_ui.pick_days        = 1U;

    /* Dựng trước toàn bộ 10 màn hình tĩnh (chỉ gọi duy nhất 1 lần khi tiến trình khởi chạy) */
    build_idle_screen();
    build_menu_screens();
    build_chart_screens();
    build_watering_control_screen();

    /* Đọc thử dữ liệu ban đầu nếu ce224-tcp đã khởi tạo /dev/shm/ce224_shm */
    if (ipc_read_shm_snapshot(&g_ui.shm)) {
        g_ui.has_shm      = true;
        g_ui.last_shm_seq = g_ui.shm.seq;
        g_ui.local_auto   = (g_ui.shm.payload.auto_mode != 0U);
        g_ui.local_motor  = (g_ui.shm.payload.motor_state != 0U);
    }
    /* Đọc thử file biểu đồ cũ (nếu có) để lấy mốc chart_seq hiện hữu */
    if (ipc_read_chart_blob(&g_ui.chart_blob)) {
        g_ui.has_chart = true;
    }

    /* Kích hoạt hiển thị màn hình chính IDLE ngay lập tức */
    switch_state(UI_STATE_IDLE);
}

/**
 * @brief  Xử lý sự kiện nhấn 4 nút vật lý (UP / DOWN / OK / ESC) theo máy trạng thái 10 màn.
 * @param  btn  Mã nút nhấn đã được khử dội (debounce) từ driver btn_irq hoặc IPC_EV_BTN_INJECT.
 * @details
 *   - Mọi thao tác tăng/giảm danh sách và số picker đều dùng số học vòng tròn (wrap-around)
 *     tránh kẹt ở đầu/cuối và không bao giờ tràn giá trị unsigned uint8_t.
 *   - Nhánh Biểu đồ: trước khi gửi yêu cầu tới `/run/ce224/db.sock`, luôn chốt `prev_chart_seq`
 *     và mốc `load_start_ms` rồi chuyển sang `UI_STATE_CHART_LOADING`.
 *   - Nhánh Tưới cây: gửi lệnh `SET_MODE` / `SET_MOTOR` TRỰC TIẾP tới `ce224_tcp_server` qua
 *     `/run/ce224/ctrl.sock`; chỉ cập nhật cờ `local_auto`/`local_motor` khi nhận được ACK hợp lệ.
 */
void ui_screens_handle_button(btn_id_t btn)
{
    /* Bỏ qua an toàn nếu không có nút hợp lệ */
    if (btn == BTN_NONE) {
        return;
    }

    switch (g_ui.state) {
    /* --- TRẠNG THÁI 0: MÀN HÌNH CHÍNH IDLE --- */
    case UI_STATE_IDLE:
        /* Trên IDLE chỉ phản hồi nút OK để mở Menu chính (UP/DOWN/ESC bị bỏ qua tránh chạm nhầm) */
        if (btn == BTN_OK) {
            g_ui.main_idx = 0U;
            switch_state(UI_STATE_MAIN_MENU);
        }
        break;

    /* --- TRẠNG THÁI 1: MENU CHÍNH (0: Xem Data | 1: Tưới Cây) --- */
    case UI_STATE_MAIN_MENU:
        if (btn == BTN_UP || btn == BTN_DOWN) {
            /* Với 2 mục: cả UP lẫn DOWN đều đảo qua lại 0 <-> 1 bằng phép (idx + 1) % 2 */
            g_ui.main_idx = (uint8_t)((g_ui.main_idx + 1U) % 2U);
            update_menu_highlight(g_ui.main_items, 2U, g_ui.main_idx);
        } else if (btn == BTN_OK) {
            if (g_ui.main_idx == 0U) {
                /* Vào nhánh Xem Biểu đồ, đặt con trỏ về mục đầu tiên (Nhiệt độ) */
                g_ui.chart_idx = 0U;
                switch_state(UI_STATE_CHART_MENU);
            } else {
                /* Vào nhánh Tưới Cây, đặt con trỏ về mục đầu tiên (Thủ công) */
                g_ui.water_idx = 0U;
                switch_state(UI_STATE_WATERING_MENU);
            }
        } else if (btn == BTN_ESC) {
            /* Thoát Menu chính quay về màn hình giám sát IDLE */
            switch_state(UI_STATE_IDLE);
        }
        break;

    /* --- TRẠNG THÁI 2: CHỌN LOẠI BIỂU ĐỒ (0: Nhiệt | 1: Ẩm KK | 2: Ẩm Đất) --- */
    case UI_STATE_CHART_MENU:
        if (btn == BTN_UP) {
            /* Lùi vòng tròn 0 -> 2 -> 1 -> 0 (tránh trừ dưới 0 với uint8_t) */
            g_ui.chart_idx = (g_ui.chart_idx == 0U) ? 2U : (uint8_t)(g_ui.chart_idx - 1U);
            update_menu_highlight(g_ui.chart_items, 3U, g_ui.chart_idx);
        } else if (btn == BTN_DOWN) {
            /* Tiến vòng tròn 0 -> 1 -> 2 -> 0 */
            g_ui.chart_idx = (uint8_t)((g_ui.chart_idx + 1U) % 3U);
            update_menu_highlight(g_ui.chart_items, 3U, g_ui.chart_idx);
        } else if (btn == BTN_OK) {
            /* Khóa loại cảm biến cần truy vấn (khớp 1-1 với enum ce224_chart_type_t 0/1/2) */
            g_ui.req_chart_type = (ce224_chart_type_t)g_ui.chart_idx;
            g_ui.range_idx      = 0U;
            switch_state(UI_STATE_CHART_RANGE_MENU);
        } else if (btn == BTN_ESC) {
            switch_state(UI_STATE_MAIN_MENU);
        }
        break;

    /* --- TRẠNG THÁI 3: CHỌN KIỂU KHOẢNG THỜI GIAN (0: HH:MM:SS | 1: Theo số ngày) --- */
    case UI_STATE_CHART_RANGE_MENU:
        if (btn == BTN_UP || btn == BTN_DOWN) {
            g_ui.range_idx = (uint8_t)((g_ui.range_idx + 1U) % 2U);
            update_menu_highlight(g_ui.range_items, 2U, g_ui.range_idx);
        } else if (btn == BTN_OK) {
            if (g_ui.range_idx == 0U) {
                /* Đặt lại bộ chọn giờ về 00:00:00 và đặt focus vào ô đầu tiên (Giờ) */
                g_ui.pick_hh    = 0U;
                g_ui.pick_mm    = 0U;
                g_ui.pick_ss    = 0U;
                g_ui.pick_field = 0U;
                switch_state(UI_STATE_CHART_TIME_PICK);
            } else {
                /* Đặt lại bộ chọn số ngày về mặc định 01 ngày */
                g_ui.pick_days = 1U;
                switch_state(UI_STATE_CHART_DAYS_PICK);
            }
        } else if (btn == BTN_ESC) {
            switch_state(UI_STATE_CHART_MENU);
        }
        break;

    /* --- TRẠNG THÁI 4: BỘ CHỌN MỐC THỜI GIAN HH:MM:SS (DUYỆT 3 Ô LIÊN TIẾP) --- */
    case UI_STATE_CHART_TIME_PICK:
        if (btn == BTN_UP) {
            /* Tăng giá trị ô đang focus theo biên vòng tròn (Giờ: 0..23, Phút/Giây: 0..59) */
            if (g_ui.pick_field == 0U) {
                g_ui.pick_hh = (uint8_t)((g_ui.pick_hh + 1U) % 24U);
            } else if (g_ui.pick_field == 1U) {
                g_ui.pick_mm = (uint8_t)((g_ui.pick_mm + 1U) % 60U);
            } else {
                g_ui.pick_ss = (uint8_t)((g_ui.pick_ss + 1U) % 60U);
            }
            refresh_time_picker_ui();
        } else if (btn == BTN_DOWN) {
            /* Giảm giá trị ô đang focus theo biên vòng tròn (0 quay về 23 hoặc 59) */
            if (g_ui.pick_field == 0U) {
                g_ui.pick_hh = (g_ui.pick_hh == 0U) ? 23U : (uint8_t)(g_ui.pick_hh - 1U);
            } else if (g_ui.pick_field == 1U) {
                g_ui.pick_mm = (g_ui.pick_mm == 0U) ? 59U : (uint8_t)(g_ui.pick_mm - 1U);
            } else {
                g_ui.pick_ss = (g_ui.pick_ss == 0U) ? 59U : (uint8_t)(g_ui.pick_ss - 1U);
            }
            refresh_time_picker_ui();
        } else if (btn == BTN_OK) {
            if (g_ui.pick_field < 2U) {
                /* Đang ở Giờ (0) -> sang Phút (1); đang ở Phút (1) -> sang Giây (2) */
                g_ui.pick_field++;
                refresh_time_picker_ui();
            } else {
                /* Đã xác nhận đủ Giờ-Phút-Giây: ghi nhớ chart_seq cũ + mốc giờ bắt đầu chờ */
                g_ui.prev_chart_seq   = g_ui.has_chart ? g_ui.chart_blob.chart_seq : 0U;
                g_ui.load_start_ms    = g_ui.last_now_ms;
                /* Lưu màn quay lui khi hủy ESC là TIME_PICK để giữ nguyên mốc giờ vừa chỉnh */
                g_ui.chart_back_state = UI_STATE_CHART_TIME_PICK;
                switch_state(UI_STATE_CHART_LOADING);
                /* Gửi lệnh `CHART_REQ <type> TIME HH:MM:SS` sang /run/ce224/db.sock */
                if (ipc_request_chart_time(g_ui.req_chart_type,
                                           g_ui.pick_hh, g_ui.pick_mm, g_ui.pick_ss) < 0) {
                    /* Không kết nối được daemon ce224-db -> báo lỗi ngay, không chờ hết 5s */
                    show_chart_error_msg("Không kết nối được ce224-db!",
                                         "Kiểm tra service ce224-db (ESC)");
                }
            }
        } else if (btn == BTN_ESC) {
            if (g_ui.pick_field > 0U) {
                /* ESC khi đang ở Giây/Phút sẽ lùi lại 1 ô để sửa nhanh thay vì thoát hẳn màn */
                g_ui.pick_field--;
                refresh_time_picker_ui();
            } else {
                /* Đang ở ô đầu tiên (Giờ) -> quay về menu chọn kiểu khoảng thời gian */
                switch_state(UI_STATE_CHART_RANGE_MENU);
            }
        }
        break;

    /* --- TRẠNG THÁI 5: BỘ CHỌN SỐ NGÀY LỊCH SỬ (1 .. 30 NGÀY) --- */
    case UI_STATE_CHART_DAYS_PICK:
        if (btn == BTN_UP) {
            /* Tăng 1..30 rồi quay vòng về 1 */
            g_ui.pick_days = (g_ui.pick_days < 30U) ? (uint8_t)(g_ui.pick_days + 1U) : 1U;
            refresh_days_picker_ui();
        } else if (btn == BTN_DOWN) {
            /* Giảm 30..1 rồi quay vòng lên 30 */
            g_ui.pick_days = (g_ui.pick_days > 1U) ? (uint8_t)(g_ui.pick_days - 1U) : 30U;
            refresh_days_picker_ui();
        } else if (btn == BTN_OK) {
            /* Chốt mốc seq & timeout rồi gửi truy vấn `CHART_REQ <type> DAYS <N>` */
            g_ui.prev_chart_seq   = g_ui.has_chart ? g_ui.chart_blob.chart_seq : 0U;
            g_ui.load_start_ms    = g_ui.last_now_ms;
            g_ui.chart_back_state = UI_STATE_CHART_DAYS_PICK;
            switch_state(UI_STATE_CHART_LOADING);
            if (ipc_request_chart_days(g_ui.req_chart_type, g_ui.pick_days) < 0) {
                show_chart_error_msg("Không kết nối được ce224-db!",
                                     "Kiểm tra service ce224-db (ESC)");
            }
        } else if (btn == BTN_ESC) {
            switch_state(UI_STATE_CHART_RANGE_MENU);
        }
        break;

    /* --- TRẠNG THÁI 6: MÀN CHỜ SPINNER / THÔNG BÁO LỖI TRUY VẤN --- */
    case UI_STATE_CHART_LOADING:
        /* Người dùng có thể hủy chờ hoặc thoát màn báo lỗi bất cứ lúc nào bằng phím ESC */
        if (btn == BTN_ESC) {
            switch_state(g_ui.chart_back_state);
        }
        break;

    /* --- TRẠNG THÁI 7: MÀN HIỂN THỊ BIỂU ĐỒ LV_CHART --- */
    case UI_STATE_CHART_VIEW:
        /* Bấm ESC để quay về menu chọn khoảng thời gian (xem khung giờ/ngày khác) */
        if (btn == BTN_ESC) {
            switch_state(UI_STATE_CHART_RANGE_MENU);
        }
        break;

    /* --- TRẠNG THÁI 8: MENU CHỌN CHẾ ĐỘ TƯỚI (0: Thủ công | 1: Tự động) --- */
    case UI_STATE_WATERING_MENU:
        if (btn == BTN_UP || btn == BTN_DOWN) {
            g_ui.water_idx = (uint8_t)((g_ui.water_idx + 1U) % 2U);
            update_menu_highlight(g_ui.water_items, 2U, g_ui.water_idx);
        } else if (btn == BTN_OK) {
            /* Gửi lệnh chuyển chế độ SET_MODE trực tiếp tới ce224_tcp_server (/run/ce224/ctrl.sock) */
            bool target_auto = (g_ui.water_idx == 1U);
            g_ui.ctrl_err = (ipc_send_mode_cmd(target_auto) < 0);
            if (!g_ui.ctrl_err) {
                /* Chỉ cập nhật trạng thái hiển thị cục bộ khi ce224-tcp trả ACK thành công */
                g_ui.local_auto = target_auto;
            }
            /* Chuyển vào màn giám sát & điều khiển (sẽ hiện cảnh báo đỏ nếu ctrl_err == true) */
            switch_state(UI_STATE_WATERING_CONTROL);
        } else if (btn == BTN_ESC) {
            switch_state(UI_STATE_MAIN_MENU);
        }
        break;

    /* --- TRẠNG THÁI 9: MÀN ĐIỀU KHIỂN & GIÁM SÁT TƯỚI TRỰC TIẾP --- */
    case UI_STATE_WATERING_CONTROL:
        if (btn == BTN_UP || btn == BTN_DOWN) {
            /* Nút UP/DOWN đảo nhanh giữa chế độ AUTO (ESP32 tự tưới) và MANUAL */
            bool target_auto = !g_ui.local_auto;
            g_ui.ctrl_err = (ipc_send_mode_cmd(target_auto) < 0);
            if (!g_ui.ctrl_err) {
                g_ui.local_auto = target_auto;
            }
            refresh_sensor_and_pump_ui();
        } else if (btn == BTN_OK) {
            /* Nút OK đảo trạng thái máy bơm (ON <-> OFF) theo quyền ghi đè thủ công:
             * Gửi trực tiếp SET_MOTOR (auto_mode=0) tới ce224_tcp_server nhận ACK < 50ms */
            bool target_motor = !g_ui.local_motor;
            /* Tham số thứ 2 = false cưỡng bức chuyển sang MANUAL để thuật toán AUTO trên ESP32 không bật/tắt ngược lại */
            g_ui.ctrl_err = (ipc_send_motor_cmd(target_motor ? 1U : 0U, false) < 0);
            if (!g_ui.ctrl_err) {
                g_ui.local_auto  = false;
                g_ui.local_motor = target_motor;
            }
            refresh_sensor_and_pump_ui();
        } else if (btn == BTN_ESC) {
            /* Xóa cờ lỗi ACK trước khi rời khỏi màn điều khiển về WATERING_MENU */
            g_ui.ctrl_err = false;
            switch_state(UI_STATE_WATERING_MENU);
        }
        break;

    default:
        /* Phòng thủ trạng thái bất định -> đưa hệ thống về màn IDLE an toàn */
        switch_state(UI_STATE_IDLE);
        break;
    }
}

/**
 * @brief  Xử lý sự kiện IPC bất đồng bộ nhận qua Unix DGRAM `/run/ce224/hmi.sock`.
 * @param  ev  Con trỏ hằng tới gói sự kiện vừa đọc bởi ipc_poll_events() (bỏ qua nếu NULL).
 * @details
 *   - `IPC_EV_SENSOR_UPD` : Được `ce224_tcp_server` gửi ngay sau khi ghi SHM C11 Atomic ->
 *                           đọc bản chụp mới và chỉ vẽ lại nếu đang ở IDLE hoặc WATERING_CONTROL.
 *   - `IPC_EV_CHART_READY`: Được `Database_manager.py` gửi sau khi atomic rename `chart.bin` ->
 *                           kiểm tra CRC32 & trạng thái READY, nếu đang ở màn Loading thì mở CHART_VIEW.
 *   - `IPC_EV_CHART_ERR`  : Được gửi khi khoảng thời gian chọn không có bản ghi SQLite ->
 *                           hiển thị "Không có dữ liệu!" và ẩn Spinner.
 *   - `IPC_EV_BTN_INJECT` : Chuyển thẳng vào ui_screens_handle_button() phục vụ test E2E không cần bấm tay.
 */
void ui_screens_handle_ipc(const ipc_event_t *ev)
{
    /* Phòng thủ con trỏ NULL */
    if (!ev) {
        return;
    }

    switch (ev->type) {
    case IPC_EV_SENSOR_UPD:
        /* Đọc đồng bộ bản chụp 128B từ /dev/shm/ce224_shm bằng C11 Acquire Seqlock */
        if (ipc_read_shm_snapshot(&g_ui.shm)) {
            g_ui.has_shm      = true;
            g_ui.last_shm_seq = g_ui.shm.seq;
            /* Đồng bộ trạng thái AUTO và BƠM mới nhất từ ESP32/TCP server (vd khi Web Flask thao tác) */
            g_ui.local_auto   = (g_ui.shm.payload.auto_mode != 0U);
            g_ui.local_motor  = (g_ui.shm.payload.motor_state != 0U);
            /* Chỉ vẽ lại LVGL khi đang hiển thị màn có số liệu sống để tiết kiệm băng thông SPI DMA */
            if (g_ui.state == UI_STATE_IDLE ||
                g_ui.state == UI_STATE_WATERING_CONTROL) {
                refresh_sensor_and_pump_ui();
            }
        }
        break;

    case IPC_EV_CHART_READY:
        /* Đọc nguyên tử file /run/ce224/chart.bin và xác thực Magic + IEEE 802.3 CRC32 */
        if (ipc_read_chart_blob(&g_ui.chart_blob)) {
            g_ui.has_chart = true;
            /* Chỉ chuyển sang CHART_VIEW nếu người dùng vẫn đang ở màn Loading (chưa bấm ESC hủy) */
            if (g_ui.state == UI_STATE_CHART_LOADING &&
                g_ui.chart_blob.chart_status == (uint32_t)CHART_STATUS_READY) {
                switch_state(UI_STATE_CHART_VIEW);
            }
        }
        break;

    case IPC_EV_CHART_ERR:
        /* Vẫn đọc chart.bin để cập nhật chart_seq mới nhất cho bộ đồng bộ dự phòng */
        if (ipc_read_chart_blob(&g_ui.chart_blob)) {
            g_ui.has_chart = true;
        }
        /* Nếu đang chờ dữ liệu thì tắt Spinner và báo rõ không có dữ liệu trong khoảng chọn */
        if (g_ui.state == UI_STATE_CHART_LOADING) {
            show_chart_error_msg("Không có dữ liệu!", "Nhấn ESC để chọn lại");
        }
        break;

    case IPC_EV_BTN_INJECT:
        /* Tiêm sự kiện nút bấm từ tiến trình bên ngoài (vd test_ce224_hmi.py gửi "BTN OK") */
        ui_screens_handle_button((btn_id_t)ev->arg0);
        break;

    case IPC_EV_PING:
    case IPC_EV_NONE:
    default:
        /* Các gói kiểm tra sống còn hoặc sự kiện rỗng không làm thay đổi trạng thái UI */
        break;
    }
}

/**
 * @brief  Cập nhật định kỳ trạng thái hệ thống trong vòng lặp chính LVGL.
 * @param  now_ms  Thời gian đơn điệu CLOCK_MONOTONIC tính theo mili-giây.
 * @details
 *   Thực hiện 3 cơ chế nền bảo đảm độ tin cậy công nghiệp:
 *     1. Đồng bộ SHM & chart.bin dự phòng mỗi 250 ms (`SHM_SYNC_PERIOD_MS`):
 *        - Bảo đảm tự phục hồi ngay cả nếu gói DGRAM trên `hmi.sock` bị rớt.
 *        - Phát hiện chính xác thời điểm ESP32 vượt quá ngưỡng mất kết nối 15 giây
 *          (`stale_now != g_ui.last_stale_state`) dù `snap.seq` không hề thay đổi.
 *        - Tự phát hiện `chart.bin` mới qua so sánh `cblob.chart_seq != g_ui.prev_chart_seq`.
 *     2. Guard Timeout 5000 ms (`CHART_LOAD_TIMEOUT_MS`) khi đang đứng ở màn Loading.
 *     3. Cập nhật đồng hồ tường (Wall Clock) & ngày Tiếng Việt mỗi 1 giây trên IDLE.
 */
void ui_screens_tick(uint64_t now_ms)
{
    /* Lưu lại mốc CLOCK_MONOTONIC mới nhất để các hàm khác (như nút OK/stale check) sử dụng */
    g_ui.last_now_ms = now_ms;

    /* --- 1. ĐỒNG BỘ SHM ĐỊNH KỲ (250 ms) & PHÁT HIỆN ESP32 OFFLINE (> 15s CLOCK_MONOTONIC) --- */
    if ((now_ms - g_ui.last_shm_ms) >= SHM_SYNC_PERIOD_MS) {
        ce224_shm_snapshot_t snap;
        bool                 stale_now;
        g_ui.last_shm_ms = now_ms;

        /* Đọc dự phòng SHM (tự động remap lại nếu ce224-tcp vừa restart đổi inode) */
        if (ipc_read_shm_snapshot(&snap)) {
            bool first   = !g_ui.has_shm;
            bool changed = (snap.seq != g_ui.last_shm_seq);
            g_ui.shm          = snap;
            g_ui.has_shm      = true;
            g_ui.last_shm_seq = snap.seq;

            /* Đánh giá lại điều kiện quá hạn 15 giây tại mốc now_ms hiện tại */
            stale_now = compute_esp_stale(now_ms);
            /* Chỉ vẽ lại UI khi có 1 trong 3 biến cố: lần đọc đầu tiên, seq đổi, hoặc vừa đổi cạnh ONLINE <-> OFFLINE */
            if (first || changed || (stale_now != g_ui.last_stale_state)) {
                g_ui.local_auto  = (snap.payload.auto_mode != 0U);
                g_ui.local_motor = (snap.payload.motor_state != 0U);
                if (g_ui.state == UI_STATE_IDLE ||
                    g_ui.state == UI_STATE_WATERING_CONTROL) {
                    refresh_sensor_and_pump_ui();
                }
            }
        }

        /* Cơ chế quét dự phòng file /run/ce224/chart.bin khi đang kẹt ở màn Loading
         * (đề phòng gói DGRAM CHART_READY/CHART_ERR bị mất trong kernel socket buffer) */
        if (g_ui.state == UI_STATE_CHART_LOADING) {
            ce224_chart_blob_t cblob;
            /* Xác nhận file hợp lệ CRC32 và có số thứ tự chart_seq mới hơn trước lúc bấm OK */
            if (ipc_read_chart_blob(&cblob) && cblob.chart_seq != g_ui.prev_chart_seq) {
                g_ui.chart_blob = cblob;
                g_ui.has_chart  = true;
                if (cblob.chart_status == (uint32_t)CHART_STATUS_READY) {
                    switch_state(UI_STATE_CHART_VIEW);
                } else if (cblob.chart_status == (uint32_t)CHART_STATUS_ERROR) {
                    show_chart_error_msg("Không có dữ liệu!", "Nhấn ESC để chọn lại");
                }
            }
        }
    }

    /* --- 2. GUARD TIMEOUT 5 GIÂY CHO MÀN HÌNH CHART LOADING --- */
    /* Điều kiện load_start_ms > 0ULL bảo đảm chỉ kích hoạt 1 lần (vì show_chart_error_msg đặt về 0) */
    if (g_ui.state == UI_STATE_CHART_LOADING &&
        g_ui.load_start_ms > 0ULL &&
        (now_ms - g_ui.load_start_ms) >= CHART_LOAD_TIMEOUT_MS) {
        show_chart_error_msg("Quá thời gian chờ SQLite!",
                             "Kiểm tra service ce224-db (ESC)");
    }

    /* --- 3. CẬP NHẬT ĐỒNG HỒ THỜI GIAN THỰC MỖI 1 GIÂY TRÊN MÀN HÌNH IDLE --- */
    time_t now_sec = time(NULL);
    /* Chỉ gọi localtime_r() và cập nhật nhãn LVGL đúng 1 lần mỗi giây để giảm tải CPU/SPI */
    if (now_sec != g_ui.last_clock_sec) {
        struct tm tm_now;
        g_ui.last_clock_sec = now_sec;
        /* Dùng localtime_r() (reentrant/thread-safe POSIX) thay cho localtime() cổ điển */
        if (localtime_r(&now_sec, &tm_now) != NULL) {
            /* Định dạng "Thứ ..., DD/MM/YYYY" (tm_mon tính từ 0..11 nên +1; tm_year tính từ 1900 nên +1900) */
            lv_label_set_text_fmt(g_ui.lbl_idle_date, "%s, %02d/%02d/%04d",
                                  g_vn_weekdays[tm_now.tm_wday % 7],
                                  tm_now.tm_mday, tm_now.tm_mon + 1,
                                  tm_now.tm_year + 1900);
            /* Định dạng giờ địa phương "HH:MM:SS" 24 giờ */
            lv_label_set_text_fmt(g_ui.lbl_idle_time, "%02d:%02d:%02d",
                                  tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec);
        }
    }
}

/**
 * @brief  Trả về trạng thái màn hình đang hoạt động hiện tại của HMI.
 * @return Giá trị enum ui_state_t (0..9).
 */
ui_state_t ui_screens_get_state(void)
{
    return g_ui.state;
}
