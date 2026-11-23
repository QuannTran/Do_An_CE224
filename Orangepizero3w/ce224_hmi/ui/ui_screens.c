/*
 * ui_screens.c — Máy trạng thái Menu & 10 Màn hình LVGL v9 (Architect.md §7.3–7.6)
 *
 * Kiến trúc nhóm CE224 mới:
 *   - Chế độ Tự động (AUTO) được quản lý bởi ESP32; Orange Pi chỉ gửi lệnh
 *     SET_MODE (AUTO/MANUAL) và SET_MOTOR (ON/OFF thủ công) qua Database_manager
 *     tới tiến trình TCP của Bạn A.
 *   - Mọi thay đổi trạng thái bơm / chế độ từ ESP32/TCP hoặc Web Flask (Bạn B)
 *     được đồng bộ 2 chiều qua /dev/shm/ce224_shm lên LCD theo thời gian thực.
 *   - Toàn bộ 10 màn hình cấp phát tĩnh 1 lần lúc ui_screens_init() trong
 *     LVGL built-in pool (không gọi malloc/free).
 */

#include "ui_screens.h"
#include "ui_theme.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#define CHART_LOAD_TIMEOUT_MS   5000ULL
#define SHM_SYNC_PERIOD_MS      250ULL
#define SOIL_DRY_WARN_THRESH    30.0f

/* ------------------------------------------------------------------ */
/* Danh sách nhãn tiếng Việt                                           */
/* ------------------------------------------------------------------ */
static const char * const g_vn_weekdays[7] = {
    "Chủ Nhật", "Thứ Hai", "Thứ Ba", "Thứ Tư",
    "Thứ Năm",  "Thứ Sáu", "Thứ Bảy"
};

/* ------------------------------------------------------------------ */
/* State & Widgets context                                             */
/* ------------------------------------------------------------------ */
typedef struct {
    ui_state_t         state;
    ui_state_t         chart_back_state;
    uint8_t            main_idx;       /* 0: Xem Data, 1: Tưới Cây */
    uint8_t            chart_idx;      /* 0: Nhiệt độ, 1: Ẩm KK, 2: Ẩm Đất */
    uint8_t            range_idx;      /* 0: Một thời gian, 1: Theo số ngày */
    uint8_t            water_idx;      /* 0: Thủ công, 1: Tự động */
    uint8_t            pick_hh;        /* 0..23 */
    uint8_t            pick_mm;        /* 0..59 */
    uint8_t            pick_ss;        /* 0..59 */
    uint8_t            pick_field;     /* 0=Giờ, 1=Phút, 2=Giây */
    uint8_t            pick_days;      /* 1..30 ngày */
    ce224_chart_type_t req_chart_type;
    uint32_t           prev_chart_seq;
    uint64_t           load_start_ms;
    uint64_t           last_shm_ms;
    time_t             last_clock_sec;

    /* Dữ liệu sensor & trạng thái bơm hiện hành */
    ce224_shm_t        shm;
    bool               has_shm;
    bool               local_auto;
    bool               local_motor;
    uint32_t           last_shm_seq;

    /* 10 LVGL screens */
    lv_obj_t *scr_idle;
    lv_obj_t *scr_main_menu;
    lv_obj_t *scr_chart_menu;
    lv_obj_t *scr_chart_range;
    lv_obj_t *scr_chart_time;
    lv_obj_t *scr_chart_days;
    lv_obj_t *scr_chart_load;
    lv_obj_t *scr_chart_view;
    lv_obj_t *scr_water_menu;
    lv_obj_t *scr_water_ctrl;

    /* IDLE widgets */
    lv_obj_t *lbl_idle_temp;
    lv_obj_t *lbl_idle_air;
    lv_obj_t *lbl_idle_soil;
    lv_obj_t *face_ring;
    lv_obj_t *face_eye_l;
    lv_obj_t *face_eye_r;
    lv_obj_t *face_mouth;
    lv_obj_t *lbl_face_state;
    lv_obj_t *pill_idle_mode;
    lv_obj_t *lbl_idle_mode;
    lv_obj_t *pill_idle_pump;
    lv_obj_t *lbl_idle_pump;
    lv_obj_t *lbl_idle_date;
    lv_obj_t *lbl_idle_time;

    /* Menu item cards */
    lv_obj_t *main_items[2];
    lv_obj_t *chart_items[3];
    lv_obj_t *range_items[2];
    lv_obj_t *water_items[2];

    /* Time picker widgets */
    lv_obj_t *lbl_time_chart_name;
    lv_obj_t *time_cards[3];
    lv_obj_t *lbl_time_vals[3];
    lv_obj_t *lbl_time_field;

    /* Days picker widgets */
    lv_obj_t *lbl_days_chart_name;
    lv_obj_t *lbl_days_val;

    /* Chart Loading widgets */
    lv_obj_t *spinner_load;
    lv_obj_t *lbl_load_msg;
    lv_obj_t *lbl_load_sub;

    /* Chart View widgets */
    lv_obj_t          *lbl_chart_title;
    lv_obj_t          *chart_obj;
    lv_chart_series_t *chart_ser;
    lv_obj_t          *lbl_y_max;
    lv_obj_t          *lbl_y_mid;
    lv_obj_t          *lbl_y_min;
    lv_obj_t          *lbl_x_ticks[CE224_CHART_X_TICKS];
    lv_obj_t          *lbl_chart_date;
    lv_obj_t          *lbl_chart_stats;

    /* Watering Control widgets */
    lv_obj_t *pill_ctrl_auto;
    lv_obj_t *lbl_ctrl_auto;
    lv_obj_t *pill_ctrl_pump;
    lv_obj_t *lbl_ctrl_pump;
    lv_obj_t *lbl_ctrl_temp;
    lv_obj_t *lbl_ctrl_air;
    lv_obj_t *lbl_ctrl_soil;
    lv_obj_t *lbl_ctrl_thresh;
} ui_ctx_t;

static ui_ctx_t g_ui;

/* ------------------------------------------------------------------ */
/* Helpers dựng widget cơ bản                                          */
/* ------------------------------------------------------------------ */
static const char *chart_short_name(ce224_chart_type_t t)
{
    switch (t) {
    case CHART_AIR_HUM:
        return "Độ Ẩm Không Khí (%)";
    case CHART_SOIL_HUM:
        return "Độ Ẩm Đất (%)";
    case CHART_TEMP:
    default:
        return "Nhiệt Độ (°C)";
    }
}

static lv_obj_t *create_base_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, UI_COL_BG, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(scr, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(scr, 0, LV_PART_MAIN);
    return scr;
}

