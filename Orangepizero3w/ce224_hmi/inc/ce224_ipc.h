/*
 * ce224_ipc.h — POSIX Shared Memory + Unix Domain Socket IPC Protocol
 *
 * Dùng chung layout nhị phân giữa tiến trình C (ce224_hmi) và tiến trình
 * Python SQLite (Database_manager.py).
 *
 * Nguyên tắc kiến trúc:
 *   - Data Plane (Zero-Copy): POSIX Shared Memory (/dev/shm/ce224_shm) dùng
 *     cơ chế Seqlock (seq lẻ = đang ghi, seq chẵn = đọc ổn định).
 *   - Control Plane (Event-driven): Unix Domain DGRAM Socket (/run/ce224_hmi.sock
 *     và /run/ce224_db.sock), tránh busy-polling 100% CPU.
 */
#ifndef CE224_IPC_H
#define CE224_IPC_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CE224_SHM_NAME        "/ce224_shm"
#define CE224_SHM_MAGIC       0x43453234U  /* "CE24" */
#define CE224_SHM_VERSION     1U

#define CE224_HMI_SOCK        "/run/ce224_hmi.sock"
#define CE224_DB_SOCK         "/run/ce224_db.sock"

#define CE224_MAX_CHART_POINTS 120U
#define CE224_CHART_X_TICKS    6U
#define CE224_CHART_TICK_LEN   8U

typedef enum {
    FACE_SAD    = 0,  /* Độ ẩm đất < 30% */
    FACE_NORMAL = 1,  /* Độ ẩm đất 30..60% */
    FACE_HAPPY  = 2,  /* Độ ẩm đất > 60% */
    FACE_HOT    = 3   /* Nhiệt độ > 35°C */
} ce224_face_state_t;

typedef enum {
    CHART_TEMP     = 0,  /* Biểu đồ Nhiệt độ (°C) */
    CHART_AIR_HUM  = 1,  /* Biểu đồ Độ ẩm Không khí (%) */
    CHART_SOIL_HUM = 2   /* Biểu đồ Độ ẩm Đất (%) */
} ce224_chart_type_t;

typedef enum {
    CHART_STATUS_IDLE    = 0,
    CHART_STATUS_LOADING = 1,
    CHART_STATUS_READY   = 2,
    CHART_STATUS_ERROR   = 3
} ce224_chart_status_t;

/*
 * Layout chuẩn khớp 100% với Python struct.Struct(
 *     "<4I 3f 3I Q 32s 4I 2f 32s 120f 48s"
 * ) -> Tổng kích thước: 664 bytes, căn lề 8 bytes tự nhiên (0 padding).
 */
typedef struct {
    /* Header + Seqlock (16 bytes) */
    volatile uint32_t seq;         /* Chẵn = hợp lệ, Lẻ = Python đang ghi */
    uint32_t          magic;       /* CE224_SHM_MAGIC */
    uint32_t          version;     /* CE224_SHM_VERSION */
    uint32_t          reserved0;

    /* Real-time sensor + pump state (24 bytes) */
    float             temperature;   /* °C */
    float             air_humidity;  /* % RH */
    float             soil_humidity; /* % Soil */
    uint32_t          face_state;    /* ce224_face_state_t */
    uint32_t          motor_state;   /* 0 = OFF, 1 = ON */
    uint32_t          auto_mode;     /* 0 = MANUAL, 1 = AUTO */

    /* Timestamp (40 bytes) */
    uint64_t          sensor_epoch_ms;
    char              timestamp_str[32]; /* "YYYY-MM-DD HH:MM:SS" */

    /* Chart data block (584 bytes) */
    uint32_t          chart_seq;
    uint32_t          chart_type;    /* ce224_chart_type_t */
    uint32_t          chart_status;  /* ce224_chart_status_t */
    uint32_t          chart_count;   /* Số điểm hợp lệ: 0..120 */
    float             chart_min;
    float             chart_max;
    char              chart_date[32];
    float             chart_values[CE224_MAX_CHART_POINTS];
    char              chart_x_ticks[CE224_CHART_X_TICKS][CE224_CHART_TICK_LEN];
} ce224_shm_t;

typedef enum {
    IPC_EV_NONE        = 0,
    IPC_EV_SENSOR_UPD  = 1,
    IPC_EV_CHART_READY = 2,
    IPC_EV_CHART_ERR   = 3,
    IPC_EV_BTN_INJECT  = 4,
    IPC_EV_PING        = 5
} ipc_event_type_t;

typedef struct {
    ipc_event_type_t type;
    uint32_t         arg0;     /* chart_type hoặc btn_id */
    char             text[64];
} ipc_event_t;

/**
 * ipc_init() - Mở/mapping POSIX SHM (chế độ đọc) và tạo Unix DGRAM socket
 *              /run/ce224_hmi.sock (non-blocking).
 */
int32_t ipc_init(void);

/**
 * ipc_deinit() - Đóng SHM mmap và xóa socket.
 */
void    ipc_deinit(void);

/**
 * ipc_read_shm_snapshot() - Đọc an toàn bản chụp SHM bằng vòng lặp Seqlock
 *                           có giới hạn vòng lặp (bounded retry).
 * @return: true nếu đọc được bản chụp hợp lệ, false nếu SHM chưa sẵn sàng.
 */
bool    ipc_read_shm_snapshot(ce224_shm_t *out);

/**
 * ipc_request_chart() - Gửi yêu cầu tới Database_manager.py truy vấn SQLite
 *                       và đổ mảng điểm biểu đồ vào SHM (mặc định TODAY).
 */
int32_t ipc_request_chart(ce224_chart_type_t type, const char *date_iso);

/**
 * ipc_request_chart_time() - Truy vấn biểu đồ từ mốc HH:MM:SS hôm nay -> hiện tại.
 */
int32_t ipc_request_chart_time(ce224_chart_type_t type, uint8_t hh, uint8_t mm, uint8_t ss);

/**
 * ipc_request_chart_days() - Truy vấn biểu đồ trong N ngày gần nhất (1..30).
 */
int32_t ipc_request_chart_days(ce224_chart_type_t type, uint8_t days);

/**
 * ipc_send_motor_cmd() - Thông báo trạng thái bơm (MANUAL/AUTO) sang Python
 *                        để ghi log vào watering_log và forward sang TCP Bạn A.
 */
int32_t ipc_send_motor_cmd(uint32_t state, bool is_auto);

/**
 * ipc_send_mode_cmd() - Cập nhật chế độ AUTO (1) / MANUAL (0) sang Python
 *                       và đẩy lệnh sang tiến trình TCP Bạn A -> ESP32.
 */
int32_t ipc_send_mode_cmd(bool is_auto);

/**
 * ipc_poll_events() - Đọc non-blocking tối đa 1 gói tin từ /run/ce224_hmi.sock.
 * @return: true nếu có event hợp lệ.
 */
bool    ipc_poll_events(ipc_event_t *ev);

#ifdef __cplusplus
}
#endif

#endif /* CE224_IPC_H */