static lv_obj_t *create_card(lv_obj_t *parent, int32_t x, int32_t y,
                             int32_t w, int32_t h)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_bg_color(obj, UI_COL_CARD, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(obj, UI_COL_BORDER, LV_PART_MAIN);
    lv_obj_set_style_border_width(obj, UI_CARD_BORDER_W, LV_PART_MAIN);
    lv_obj_set_style_radius(obj, UI_CARD_RADIUS, LV_PART_MAIN);
    lv_obj_set_style_pad_all(obj, 0, LV_PART_MAIN);
    return obj;
}

static lv_obj_t *create_label(lv_obj_t *parent, int32_t x, int32_t y,
                              const lv_font_t *font, lv_color_t col,
                              const char *text)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_obj_set_pos(lbl, x, y);
    lv_obj_set_style_text_font(lbl, font, LV_PART_MAIN);
    lv_obj_set_style_text_color(lbl, col, LV_PART_MAIN);
    lv_label_set_text(lbl, text);
    return lbl;
}

static void create_hline(lv_obj_t *parent, int32_t y)
{
    lv_obj_t *line = lv_obj_create(parent);
    lv_obj_remove_flag(line, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(line, 4, y);
    lv_obj_set_size(line, UI_SCR_W - 8, 1);
    lv_obj_set_style_bg_color(line, UI_COL_DIVIDER, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(line, 0, LV_PART_MAIN);
}

static void create_menu_header(lv_obj_t *scr, const char *title, const char *hint)
{
    lv_obj_t *hdr = create_label(scr, 0, 8, UI_FONT_MEDIUM, UI_COL_TEXT_TITLE, title);
    lv_obj_set_width(hdr, UI_SCR_W);
    lv_obj_set_style_text_align(hdr, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    create_hline(scr, 36);

    create_hline(scr, 212);
    lv_obj_t *ftr = create_label(scr, 0, 218, UI_FONT_SMALL, UI_COL_TEXT_MUTED, hint);
    lv_obj_set_width(ftr, UI_SCR_W);
    lv_obj_set_style_text_align(ftr, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
}

static void update_menu_highlight(lv_obj_t * const items[], uint8_t count,
                                  uint8_t selected)
{
    uint8_t i;
    for (i = 0U; i < count; i++) {
        bool sel = (i == selected);
        lv_obj_set_style_bg_color(items[i], sel ? UI_COL_CARD_SEL : UI_COL_CARD,
                                  LV_PART_MAIN);
        lv_obj_set_style_border_color(items[i],
                                      sel ? UI_COL_BORDER_SEL : UI_COL_BORDER,
                                      LV_PART_MAIN);
        lv_obj_set_style_border_width(items[i],
                                      sel ? UI_SEL_BORDER_W : UI_CARD_BORDER_W,
                                      LV_PART_MAIN);
    }
}

/* ------------------------------------------------------------------ */
/* Cập nhật trạng thái UI Picker & Sensor / Pump                      */
/* ------------------------------------------------------------------ */
static void refresh_time_picker_ui(void)
{
    static const char * const field_hints[3] = {
        "Đang chỉnh: GIỜ (00-23) [1/3]",
        "Đang chỉnh: PHÚT (00-59) [2/3]",
        "Đang chỉnh: GIÂY (00-59) [3/3 -> Xem]"
    };

    lv_label_set_text_fmt(g_ui.lbl_time_chart_name, "%s | Từ mốc -> Hiện tại",
                          chart_short_name(g_ui.req_chart_type));
    lv_label_set_text_fmt(g_ui.lbl_time_vals[0], "%02u", (unsigned int)g_ui.pick_hh);
    lv_label_set_text_fmt(g_ui.lbl_time_vals[1], "%02u", (unsigned int)g_ui.pick_mm);
    lv_label_set_text_fmt(g_ui.lbl_time_vals[2], "%02u", (unsigned int)g_ui.pick_ss);

    update_menu_highlight(g_ui.time_cards, 3U, g_ui.pick_field);
    lv_label_set_text(g_ui.lbl_time_field,
                      field_hints[g_ui.pick_field % 3U]);
}

static void refresh_days_picker_ui(void)
{
    lv_label_set_text_fmt(g_ui.lbl_days_chart_name, "%s | N ngày trước -> Nay",
                          chart_short_name(g_ui.req_chart_type));
    lv_label_set_text_fmt(g_ui.lbl_days_val, "%02u ngày",
                          (unsigned int)g_ui.pick_days);
}

static void update_face_widget(ce224_face_state_t fs)
{
    lv_color_t  col;
    const char *label_txt;

    switch (fs) {
    case FACE_HAPPY:
        col       = UI_COL_OK;
        label_txt = "HAPPY - Đủ nước";
        lv_obj_set_pos(g_ui.face_mouth, 14, 24);
        lv_arc_set_angles(g_ui.face_mouth, 20, 160);
        break;
    case FACE_SAD:
        col       = UI_COL_DANGER;
        label_txt = "KHÁT NƯỚC!";
        lv_obj_set_pos(g_ui.face_mouth, 14, 42);
        lv_arc_set_angles(g_ui.face_mouth, 200, 340);
        break;
    case FACE_HOT:
        col       = UI_COL_TEMP;
        label_txt = "NÓNG (>35°C)";
        lv_obj_set_pos(g_ui.face_mouth, 14, 40);
        lv_arc_set_angles(g_ui.face_mouth, 190, 350);
        break;
    case FACE_NORMAL:
    default:
        col       = UI_COL_AIR;
        label_txt = "BÌNH THƯỜNG";
        lv_obj_set_pos(g_ui.face_mouth, 14, 24);
        lv_arc_set_angles(g_ui.face_mouth, 40, 140);
        break;
    }

    lv_obj_set_style_border_color(g_ui.face_ring, col, LV_PART_MAIN);
    lv_obj_set_style_bg_color(g_ui.face_eye_l, col, LV_PART_MAIN);
    lv_obj_set_style_bg_color(g_ui.face_eye_r, col, LV_PART_MAIN);
    lv_obj_set_style_arc_color(g_ui.face_mouth, col, LV_PART_INDICATOR);
    lv_obj_set_style_text_color(g_ui.lbl_face_state, col, LV_PART_MAIN);
    lv_label_set_text(g_ui.lbl_face_state, label_txt);
}

static void refresh_sensor_and_pump_ui(void)
{
    float              temp = g_ui.has_shm ? g_ui.shm.temperature   : 0.0f;
    float              air  = g_ui.has_shm ? g_ui.shm.air_humidity  : 0.0f;
    float              soil = g_ui.has_shm ? g_ui.shm.soil_humidity : 0.0f;
    ce224_face_state_t face = g_ui.has_shm ? (ce224_face_state_t)g_ui.shm.face_state
                                           : FACE_NORMAL;

    /* IDLE top cards */
    lv_label_set_text_fmt(g_ui.lbl_idle_temp, "%.1f°C", (double)temp);
    lv_label_set_text_fmt(g_ui.lbl_idle_air,  "%.1f%%", (double)air);
    lv_label_set_text_fmt(g_ui.lbl_idle_soil, "%.1f%%", (double)soil);
    lv_obj_set_style_text_color(
        g_ui.lbl_idle_soil,
        (soil < SOIL_DRY_WARN_THRESH) ? UI_COL_DANGER : UI_COL_SOIL,
        LV_PART_MAIN);

    update_face_widget(face);

    /* IDLE status pills */
    lv_obj_set_style_bg_color(g_ui.pill_idle_mode,
                              g_ui.local_auto ? UI_COL_CARD_SEL : UI_COL_CARD,
                              LV_PART_MAIN);
    lv_obj_set_style_border_color(g_ui.pill_idle_mode,
                                  g_ui.local_auto ? UI_COL_BORDER_SEL : UI_COL_BORDER,
                                  LV_PART_MAIN);
    lv_label_set_text(g_ui.lbl_idle_mode,
                      g_ui.local_auto ? "Chế độ: TỰ ĐỘNG" : "Chế độ: THỦ CÔNG");

    lv_obj_set_style_bg_color(g_ui.pill_idle_pump,
                              g_ui.local_motor ? lv_color_hex(0x064E3B) : UI_COL_CARD,
                              LV_PART_MAIN);
    lv_obj_set_style_border_color(g_ui.pill_idle_pump,
                                  g_ui.local_motor ? UI_COL_OK : UI_COL_BORDER,
                                  LV_PART_MAIN);
    lv_label_set_text(g_ui.lbl_idle_pump,
                      g_ui.local_motor ? "Bơm: ĐANG BẬT" : "Bơm: ĐANG TẮT");

    /* WATERING CONTROL widgets */
    lv_obj_set_style_bg_color(g_ui.pill_ctrl_auto,
                              g_ui.local_auto ? lv_color_hex(0x0E7490) : UI_COL_OFF,
                              LV_PART_MAIN);
    lv_label_set_text(g_ui.lbl_ctrl_auto,
                      g_ui.local_auto ? "AUTO: BẬT" : "AUTO: TẮT");

    lv_obj_set_style_bg_color(g_ui.pill_ctrl_pump,
                              g_ui.local_motor ? UI_COL_OK : UI_COL_OFF,
                              LV_PART_MAIN);
    lv_label_set_text(g_ui.lbl_ctrl_pump,
                      g_ui.local_motor ? "TƯỚI: ON" : "TƯỚI: OFF");

    lv_label_set_text_fmt(g_ui.lbl_ctrl_temp, "Nhiệt độ : %.1f °C", (double)temp);
    lv_label_set_text_fmt(g_ui.lbl_ctrl_air,  "Ẩm KK    : %.1f %%", (double)air);
    lv_label_set_text_fmt(g_ui.lbl_ctrl_soil, "Ẩm Đất   : %.1f %%", (double)soil);
    lv_label_set_text(g_ui.lbl_ctrl_thresh,
                      g_ui.local_auto
                          ? "Chế độ AUTO: ESP32 tự quản bơm qua TCP"
                          : "Thủ công: Nhấn OK gửi lệnh Bật/Tắt TCP");
}

static void populate_chart_from_shm(void)
{
    const char *title_txt;
    lv_color_t  line_col;
    uint32_t    cnt;
    uint32_t    i;
    float       vmin;
    float       vmax;
    float       vlast;
    int32_t    *y_arr;

    switch ((ce224_chart_type_t)g_ui.shm.chart_type) {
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

    lv_label_set_text(g_ui.lbl_chart_title, title_txt);
    lv_obj_set_style_line_color(g_ui.chart_obj, line_col, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(g_ui.chart_obj, line_col, LV_PART_INDICATOR);

    cnt = g_ui.shm.chart_count;
    if (cnt == 0U) {
        cnt = 1U;
    }
    if (cnt > CE224_MAX_CHART_POINTS) {
        cnt = CE224_MAX_CHART_POINTS;
    }

    vmin = g_ui.shm.chart_min;
    vmax = g_ui.shm.chart_max;
    if ((vmax - vmin) < 2.0f) {
        vmin -= 1.0f;
        vmax += 1.0f;
    }

    lv_chart_set_point_count(g_ui.chart_obj, cnt);
    lv_chart_set_range(g_ui.chart_obj, LV_CHART_AXIS_PRIMARY_Y,
                       (int32_t)(vmin * 10.0f), (int32_t)(vmax * 10.0f));

    if (cnt > 28U) {
        lv_obj_set_style_size(g_ui.chart_obj, 0, 0, LV_PART_INDICATOR);
    } else {
        lv_obj_set_style_size(g_ui.chart_obj, 4, 4, LV_PART_INDICATOR);
    }

    y_arr = lv_chart_get_y_array(g_ui.chart_obj, g_ui.chart_ser);
    if (y_arr != NULL) {
        for (i = 0U; i < cnt; i++) {
            float v = (g_ui.shm.chart_count > 0U) ? g_ui.shm.chart_values[i] : 0.0f;
            y_arr[i] = (int32_t)(v * 10.0f);
        }
    }
    lv_chart_refresh(g_ui.chart_obj);

    lv_label_set_text_fmt(g_ui.lbl_y_max, "%.0f", (double)vmax);
    lv_label_set_text_fmt(g_ui.lbl_y_mid, "%.0f", (double)((vmin + vmax) * 0.5f));
    lv_label_set_text_fmt(g_ui.lbl_y_min, "%.0f", (double)vmin);

    for (i = 0U; i < CE224_CHART_X_TICKS; i++) {
        char tick_buf[CE224_CHART_TICK_LEN + 1U];
        memcpy(tick_buf, g_ui.shm.chart_x_ticks[i], CE224_CHART_TICK_LEN);
        tick_buf[CE224_CHART_TICK_LEN] = '\0';
        lv_label_set_text(g_ui.lbl_x_ticks[i], tick_buf);
    }

    vlast = (g_ui.shm.chart_count > 0U)
                ? g_ui.shm.chart_values[cnt - 1U]
                : 0.0f;

    lv_label_set_text_fmt(g_ui.lbl_chart_date, "%.31s", g_ui.shm.chart_date);
    lv_label_set_text_fmt(g_ui.lbl_chart_stats,
                          "Cuối:%.1f Min:%.1f Max:%.1f",
                          (double)vlast, (double)g_ui.shm.chart_min,
                          (double)g_ui.shm.chart_max);
}

static void show_chart_error_msg(const char *msg, const char *sub)
{
    g_ui.load_start_ms = 0ULL;
    lv_obj_add_flag(g_ui.spinner_load, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(g_ui.lbl_load_msg, msg);
    lv_label_set_text(g_ui.lbl_load_sub, sub);
}

static void switch_state(ui_state_t next)
{
    g_ui.state = next;
    switch (next) {
    case UI_STATE_IDLE:
        refresh_sensor_and_pump_ui();
        lv_screen_load(g_ui.scr_idle);
        break;
    case UI_STATE_MAIN_MENU:
        update_menu_highlight(g_ui.main_items, 2U, g_ui.main_idx);
        lv_screen_load(g_ui.scr_main_menu);
        break;
    case UI_STATE_CHART_MENU:
        update_menu_highlight(g_ui.chart_items, 3U, g_ui.chart_idx);
        lv_screen_load(g_ui.scr_chart_menu);
        break;
    case UI_STATE_CHART_RANGE_MENU:
        update_menu_highlight(g_ui.range_items, 2U, g_ui.range_idx);
        lv_screen_load(g_ui.scr_chart_range);
        break;
    case UI_STATE_CHART_TIME_PICK:
        refresh_time_picker_ui();
        lv_screen_load(g_ui.scr_chart_time);
        break;
    case UI_STATE_CHART_DAYS_PICK:
        refresh_days_picker_ui();
        lv_screen_load(g_ui.scr_chart_days);
        break;
    case UI_STATE_CHART_LOADING:
        lv_obj_remove_flag(g_ui.spinner_load, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(g_ui.lbl_load_msg, "Vui lòng chờ...");
        lv_label_set_text(g_ui.lbl_load_sub, "Đang truy vấn dữ liệu SQLite...");
        lv_screen_load(g_ui.scr_chart_load);
        break;
    case UI_STATE_CHART_VIEW:
        populate_chart_from_shm();
        lv_screen_load(g_ui.scr_chart_view);
        break;
    case UI_STATE_WATERING_MENU:
        update_menu_highlight(g_ui.water_items, 2U, g_ui.water_idx);
        lv_screen_load(g_ui.scr_water_menu);
        break;
    case UI_STATE_WATERING_CONTROL:
        refresh_sensor_and_pump_ui();
        lv_screen_load(g_ui.scr_water_ctrl);
        break;
    default:
        g_ui.state = UI_STATE_IDLE;
        lv_screen_load(g_ui.scr_idle);
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Dựng 10 màn hình tĩnh                                               */
/* ------------------------------------------------------------------ */
static void build_idle_screen(void)
{
    lv_obj_t *card_t;
    lv_obj_t *card_a;
    lv_obj_t *card_s;

    g_ui.scr_idle = create_base_screen();

    /* Hàng trên: 3 thẻ cảm biến (Y=4..66) */
    card_t = create_card(g_ui.scr_idle, 4,   UI_IDLE_TOP_Y, 100, UI_IDLE_TOP_H);
    card_a = create_card(g_ui.scr_idle, 110, UI_IDLE_TOP_Y, 100, UI_IDLE_TOP_H);
    card_s = create_card(g_ui.scr_idle, 216, UI_IDLE_TOP_Y, 100, UI_IDLE_TOP_H);

    create_label(card_t, 8, 6, UI_FONT_SMALL, UI_COL_TEXT_MUTED, "Nhiệt độ");
    g_ui.lbl_idle_temp = create_label(card_t, 8, 28, UI_FONT_MEDIUM, UI_COL_TEMP, "--.-°C");

    create_label(card_a, 8, 6, UI_FONT_SMALL, UI_COL_TEXT_MUTED, "Ẩm KK");
    g_ui.lbl_idle_air = create_label(card_a, 8, 28, UI_FONT_MEDIUM, UI_COL_AIR, "--.-%");

    create_label(card_s, 8, 6, UI_FONT_SMALL, UI_COL_TEXT_MUTED, "Ẩm đất");
    g_ui.lbl_idle_soil = create_label(card_s, 8, 28, UI_FONT_MEDIUM, UI_COL_SOIL, "--.-%");

    create_hline(g_ui.scr_idle, 70);

    /* Vùng giữa: Khuôn mặt 76x76 + Trạng thái cây & Bơm */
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

    g_ui.face_eye_l = lv_obj_create(g_ui.face_ring);
    lv_obj_set_pos(g_ui.face_eye_l, 18, 20);
    lv_obj_set_size(g_ui.face_eye_l, 9, 9);
    lv_obj_set_style_radius(g_ui.face_eye_l, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_border_width(g_ui.face_eye_l, 0, LV_PART_MAIN);

    g_ui.face_eye_r = lv_obj_create(g_ui.face_ring);
    lv_obj_set_pos(g_ui.face_eye_r, 43, 20);
    lv_obj_set_size(g_ui.face_eye_r, 9, 9);
    lv_obj_set_style_radius(g_ui.face_eye_r, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_border_width(g_ui.face_eye_r, 0, LV_PART_MAIN);

    g_ui.face_mouth = lv_arc_create(g_ui.face_ring);
    lv_obj_remove_flag(g_ui.face_mouth, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(g_ui.face_mouth, 42, 34);
    lv_obj_set_pos(g_ui.face_mouth, 14, 24);
    lv_arc_set_bg_angles(g_ui.face_mouth, 0, 360);
    lv_arc_set_angles(g_ui.face_mouth, 40, 140);
    lv_obj_set_style_arc_opa(g_ui.face_mouth, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_width(g_ui.face_mouth, 4, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(g_ui.face_mouth, LV_OPA_TRANSP, LV_PART_KNOB);

    g_ui.lbl_face_state = create_label(g_ui.scr_idle, 104, 80,
                                       UI_FONT_MEDIUM, UI_COL_AIR, "BÌNH THƯỜNG");

    g_ui.pill_idle_mode = create_card(g_ui.scr_idle, 104, 114, 206, 30);
    g_ui.lbl_idle_mode  = create_label(g_ui.pill_idle_mode, 10, 4,
                                       UI_FONT_SMALL, UI_COL_TEXT, "Chế độ: THỦ CÔNG");

    g_ui.pill_idle_pump = create_card(g_ui.scr_idle, 104, 150, 206, 30);
    g_ui.lbl_idle_pump  = create_label(g_ui.pill_idle_pump, 10, 4,
                                       UI_FONT_SMALL, UI_COL_TEXT, "Bơm: ĐANG TẮT");

    /* Hàng dưới: Ngày + Giờ + Gợi ý [OK] Menu */
    create_hline(g_ui.scr_idle, 190);
    g_ui.lbl_idle_date = create_label(g_ui.scr_idle, 8, 195,
                                      UI_FONT_SMALL, UI_COL_TEXT_MUTED,
                                      "Đang đồng bộ ngày...");
    g_ui.lbl_idle_time = create_label(g_ui.scr_idle, 8, 214,
                                      UI_FONT_MEDIUM, UI_COL_TEXT, "--:--:--");
    create_label(g_ui.scr_idle, 226, 216, UI_FONT_SMALL, UI_COL_TEXT_TITLE, "[OK] Menu");
}

static void build_menu_screens(void)
{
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

    /* MAIN MENU */
    g_ui.scr_main_menu = create_base_screen();
    create_menu_header(g_ui.scr_main_menu, "MENU CHÍNH",
                       "[UP/DOWN] Chọn   [OK] Vào   [ESC] Thoát");
    for (i = 0U; i < 2U; i++) {
        g_ui.main_items[i] = create_card(g_ui.scr_main_menu, 18,
                                         58 + ((int32_t)i * 68), 284, 52);
        create_label(g_ui.main_items[i], 16, 13, UI_FONT_MEDIUM, UI_COL_TEXT,
                     main_labels[i]);
    }

    /* CHART MENU */
    g_ui.scr_chart_menu = create_base_screen();
    create_menu_header(g_ui.scr_chart_menu, "XEM DỮ LIỆU BIỂU ĐỒ",
                       "[UP/DOWN] Chọn   [OK] Tiếp   [ESC] Quay lại");
    for (i = 0U; i < 3U; i++) {
        g_ui.chart_items[i] = create_card(g_ui.scr_chart_menu, 18,
                                          48 + ((int32_t)i * 52), 284, 44);
        create_label(g_ui.chart_items[i], 14, 9, UI_FONT_MEDIUM, UI_COL_TEXT,
                     chart_labels[i]);
    }

    /* CHART RANGE MENU */
    g_ui.scr_chart_range = create_base_screen();
    create_menu_header(g_ui.scr_chart_range, "KHOẢNG THỜI GIAN",
                       "[UP/DN] Chọn   [OK] Chỉnh   [ESC] Quay lại");
    for (i = 0U; i < 2U; i++) {
        g_ui.range_items[i] = create_card(g_ui.scr_chart_range, 16,
                                          58 + ((int32_t)i * 68), 288, 52);
        create_label(g_ui.range_items[i], 14, 13, UI_FONT_MEDIUM, UI_COL_TEXT,
                     range_labels[i]);
    }

    /* WATERING MENU */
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

static void build_chart_screens(void)
{
    static const int32_t      box_x[3]     = { 38, 128, 218 };
    static const char * const unit_lbl[3]  = { "Giờ", "Phút", "Giây" };
    lv_obj_t                 *days_card;
    lv_obj_t                 *colon1;
    lv_obj_t                 *colon2;
    lv_obj_t                 *days_info;
    uint32_t                  i;

    /* CHART TIME PICKER (HH:MM:SS) */
    g_ui.scr_chart_time = create_base_screen();
    create_menu_header(g_ui.scr_chart_time, "CHỌN MỐC THỜI GIAN",
                       "[UP/DN] Chỉnh   [OK] Tiếp/Xem   [ESC] Lùi");

    g_ui.lbl_time_chart_name = create_label(g_ui.scr_chart_time, 0, 44,
                                            UI_FONT_SMALL, UI_COL_TEXT_MUTED,
                                            "Nhiệt Độ (°C) | Từ mốc -> Hiện tại");
    lv_obj_set_width(g_ui.lbl_time_chart_name, UI_SCR_W);
    lv_obj_set_style_text_align(g_ui.lbl_time_chart_name, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    for (i = 0U; i < 3U; i++) {
        lv_obj_t *ulbl;
        g_ui.time_cards[i] = create_card(g_ui.scr_chart_time, box_x[i], 70, 64, 62);
        g_ui.lbl_time_vals[i] = create_label(g_ui.time_cards[i], 0, 14,
                                             UI_FONT_LARGE, UI_COL_TEXT, "00");
        lv_obj_set_width(g_ui.lbl_time_vals[i], 64);
        lv_obj_set_style_text_align(g_ui.lbl_time_vals[i], LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

        ulbl = create_label(g_ui.scr_chart_time, box_x[i], 136,
                            UI_FONT_SMALL, UI_COL_TEXT_MUTED, unit_lbl[i]);
        lv_obj_set_width(ulbl, 64);
        lv_obj_set_style_text_align(ulbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    }

    colon1 = create_label(g_ui.scr_chart_time, 104, 84, UI_FONT_LARGE, UI_COL_TEXT_TITLE, ":");
    lv_obj_set_width(colon1, 22);
    lv_obj_set_style_text_align(colon1, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    colon2 = create_label(g_ui.scr_chart_time, 194, 84, UI_FONT_LARGE, UI_COL_TEXT_TITLE, ":");
    lv_obj_set_width(colon2, 22);
    lv_obj_set_style_text_align(colon2, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    g_ui.lbl_time_field = create_label(g_ui.scr_chart_time, 0, 170,
                                       UI_FONT_SMALL, UI_COL_WARN,
                                       "Đang chỉnh: GIỜ (00-23) [1/3]");
    lv_obj_set_width(g_ui.lbl_time_field, UI_SCR_W);
    lv_obj_set_style_text_align(g_ui.lbl_time_field, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    /* CHART DAYS PICKER (1..30 ngày) */
    g_ui.scr_chart_days = create_base_screen();
    create_menu_header(g_ui.scr_chart_days, "CHỌN SỐ NGÀY XEM",
                       "[UP/DN] +/- ngày   [OK] Xem   [ESC] Lùi");

    g_ui.lbl_days_chart_name = create_label(g_ui.scr_chart_days, 0, 48,
                                            UI_FONT_SMALL, UI_COL_TEXT_MUTED,
                                            "Nhiệt Độ (°C) | N ngày trước -> Nay");
    lv_obj_set_width(g_ui.lbl_days_chart_name, UI_SCR_W);
    lv_obj_set_style_text_align(g_ui.lbl_days_chart_name, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    days_card = create_card(g_ui.scr_chart_days, 60, 78, 200, 68);
    lv_obj_set_style_bg_color(days_card, UI_COL_CARD_SEL, LV_PART_MAIN);
    lv_obj_set_style_border_color(days_card, UI_COL_BORDER_SEL, LV_PART_MAIN);
    lv_obj_set_style_border_width(days_card, UI_SEL_BORDER_W, LV_PART_MAIN);

    g_ui.lbl_days_val = create_label(days_card, 0, 20, UI_FONT_LARGE, UI_COL_TEXT, "01 ngày");
    lv_obj_set_width(g_ui.lbl_days_val, 200);
    lv_obj_set_style_text_align(g_ui.lbl_days_val, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    days_info = create_label(g_ui.scr_chart_days, 0, 166, UI_FONT_SMALL, UI_COL_WARN,
                             "Phạm vi hợp lệ: 1 đến 30 ngày");
    lv_obj_set_width(days_info, UI_SCR_W);
    lv_obj_set_style_text_align(days_info, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    /* CHART LOADING */
    g_ui.scr_chart_load = create_base_screen();
    g_ui.spinner_load = lv_spinner_create(g_ui.scr_chart_load);
    lv_spinner_set_anim_params(g_ui.spinner_load, 900, 220);
    lv_obj_set_size(g_ui.spinner_load, 54, 54);
    lv_obj_set_pos(g_ui.spinner_load, (UI_SCR_W - 54) / 2, 56);

    g_ui.lbl_load_msg = create_label(g_ui.scr_chart_load, 0, 128,
                                     UI_FONT_MEDIUM, UI_COL_TEXT_TITLE,
                                     "Vui lòng chờ...");
    lv_obj_set_width(g_ui.lbl_load_msg, UI_SCR_W);
    lv_obj_set_style_text_align(g_ui.lbl_load_msg, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    g_ui.lbl_load_sub = create_label(g_ui.scr_chart_load, 0, 160,
                                     UI_FONT_SMALL, UI_COL_TEXT_MUTED,
                                     "Đang truy vấn dữ liệu SQLite...");
    lv_obj_set_width(g_ui.lbl_load_sub, UI_SCR_W);
    lv_obj_set_style_text_align(g_ui.lbl_load_sub, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    create_label(g_ui.scr_chart_load, 112, 214, UI_FONT_SMALL,
                 UI_COL_TEXT_MUTED, "[ESC] Hủy bỏ");

    /* CHART VIEW (Architect.md §7.5) */
    g_ui.scr_chart_view = create_base_screen();
    g_ui.lbl_chart_title = create_label(g_ui.scr_chart_view, 0, 4,
                                        UI_FONT_MEDIUM, UI_COL_TEXT_TITLE,
                                        "Biểu Đồ");
    lv_obj_set_width(g_ui.lbl_chart_title, UI_SCR_W);
    lv_obj_set_style_text_align(g_ui.lbl_chart_title, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    create_hline(g_ui.scr_chart_view, 30);

    /* Nhãn trục Y bên trái */
    g_ui.lbl_y_max = create_label(g_ui.scr_chart_view, 2, UI_CHART_BOX_Y,
                                  UI_FONT_SMALL, UI_COL_TEXT_MUTED, "100");
    g_ui.lbl_y_mid = create_label(g_ui.scr_chart_view, 2,
                                  UI_CHART_BOX_Y + (UI_CHART_BOX_H / 2) - 8,
                                  UI_FONT_SMALL, UI_COL_TEXT_MUTED, "50");
    g_ui.lbl_y_min = create_label(g_ui.scr_chart_view, 2,
                                  UI_CHART_BOX_Y + UI_CHART_BOX_H - 16,
                                  UI_FONT_SMALL, UI_COL_TEXT_MUTED, "0");

    /* Biểu đồ chính lv_chart */
    g_ui.chart_obj = lv_chart_create(g_ui.scr_chart_view);
    lv_obj_set_pos(g_ui.chart_obj, UI_CHART_BOX_X, UI_CHART_BOX_Y);
    lv_obj_set_size(g_ui.chart_obj, UI_CHART_BOX_W, UI_CHART_BOX_H);
    lv_chart_set_type(g_ui.chart_obj, LV_CHART_TYPE_LINE);
    lv_chart_set_div_line_count(g_ui.chart_obj, 4, 5);
    lv_obj_set_style_bg_color(g_ui.chart_obj, UI_COL_CARD, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(g_ui.chart_obj, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(g_ui.chart_obj, UI_COL_BORDER, LV_PART_MAIN);
    lv_obj_set_style_border_width(g_ui.chart_obj, 1, LV_PART_MAIN);
    lv_obj_set_style_line_color(g_ui.chart_obj, lv_color_hex(0x1F2937), LV_PART_MAIN);
    lv_obj_set_style_line_width(g_ui.chart_obj, 2, LV_PART_ITEMS);
    lv_obj_set_style_pad_all(g_ui.chart_obj, 4, LV_PART_MAIN);

    g_ui.chart_ser = lv_chart_add_series(g_ui.chart_obj, UI_COL_TEMP,
                                         LV_CHART_AXIS_PRIMARY_Y);

    /* Nhãn trục X */
    for (i = 0U; i < CE224_CHART_X_TICKS; i++) {
        int32_t tx = UI_CHART_BOX_X +
                     (int32_t)((i * (UI_CHART_BOX_W - 36U)) / (CE224_CHART_X_TICKS - 1U));
        g_ui.lbl_x_ticks[i] = create_label(g_ui.scr_chart_view, tx,
                                           UI_CHART_BOX_Y + UI_CHART_BOX_H + 3,
                                           UI_FONT_SMALL, UI_COL_TEXT_MUTED, "--:--");
    }

    create_hline(g_ui.scr_chart_view, 206);
    g_ui.lbl_chart_date = create_label(g_ui.scr_chart_view, 4, 212,
                                       UI_FONT_SMALL, UI_COL_TEXT, "--/--");
    g_ui.lbl_chart_stats = create_label(g_ui.scr_chart_view, 112, 212,
                                        UI_FONT_SMALL, UI_COL_TEXT_TITLE,
                                        "Cuối:--");
    lv_obj_set_width(g_ui.lbl_chart_stats, 204);
    lv_obj_set_style_text_align(g_ui.lbl_chart_stats, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
}

static void build_watering_control_screen(void)
{
    lv_obj_t *sensor_box;

    /* WATERING CONTROL (Architect.md §7.6) */
    g_ui.scr_water_ctrl = create_base_screen();

    g_ui.pill_ctrl_auto = create_card(g_ui.scr_water_ctrl, 8, 8, 148, 40);
    g_ui.lbl_ctrl_auto  = create_label(g_ui.pill_ctrl_auto, 0, 8,
                                       UI_FONT_MEDIUM, UI_COL_TEXT, "AUTO: TẮT");
    lv_obj_set_width(g_ui.lbl_ctrl_auto, 148);
    lv_obj_set_style_text_align(g_ui.lbl_ctrl_auto, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    g_ui.pill_ctrl_pump = create_card(g_ui.scr_water_ctrl, 164, 8, 148, 40);
    g_ui.lbl_ctrl_pump  = create_label(g_ui.pill_ctrl_pump, 0, 8,
                                       UI_FONT_MEDIUM, UI_COL_TEXT, "TƯỚI: OFF");
    lv_obj_set_width(g_ui.lbl_ctrl_pump, 148);
    lv_obj_set_style_text_align(g_ui.lbl_ctrl_pump, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    sensor_box = create_card(g_ui.scr_water_ctrl, 8, 56, 304, 110);
    g_ui.lbl_ctrl_temp   = create_label(sensor_box, 12, 8,  UI_FONT_MEDIUM, UI_COL_TEMP, "Nhiệt độ : --.- °C");
    g_ui.lbl_ctrl_air    = create_label(sensor_box, 12, 36, UI_FONT_MEDIUM, UI_COL_AIR,  "Ẩm KK    : --.- %");
    g_ui.lbl_ctrl_soil   = create_label(sensor_box, 12, 64, UI_FONT_MEDIUM, UI_COL_SOIL, "Ẩm Đất   : --.- %");
    g_ui.lbl_ctrl_thresh = create_label(sensor_box, 12, 89, UI_FONT_SMALL, UI_COL_TEXT_MUTED, "");

    create_hline(g_ui.scr_water_ctrl, 174);
    create_label(g_ui.scr_water_ctrl, 8, 180, UI_FONT_SMALL, UI_COL_TEXT_MUTED,
                 "[UP/DOWN] Chuyển chế độ AUTO / Thủ công");
    create_label(g_ui.scr_water_ctrl, 8, 198, UI_FONT_SMALL, UI_COL_TEXT_MUTED,
                 "[OK] Bật/Tắt tưới (Thủ công)");
    create_label(g_ui.scr_water_ctrl, 8, 216, UI_FONT_SMALL, UI_COL_TEXT_TITLE,
                 "[ESC] Quay lại menu trước");
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

void ui_screens_init(void)
{
    memset(&g_ui, 0, sizeof(g_ui));
    g_ui.state            = UI_STATE_IDLE;
    g_ui.chart_back_state = UI_STATE_CHART_RANGE_MENU;
    g_ui.pick_days        = 1U;

    build_idle_screen();
    build_menu_screens();
    build_chart_screens();
    build_watering_control_screen();

    /* Đọc thử dữ liệu ban đầu nếu Python đã khởi tạo SHM */
    if (ipc_read_shm_snapshot(&g_ui.shm)) {
        g_ui.has_shm      = true;
        g_ui.last_shm_seq = g_ui.shm.seq;
        g_ui.local_auto   = (g_ui.shm.auto_mode != 0U);
        g_ui.local_motor  = (g_ui.shm.motor_state != 0U);
    }

    switch_state(UI_STATE_IDLE);
}

void ui_screens_handle_button(btn_id_t btn)
{
    if (btn == BTN_NONE) {
        return;
    }

    switch (g_ui.state) {
    case UI_STATE_IDLE:
        if (btn == BTN_OK) {
            g_ui.main_idx = 0U;
            switch_state(UI_STATE_MAIN_MENU);
        }
        break;

    case UI_STATE_MAIN_MENU:
        if (btn == BTN_UP || btn == BTN_DOWN) {
            g_ui.main_idx = (uint8_t)((g_ui.main_idx + 1U) % 2U);
            update_menu_highlight(g_ui.main_items, 2U, g_ui.main_idx);
        } else if (btn == BTN_OK) {
            if (g_ui.main_idx == 0U) {
                g_ui.chart_idx = 0U;
                switch_state(UI_STATE_CHART_MENU);
            } else {
                g_ui.water_idx = 0U;
                switch_state(UI_STATE_WATERING_MENU);
            }
        } else if (btn == BTN_ESC) {
            switch_state(UI_STATE_IDLE);
        }
        break;

    case UI_STATE_CHART_MENU:
        if (btn == BTN_UP) {
            g_ui.chart_idx = (g_ui.chart_idx == 0U) ? 2U : (uint8_t)(g_ui.chart_idx - 1U);
            update_menu_highlight(g_ui.chart_items, 3U, g_ui.chart_idx);
        } else if (btn == BTN_DOWN) {
            g_ui.chart_idx = (uint8_t)((g_ui.chart_idx + 1U) % 3U);
            update_menu_highlight(g_ui.chart_items, 3U, g_ui.chart_idx);
        } else if (btn == BTN_OK) {
            g_ui.req_chart_type = (ce224_chart_type_t)g_ui.chart_idx;
            g_ui.range_idx      = 0U;
            switch_state(UI_STATE_CHART_RANGE_MENU);
        } else if (btn == BTN_ESC) {
            switch_state(UI_STATE_MAIN_MENU);
        }
        break;

    case UI_STATE_CHART_RANGE_MENU:
        if (btn == BTN_UP || btn == BTN_DOWN) {
            g_ui.range_idx = (uint8_t)((g_ui.range_idx + 1U) % 2U);
            update_menu_highlight(g_ui.range_items, 2U, g_ui.range_idx);
        } else if (btn == BTN_OK) {
            if (g_ui.range_idx == 0U) {
                g_ui.pick_hh    = 0U;
                g_ui.pick_mm    = 0U;
                g_ui.pick_ss    = 0U;
                g_ui.pick_field = 0U;
                switch_state(UI_STATE_CHART_TIME_PICK);
            } else {
                g_ui.pick_days = 1U;
                switch_state(UI_STATE_CHART_DAYS_PICK);
            }
        } else if (btn == BTN_ESC) {
            switch_state(UI_STATE_CHART_MENU);
        }
        break;

    case UI_STATE_CHART_TIME_PICK:
        if (btn == BTN_UP) {
            if (g_ui.pick_field == 0U) {
                g_ui.pick_hh = (uint8_t)((g_ui.pick_hh + 1U) % 24U);
            } else if (g_ui.pick_field == 1U) {
                g_ui.pick_mm = (uint8_t)((g_ui.pick_mm + 1U) % 60U);
            } else {
                g_ui.pick_ss = (uint8_t)((g_ui.pick_ss + 1U) % 60U);
            }
            refresh_time_picker_ui();
        } else if (btn == BTN_DOWN) {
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
                g_ui.pick_field++;
                refresh_time_picker_ui();
            } else {
                g_ui.prev_chart_seq   = g_ui.has_shm ? g_ui.shm.chart_seq : 0U;
                g_ui.load_start_ms    = g_ui.last_shm_ms;
                g_ui.chart_back_state = UI_STATE_CHART_TIME_PICK;
                switch_state(UI_STATE_CHART_LOADING);
                (void)ipc_request_chart_time(g_ui.req_chart_type,
                                             g_ui.pick_hh, g_ui.pick_mm, g_ui.pick_ss);
            }
        } else if (btn == BTN_ESC) {
            if (g_ui.pick_field > 0U) {
                g_ui.pick_field--;
                refresh_time_picker_ui();
            } else {
                switch_state(UI_STATE_CHART_RANGE_MENU);
            }
        }
        break;

    case UI_STATE_CHART_DAYS_PICK:
        if (btn == BTN_UP) {
            g_ui.pick_days = (g_ui.pick_days < 30U) ? (uint8_t)(g_ui.pick_days + 1U) : 1U;
            refresh_days_picker_ui();
        } else if (btn == BTN_DOWN) {
            g_ui.pick_days = (g_ui.pick_days > 1U) ? (uint8_t)(g_ui.pick_days - 1U) : 30U;
            refresh_days_picker_ui();
        } else if (btn == BTN_OK) {
            g_ui.prev_chart_seq   = g_ui.has_shm ? g_ui.shm.chart_seq : 0U;
            g_ui.load_start_ms    = g_ui.last_shm_ms;
            g_ui.chart_back_state = UI_STATE_CHART_DAYS_PICK;
            switch_state(UI_STATE_CHART_LOADING);
            (void)ipc_request_chart_days(g_ui.req_chart_type, g_ui.pick_days);
        } else if (btn == BTN_ESC) {
            switch_state(UI_STATE_CHART_RANGE_MENU);
        }
        break;

    case UI_STATE_CHART_LOADING:
        if (btn == BTN_ESC) {
            switch_state(g_ui.chart_back_state);
        }
        break;

    case UI_STATE_CHART_VIEW:
        if (btn == BTN_ESC) {
            switch_state(UI_STATE_CHART_RANGE_MENU);
        }
        break;

    case UI_STATE_WATERING_MENU:
        if (btn == BTN_UP || btn == BTN_DOWN) {
            g_ui.water_idx = (uint8_t)((g_ui.water_idx + 1U) % 2U);
            update_menu_highlight(g_ui.water_items, 2U, g_ui.water_idx);
        } else if (btn == BTN_OK) {
            g_ui.local_auto = (g_ui.water_idx == 1U);
            (void)ipc_send_mode_cmd(g_ui.local_auto);
            switch_state(UI_STATE_WATERING_CONTROL);
        } else if (btn == BTN_ESC) {
            switch_state(UI_STATE_MAIN_MENU);
        }
        break;

    case UI_STATE_WATERING_CONTROL:
        if (btn == BTN_UP || btn == BTN_DOWN) {
            g_ui.local_auto = !g_ui.local_auto;
            (void)ipc_send_mode_cmd(g_ui.local_auto);
            refresh_sensor_and_pump_ui();
        } else if (btn == BTN_OK) {
            if (g_ui.local_auto) {
                /* Chuyển sang thủ công khi người dùng chủ động nhấn OK ép bơm */
                g_ui.local_auto = false;
                (void)ipc_send_mode_cmd(false);
            }
            g_ui.local_motor = !g_ui.local_motor;
            (void)ipc_send_motor_cmd(g_ui.local_motor ? 1U : 0U, false);
            refresh_sensor_and_pump_ui();
        } else if (btn == BTN_ESC) {
            switch_state(UI_STATE_WATERING_MENU);
        }
        break;

    default:
        switch_state(UI_STATE_IDLE);
        break;
    }
}

void ui_screens_handle_ipc(const ipc_event_t *ev)
{
    if (!ev) {
        return;
    }

    switch (ev->type) {
    case IPC_EV_SENSOR_UPD:
        if (ipc_read_shm_snapshot(&g_ui.shm)) {
            g_ui.has_shm      = true;
            g_ui.last_shm_seq = g_ui.shm.seq;
            g_ui.local_auto   = (g_ui.shm.auto_mode != 0U);
            g_ui.local_motor  = (g_ui.shm.motor_state != 0U);
            if (g_ui.state == UI_STATE_IDLE ||
                g_ui.state == UI_STATE_WATERING_CONTROL) {
                refresh_sensor_and_pump_ui();
            }
        }
        break;

    case IPC_EV_CHART_READY:
        if (ipc_read_shm_snapshot(&g_ui.shm)) {
            g_ui.has_shm = true;
            if (g_ui.state == UI_STATE_CHART_LOADING &&
                g_ui.shm.chart_status == (uint32_t)CHART_STATUS_READY) {
                switch_state(UI_STATE_CHART_VIEW);
            }
        }
        break;

    case IPC_EV_CHART_ERR:
        if (g_ui.state == UI_STATE_CHART_LOADING) {
            show_chart_error_msg("Không có dữ liệu!", "Nhấn ESC để chọn lại");
        }
        break;

    case IPC_EV_BTN_INJECT:
        ui_screens_handle_button((btn_id_t)ev->arg0);
        break;

    case IPC_EV_PING:
    case IPC_EV_NONE:
    default:
        break;
    }
}

void ui_screens_tick(uint64_t now_ms)
{
    /* 1. Đồng bộ SHM định kỳ (phòng trường hợp socket wakeup bị bỏ lỡ) */
    if ((now_ms - g_ui.last_shm_ms) >= SHM_SYNC_PERIOD_MS) {
        ce224_shm_t snap;
        g_ui.last_shm_ms = now_ms;

        if (ipc_read_shm_snapshot(&snap)) {
            bool first   = !g_ui.has_shm;
            bool changed = (snap.seq != g_ui.last_shm_seq);
            g_ui.shm          = snap;
            g_ui.has_shm      = true;
            g_ui.last_shm_seq = snap.seq;

            if (first || changed) {
                g_ui.local_auto  = (snap.auto_mode != 0U);
                g_ui.local_motor = (snap.motor_state != 0U);
                if (g_ui.state == UI_STATE_IDLE ||
                    g_ui.state == UI_STATE_WATERING_CONTROL) {
                    refresh_sensor_and_pump_ui();
                }
            }
            if (g_ui.state == UI_STATE_CHART_LOADING &&
                snap.chart_seq != g_ui.prev_chart_seq) {
                if (snap.chart_status == (uint32_t)CHART_STATUS_READY) {
                    switch_state(UI_STATE_CHART_VIEW);
                } else if (snap.chart_status == (uint32_t)CHART_STATUS_ERROR) {
                    show_chart_error_msg("Không có dữ liệu!", "Nhấn ESC để chọn lại");
                }
            }
        }
    }

    /* 2. Guard timeout cho màn hình Loading */
    if (g_ui.state == UI_STATE_CHART_LOADING &&
        g_ui.load_start_ms > 0ULL &&
        (now_ms - g_ui.load_start_ms) >= CHART_LOAD_TIMEOUT_MS) {
        show_chart_error_msg("Quá thời gian chờ SQLite!",
                             "Kiểm tra service ce224-db (ESC)");
    }

    /* 3. Cập nhật đồng hồ thực mỗi 1 giây trên IDLE */
    time_t now_sec = time(NULL);
    if (now_sec != g_ui.last_clock_sec) {
        struct tm tm_now;
        g_ui.last_clock_sec = now_sec;
        if (localtime_r(&now_sec, &tm_now) != NULL) {
            lv_label_set_text_fmt(g_ui.lbl_idle_date, "%s, %02d/%02d/%04d",
                                  g_vn_weekdays[tm_now.tm_wday % 7],
                                  tm_now.tm_mday, tm_now.tm_mon + 1,
                                  tm_now.tm_year + 1900);
            lv_label_set_text_fmt(g_ui.lbl_idle_time, "%02d:%02d:%02d",
                                  tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec);
        }
    }
}

ui_state_t ui_screens_get_state(void)
{
    return g_ui.state;
}
