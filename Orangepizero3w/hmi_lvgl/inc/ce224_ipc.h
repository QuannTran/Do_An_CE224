/*
 * ============================================================================
 * TỆP: ce224_ipc.h
 * VAI TRÒ: Hợp đồng giao tiếp liên tiến trình (IPC Contract / Binary ABI v2)
 *          dùng chung toàn hệ thống CE224 v2 trên Orange Pi Zero 3W (ARM64).
 *
 * QUAN HỆ VỚI CÁC TIẾN TRÌNH & TỆP KHÁC:
 *   1. ce224_tcp_server (server_tcp.c — C11):
 *      - Đóng vai trò Tác giả duy nhất (Single Writer) tạo và ghi vùng nhớ
 *        dùng chung /dev/shm/ce224_shm (ce224_shm_t, 128 byte).
 *      - Mở Unix socket điều khiển /run/ce224/ctrl.sock nhận lệnh trực tiếp.
 *      - Ghi file /run/ce224/live_state.json cho Web Flask, gửi datagram đánh
 *        thức HMI tới /run/ce224/hmi.sock, đẩy log sang /run/ce224/db.sock.
 *   2. ce224_hmi (hmi_lvgl — C11 + LVGL):
 *      - Mở /dev/shm/ce224_shm ở chế độ CHỈ ĐỌC (O_RDONLY) và dùng kỹ thuật
 *        Seqlock C11 Acquire để chụp nhanh trạng thái cảm biến không cần mutex.
 *      - Đọc file biểu đồ /run/ce224/chart.bin (ce224_chart_blob_t, 600 byte)
 *        và kiểm tra toàn vẹn bằng hàm ce224_crc32() ngay trong header này.
 *      - Gửi lệnh bật/tắt bơm & chuyển chế độ trực tiếp tới /run/ce224/ctrl.sock.
 *   3. Database_manager.py & Web Flask (Python):
 *      - KHÔNG ghi vào /dev/shm/ce224_shm (tránh xung đột đa tác giả).
 *      - Đóng gói dữ liệu biểu đồ từ SQLite thành đúng 600 byte khớp cấu trúc
 *        ce224_chart_blob_t (Python struct "<6I 2f 32s 120f 48s 2I") + CRC32,
 *        ghi ra file tạm rồi gọi atomic rename() -> /run/ce224/chart.bin.
 *
 * KIẾN TRÚC PHÂN TÁCH 3 MẶT PHẲNG (3-PLANE INDUSTRIAL IPC):
 *   - Mặt phẳng 1 — Telemetry thời gian thực (/dev/shm/ce224_shm, 128 B, 0640):
 *       Single-Writer C11 <stdatomic.h> (Writer: memory_order_release -> STLR;
 *       Reader: memory_order_acquire -> LDAR trên ARM64). Lưu song song cả
 *       CLOCK_REALTIME (hiển thị lịch) lẫn CLOCK_MONOTONIC (chống nhảy giờ NTP
 *       khi giám sát ESP32 mất kết nối quá 15 giây).
 *   - Mặt phẳng 2 — Điều khiển an toàn tức thời (/run/ce224/ctrl.sock):
 *       AF_UNIX SOCK_STREAM xác thực SO_PEERCRED, bỏ qua Python/SQLite để nút
 *       tắt bơm khẩn cấp trên LCD luôn phản hồi < 10 ms kể cả khi DB treo.
 *   - Mặt phẳng 3 — Lịch sử & Biểu đồ (/run/ce224/db.sock + /run/ce224/chart.bin):
 *       Tác vụ nặng truy vấn SQLite tách hẳn sang tiến trình Python độc lập,
 *       trao đổi biểu đồ qua file nhị phân trên RAM tmpfs bằng atomic rename().
 *
 * LƯU Ý ABI / ARM64 / ZERO-ALLOC:
 *   - Kiến trúc đích: ARM64 (Allwinner H618, Little-Endian, cache line 64 B).
 *   - Mọi struct truyền qua SHM/file đều dùng kiểu số nguyên cố định độ rộng
 *     (uint32_t, uint64_t) và chèn trường reserved căn lề tự nhiên 8 byte để
 *     KHÔNG có byte padding ẩn giữa C compiler và Python struct.Struct.
 *   - Kích thước và offset được khóa cứng bằng _Static_assert lúc biên dịch.
 * ============================================================================
 */
#ifndef CE224_IPC_H
#define CE224_IPC_H

/* <stdint.h>: Cung cấp các kiểu số nguyên có độ rộng bit cố định (uint8_t, uint32_t, uint64_t...) */
#include <stdint.h>
/* <stdbool.h>: Cung cấp kiểu logic bool cùng 2 hằng true/false theo chuẩn C99/C11 */
#include <stdbool.h>
/* <stddef.h>: Cung cấp kiểu kích thước size_t và macro offsetof() để kiểm tra vị trí trường struct */
#include <stddef.h>
/* <stdatomic.h>: Cung cấp qualifier _Atomic và memory_order_* cho đồng bộ hóa không khóa chuẩn C11 */
#include <stdatomic.h>

/* Nếu tệp header này được include từ mã nguồn C++, tắt name-mangling để khớp ABI của C */
#ifdef __cplusplus
extern "C" {
#endif

/* --------------------------------------------------------------------------
 * NHÓM 1: ĐƯỜNG DẪN TÀI NGUYÊN RUNTIME (NẰM HOÀN TOÀN TRÊN RAM TMPFS)
 * Mục đích: Đặt toàn bộ socket, SHM và file trạng thái sống trên /run/ce224
 *           và /dev/shm (RAM tmpfs) để đọc/ghi tốc độ micro-giây và TUYỆT ĐỐI
 *           không gây hao mòn chu kỳ ghi (wear-leveling) của thẻ SD / eMMC.
 * -------------------------------------------------------------------------- */
#define CE224_RUNTIME_DIR      "/run/ce224"              /* Thư mục chứa toàn bộ socket & file tạm runtime */
#define CE224_SHM_NAME         "/ce224_shm"              /* Tên đối tượng POSIX shm_open() (tự ánh xạ vào /dev/shm/) */
#define CE224_SHM_PATH         "/dev/shm/ce224_shm"      /* Đường dẫn đầy đủ trên hệ thống tệp Linux để kiểm tra inode/stat */
#define CE224_CTRL_SOCK        "/run/ce224/ctrl.sock"    /* Unix SOCK_STREAM: kênh điều khiển bơm/chế độ tốc độ cao */
#define CE224_DB_SOCK          "/run/ce224/db.sock"      /* Unix SOCK_STREAM: kênh gửi log & yêu cầu truy vấn biểu đồ tới Python */
#define CE224_HMI_SOCK         "/run/ce224/hmi.sock"     /* Unix SOCK_DGRAM: kênh bắn sự kiện đánh thức màn hình HMI tức thì */
#define CE224_CHART_BIN_PATH   "/run/ce224/chart.bin"    /* File nhị phân 600 B chứa điểm biểu đồ (ghi qua atomic rename) */
#define CE224_LIVE_JSON_PATH   "/run/ce224/live_state.json" /* File JSON trạng thái mới nhất cho Web Flask đọc trực tiếp */

/* --------------------------------------------------------------------------
 * NHÓM 2: SỐ MA THUẬT (MAGIC) VÀ PHIÊN BẢN GIAO THỨC ABI
 * Mục đích: Giúp tiến trình đọc kiểm chứng vùng nhớ/file đã được khởi tạo
 *           đúng định dạng và đúng phiên bản v2 chưa (tránh đọc rác bộ nhớ).
 * Lưu ý: Hậu tố 'U' ép hằng sang unsigned int tránh cảnh báo -Wconversion.
 * -------------------------------------------------------------------------- */
#define CE224_SHM_MAGIC        0x43453234U  /* Mã ASCII 4 ký tự "CE24" (0x43='C', 0x45='E', 0x32='2', 0x34='4') */
#define CE224_SHM_VERSION      2U           /* Phiên bản cấu trúc SHM (v2: Single-Writer C11 Atomic 128 byte) */
#define CE224_CHART_MAGIC      0x43485254U  /* Mã ASCII 4 ký tự "CHRT" (0x43='C', 0x48='H', 0x52='R', 0x54='T') */
#define CE224_CHART_VERSION    2U           /* Phiên bản cấu trúc chart.bin (v2: 600 byte kèm IEEE CRC32) */

/* --------------------------------------------------------------------------
 * NHÓM 3: HẰNG SỐ KÍCH THƯỚC BIỂU ĐỒ CỐ ĐỊNH (ZERO-ALLOCATION)
 * Mục đích: Cấp phát tĩnh mảng biểu đồ ngay trong struct để HMI vẽ LVGL mà
 *           không cần gọi malloc/free trên thiết bị nhúng chạy 24/7.
 * -------------------------------------------------------------------------- */
#define CE224_MAX_CHART_POINTS 120U /* Tối đa 120 điểm dữ liệu trên trục hoành biểu đồ */
#define CE224_CHART_X_TICKS    6U   /* Số mốc nhãn thời gian hiển thị dọc trục X */
#define CE224_CHART_TICK_LEN   8U   /* Độ dài mỗi nhãn trục X (VD: "14:30\0" hoặc "22/12\0", tối đa 7 ký tự + '\0') */

/* --------------------------------------------------------------------------
 * NHÓM 4: NGƯỠNG GIÁM SÁT MẤT KẾT NỐI ESP32 (STALE TIMEOUT)
 * Mục đích: Nếu quá 15.000 ms (15 giây) không nhận thêm gói hợp lệ nào từ
 *           ESP32 (đo bằng đồng hồ đơn điệu CLOCK_MONOTONIC nên miễn nhiễm
 *           khi NTP chỉnh lùi/tiến đồng hồ hệ thống), server sẽ đánh dấu lỗi.
 * Lưu ý: Hậu tố 'ULL' (unsigned long long = 64-bit) khớp kiểu uint64_t ms.
 * -------------------------------------------------------------------------- */
#define CE224_ESP_STALE_MS     15000ULL

/* --------------------------------------------------------------------------
 * NHÓM 5: MẶT NẠ BIT (BITMASK) CỜ CHẨN ĐOÁN TRONG ce224_shm_payload_t.sensor_flags
 * Mục đích: Nén 4 trạng thái nhị phân độc lập vào cùng 1 biến uint32_t bằng
 *           phép dịch trái bit (1U << vị_trí).
 * Cách dùng:
 *   - Bật cờ:      flags |= CE224_FLAG_ESP_CONNECTED;
 *   - Tắt cờ:      flags &= ~CE224_FLAG_ESP_CONNECTED;
 *   - Kiểm tra cờ: (flags & CE224_FLAG_ESP_CONNECTED) != 0U
 * -------------------------------------------------------------------------- */
#define CE224_FLAG_SENSOR_VALID   (1U << 0) /* Bit 0 (0x01): Dữ liệu cảm biến vừa vượt qua bài kiểm định vật lý */
#define CE224_FLAG_SENSOR_FAULT   (1U << 1) /* Bit 1 (0x02): Cảm biến lỗi (NaN/vượt biên/tuột dây) hoặc ESP32 mất kết nối */
#define CE224_FLAG_ESP_CONNECTED  (1U << 2) /* Bit 2 (0x04): ESP32 đang trực tuyến và vừa gửi telemetry trong <= 15 giây */
#define CE224_FLAG_CLOCK_VALID    (1U << 3) /* Bit 3 (0x08): Đồng hồ hệ thống Orange Pi đã đồng bộ NTP (năm >= 2026) */

/* --------------------------------------------------------------------------
 * ENUM: ce224_fault_code_t
 * Mục đích: Mã lỗi cảm biến/kết nối chi tiết lưu trong trường fault_code của
 *           SHM, giúp HMI và Web hiển thị đúng nguyên nhân thay vì chỉ báo "Lỗi".
 * Lưu ý ABI: Khi lưu vào struct SHM, giá trị enum được ép sang uint32_t để
 *            cố định kích thước 4 byte trên mọi trình biên dịch.
 * -------------------------------------------------------------------------- */
typedef enum {
    CE224_FAULT_NONE       = 0,  /* Không có lỗi: toàn bộ giá trị cảm biến đều hợp lệ về mặt vật lý */
    CE224_FAULT_NAN_INF    = 1,  /* Cảm biến trả về NaN (Not a Number) hoặc Inf (vô cực) theo chuẩn IEEE-754 */
    CE224_FAULT_TEMP_RANGE = 2,  /* Nhiệt độ DHT22 nằm ngoài dải hoạt động hợp lý [-10.0 .. 80.0] °C */
    CE224_FAULT_HUM_RANGE  = 3,  /* Độ ẩm không khí DHT22 nằm ngoài dải vật lý [0.0 .. 100.0] % */
    CE224_FAULT_SOIL_RANGE = 4,  /* Độ ẩm đất nằm ngoài dải phần trăm hợp lệ [0.0 .. 100.0] % */
    CE224_FAULT_SOIL_OPEN  = 5,  /* Nghi tuột dây / hở mạch (<= 0.1%) hoặc chập nguồn (>= 99.9%) cảm biến đất */
    CE224_FAULT_ESP_OFFLINE= 6   /* Quá 15 giây (CLOCK_MONOTONIC) không nhận được telemetry từ ESP32 */
} ce224_fault_code_t;

/* --------------------------------------------------------------------------
 * ENUM: ce224_face_state_t
 * Mục đích: Phân loại trạng thái biểu cảm nhân vật cây hiển thị trên màn hình
 *           LCD LVGL và giao diện Web (tính từ nhiệt độ, độ ẩm đất và lỗi).
 * -------------------------------------------------------------------------- */
typedef enum {
    FACE_SAD    = 0,  /* Cây khát nước: độ ẩm đất < 30% */
    FACE_NORMAL = 1,  /* Cây bình thường: độ ẩm đất trong [30% .. 60%] và nhiệt độ <= 35°C */
    FACE_HAPPY  = 2,  /* Cây khỏe mạnh / đủ ẩm: độ ẩm đất > 60% và nhiệt độ <= 35°C */
    FACE_HOT    = 3,  /* Cây bị nóng: nhiệt độ > 35°C (độ ưu tiên cao hơn độ ẩm đất) */
    FACE_FAULT  = 4   /* Biểu cảm cảnh báo đỏ: cảm biến hỏng hoặc mất kết nối ESP32 */
} ce224_face_state_t;

/* --------------------------------------------------------------------------
 * ENUM: ce224_chart_type_t
 * Mục đích: Chọn loại đại lượng cảm biến cần truy vấn lịch sử từ SQLite để
 *           vẽ lên biểu đồ màn hình HMI.
 * -------------------------------------------------------------------------- */
typedef enum {
    CHART_TEMP     = 0,  /* Biểu đồ đường Nhiệt độ môi trường (°C) */
    CHART_AIR_HUM  = 1,  /* Biểu đồ đường Độ ẩm Không khí (% RH) */
    CHART_SOIL_HUM = 2   /* Biểu đồ đường Độ ẩm Đất (%) */
} ce224_chart_type_t;

/* --------------------------------------------------------------------------
 * ENUM: ce224_chart_status_t
 * Mục đích: Trạng thái vòng đời của dữ liệu biểu đồ trong ce224_chart_blob_t
 *           để UI HMI biết khi nào hiển thị spinner tải, khi nào vẽ hoặc báo lỗi.
 * -------------------------------------------------------------------------- */
typedef enum {
    CHART_STATUS_IDLE    = 0, /* Chưa có yêu cầu biểu đồ nào đang chạy */
    CHART_STATUS_LOADING = 1, /* Database_manager.py đang truy vấn SQLite */
    CHART_STATUS_READY   = 2, /* Dữ liệu biểu đồ đã sẵn sàng, hợp lệ để vẽ */
    CHART_STATUS_ERROR   = 3  /* Truy vấn thất bại hoặc không có dữ liệu cho khoảng thời gian yêu cầu */
} ce224_chart_status_t;

/* --------------------------------------------------------------------------
 * STRUCT: ce224_shm_payload_t (Kích thước CỐ ĐỊNH = 120 byte)
 * Mục đích: Chứa toàn bộ phần dữ liệu cảm biến, trạng thái bơm, thời gian và
 *           chuỗi chẩn đoán (không chứa qualifier _Atomic).
 *
 * TẠI SAO PHẢI TÁCH RIÊNG KHỎI TRƯỜNG seq (_Atomic)?
 *   - Theo chuẩn ISO C11, việc gọi memcpy() lên một struct có chứa thành viên
 *     _Atomic là hành vi không xác định (Undefined Behavior - UB).
 *   - Nhờ tách riêng payload thuần (non-atomic), cả Writer (server_tcp.c) và
 *     Reader (ce224_hmi) đều có thể memcpy() trọn 120 byte an toàn 100% giữa
 *     2 hàng rào bộ nhớ (memory barrier) của Seqlock.
 *
 * BỐ CỤC BỘ NHỚ (OFFSET TÍNH TRONG ce224_shm_t, BẮT ĐẦU TỪ BYTE THỨ 8):
 *   - Mọi trường 4 byte (uint32_t, float) nằm ở offset chia hết cho 4.
 *   - Mọi trường 8 byte (uint64_t) nằm ở offset chia hết cho 8 (48 và 56).
 *   - Kết quả: 0 byte padding ẩn, tương thích tuyệt đối với mọi trình biên dịch
 *     ARM64/x86_64 và Python struct.Struct.
 * -------------------------------------------------------------------------- */
typedef struct {
    uint32_t magic;              /* Offset   8..11  (4 B): Luôn bằng CE224_SHM_MAGIC (0x43453234U = "CE24") */
    uint32_t version;            /* Offset  12..15  (4 B): Phiên bản ABI (CE224_SHM_VERSION = 2U) */
    uint32_t sensor_flags;       /* Offset  16..19  (4 B): Tổ hợp bitmask các cờ CE224_FLAG_* */
    uint32_t fault_code;         /* Offset  20..23  (4 B): Mã lỗi chi tiết (ép kiểu từ ce224_fault_code_t) */

    float    temperature;        /* Offset  24..27  (4 B): Nhiệt độ không khí mới nhất từ DHT22 (°C) */
    float    air_humidity;       /* Offset  28..31  (4 B): Độ ẩm không khí mới nhất từ DHT22 (% RH) */
    float    soil_humidity;      /* Offset  32..35  (4 B): Độ ẩm đất mới nhất từ cảm biến đất (%) */
    uint32_t face_state;         /* Offset  36..39  (4 B): Biểu cảm cây (ép kiểu từ ce224_face_state_t) */
    uint32_t motor_state;        /* Offset  40..43  (4 B): Trạng thái máy bơm: 0 = TẮT (OFF), 1 = BẬT (ON) */
    uint32_t auto_mode;          /* Offset  44..47  (4 B): Chế độ vận hành: 0 = MANUAL (thủ công), 1 = AUTO (ESP32 tự tưới) */

    uint64_t sensor_epoch_ms;    /* Offset  48..55  (8 B): Dấu thời gian lịch CLOCK_REALTIME tính bằng mili-giây từ 1970 */
    uint64_t sensor_mono_ms;     /* Offset  56..63  (8 B): Dấu thời gian đơn điệu CLOCK_MONOTONIC (ms) chống nhảy giờ NTP */
    uint32_t esp_rx_count;       /* Offset  64..67  (4 B): Tổng số gói telemetry hợp lệ đã nhận từ ESP32 từ lúc khởi động */
    uint32_t reserved1;          /* Offset  68..71  (4 B): Trường đệm tường minh giúp giữ căn lề 8 byte đến offset 72 */

    char     timestamp_str[24];  /* Offset  72..95  (24 B): Chuỗi ngày giờ ISO-8601 kết thúc '\0', VD: "2026-12-22T18:30:00" */
    char     status_text[32];    /* Offset  96..127 (32 B): Thông điệp trạng thái hoặc mô tả lỗi ngắn hiển thị lên LCD */
} ce224_shm_payload_t;

/* --------------------------------------------------------------------------
 * STRUCT: ce224_shm_t (Kích thước CỐ ĐỊNH = 128 byte = đúng 2 cache line ARM64)
 * Mục đích: Bố cục vật lý của vùng nhớ POSIX Shared Memory /dev/shm/ce224_shm
 *           được ánh xạ bằng mmap(MAP_SHARED) giữa ce224_tcp_server và ce224_hmi.
 *
 * CƠ CHẾ SEQLOCK ĐƠN-TÁC-GIẢ (SINGLE-WRITER C11 ATOMIC SEQLOCK):
 *   - Writer (server_tcp.c):
 *       1) Tăng seq thành số LẺ -> báo hiệu "đang ghi dở".
 *       2) Đặt hàng rào memory_order_release -> memcpy() 120 byte vào payload.
 *       3) Tăng seq thành số CHẴN với memory_order_release (lệnh STLR ARM64).
 *   - Reader (ce224_hmi):
 *       1) Đọc s1 = seq (memory_order_acquire / LDAR); nếu s1 lẻ -> lặp lại.
 *       2) memcpy() 120 byte payload ra bản chụp cục bộ.
 *       3) Đặt fence Acquire, đọc lại s2 = seq; nếu s1 == s2 -> dữ liệu nhất quán!
 *
 * TƯƠNG THÍCH PYTHON: Khớp chính xác struct.Struct("<6I 3f 3I 2Q 2I 24s 32s")
 *   ('<' = Little-Endian, 6I = seq,reserved0,magic,version,flags,fault...).
 * -------------------------------------------------------------------------- */
typedef struct {
    _Atomic uint32_t    seq;       /* Offset   0..3   (4 B): Bộ đếm Seqlock nguyên tử (Chẵn = ổn định, Lẻ = đang ghi) */
    uint32_t            reserved0; /* Offset   4..7   (4 B): Đệm tường minh để trường payload bắt đầu đúng bội số 8 */
    ce224_shm_payload_t payload;   /* Offset   8..127 (120 B): Toàn bộ dữ liệu telemetry & điều khiển không-atomic */
} ce224_shm_t;

/* --------------------------------------------------------------------------
 * STRUCT: ce224_shm_snapshot_t (Kích thước CỐ ĐỊNH = 128 byte)
 * Mục đích: Bản chụp an toàn nằm trong RAM cục bộ (stack/static) của tiến trình
 *           đọc (ce224_hmi). Khác với ce224_shm_t ở chỗ trường seq là uint32_t
 *           thường (bỏ _Atomic) nên mã giao diện có thể đọc/so sánh bình thường.
 * -------------------------------------------------------------------------- */
typedef struct {
    uint32_t            seq;       /* Offset   0..3   (4 B): Số phiên bản Seqlock chẵn tại thời điểm chụp thành công */
    uint32_t            reserved0; /* Offset   4..7   (4 B): Giữ layout giống hệt ce224_shm_t (128 byte) */
    ce224_shm_payload_t payload;   /* Offset   8..127 (120 B): Bản sao nhất quán của dữ liệu cảm biến */
} ce224_shm_snapshot_t;

/* --------------------------------------------------------------------------
 * STRUCT: ce224_chart_blob_t (Kích thước CỐ ĐỊNH = 600 byte)
 * Mục đích: Gói dữ liệu nhị phân chứa toàn bộ một biểu đồ lịch sử do tiến trình
 *           Python Database_manager.py xuất ra /run/ce224/chart.bin.tmp rồi
 *           hoán đổi nguyên tử bằng rename() thành /run/ce224/chart.bin.
 *
 * BẢO TOÀN DỮ LIỆU:
 *   - Nhờ atomic rename(), HMI chỉ thấy hoặc file cũ hoàn chỉnh hoặc file mới
 *     hoàn chỉnh, KHÔNG bao giờ đọc phải file ghi dở nửa chừng.
 *   - Trường crc32 ở offset 592 chứa mã kiểm tra IEEE 802.3 CRC32 của toàn bộ
 *     592 byte đầu (offset 0..591), khớp 100% với hàm zlib.crc32() của Python.
 *
 * TƯƠNG THÍCH PYTHON: Khớp chính xác struct.Struct("<6I 2f 32s 120f 48s 2I").
 * -------------------------------------------------------------------------- */
typedef struct {
    uint32_t magic;                                           /* Offset   0..3   (4 B): CE224_CHART_MAGIC ("CHRT") */
    uint32_t version;                                         /* Offset   4..7   (4 B): CE224_CHART_VERSION (2U) */
    uint32_t chart_seq;                                       /* Offset   8..11  (4 B): Số thứ tự tăng dần mỗi khi tạo biểu đồ mới */
    uint32_t chart_type;                                      /* Offset  12..15  (4 B): Loại biểu đồ (ce224_chart_type_t: Temp/Air/Soil) */
    uint32_t chart_status;                                    /* Offset  16..19  (4 B): Trạng thái tải (ce224_chart_status_t) */
    uint32_t chart_count;                                     /* Offset  20..23  (4 B): Số điểm hợp lệ trong chart_values (0 .. 120) */
    float    chart_min;                                       /* Offset  24..27  (4 B): Giá trị nhỏ nhất (để tự căn tỉ lệ trục Y) */
    float    chart_max;                                       /* Offset  28..31  (4 B): Giá trị lớn nhất (để tự căn tỉ lệ trục Y) */
    char     chart_date[32];                                  /* Offset  32..63  (32 B): Chuỗi mô tả ngày/khoảng thời gian của biểu đồ */
    float    chart_values[CE224_MAX_CHART_POINTS];            /* Offset  64..543 (480 B): Mảng tối đa 120 giá trị thực (120 * 4 B = 480 B) */
    char     chart_x_ticks[CE224_CHART_X_TICKS][CE224_CHART_TICK_LEN]; /* Offset 544..591 (48 B): 6 nhãn trục X, mỗi nhãn 8 byte (6 * 8 = 48 B) */
    uint32_t crc32;                                           /* Offset 592..595 (4 B): Mã IEEE 802.3 CRC32 tính trên 592 byte đầu (0..591) */
    uint32_t reserved;                                        /* Offset 596..599 (4 B): Dự phòng (luôn ghi 0) để tổng tròn 600 byte */
} ce224_chart_blob_t;

/* --------------------------------------------------------------------------
 * KIỂM CHỨNG ABI TẠI THỜI ĐIỂM BIÊN DỊCH (_Static_assert chuẩn ISO C11)
 * Mục đích: Nếu bất kỳ ai vô tình thêm/bớt/đổi kiểu trường trong struct làm
 *           sai lệch kích thước hoặc offset so với bên Python, trình biên dịch
 *           sẽ LẬP TỨC BÁO LỖI và từ chối biên dịch thay vì để lỗi hỏng dữ liệu
 *           xảy ra âm thầm trên mạch thực tế.
 * -------------------------------------------------------------------------- */
#if defined(__STDC_VERSION__) && (__STDC_VERSION__ >= 201112L)
_Static_assert(sizeof(ce224_shm_payload_t) == 120U, "ce224_shm_payload_t must be 120 bytes");
_Static_assert(sizeof(ce224_shm_t) == 128U, "ce224_shm_t ABI must be exactly 128 bytes");
_Static_assert(sizeof(ce224_shm_snapshot_t) == 128U, "ce224_shm_snapshot_t ABI must be 128 bytes");
_Static_assert(sizeof(ce224_chart_blob_t) == 600U, "ce224_chart_blob_t ABI must be exactly 600 bytes");
_Static_assert(offsetof(ce224_shm_t, payload) == 8U, "ce224_shm_t payload offset must be 8");
_Static_assert(offsetof(ce224_chart_blob_t, crc32) == 592U, "ce224_chart_blob_t crc32 offset must be 592");
#endif

/* --------------------------------------------------------------------------
 * HÀM: ce224_crc32
 * Mục đích: Tính mã kiểm tra toàn vẹn IEEE 802.3 CRC-32 (cùng chuẩn với
 *           Ethernet, ZIP và hàm zlib.crc32() của Python).
 * Tham số:
 *   - data: Con trỏ tới vùng đệm byte đầu vào (không bị thay đổi).
 *   - len : Số lượng byte cần tính CRC32.
 * Trả về:
 *   - Giá trị CRC32 không dấu 32-bit; trả về 0U nếu data == NULL.
 * Lưu ý nhúng / Zero-Alloc / ARM64:
 *   - Khai báo static inline để mỗi đơn vị biên dịch có thể nhúng trực tiếp
 *     mà không cần link thêm thư viện ngoài (zlib).
 *   - Không dùng bảng tra 1024 byte (zero RAM/flash overhead), tính theo từng
 *     bit kết hợp kỹ thuật không rẽ nhánh (branchless mask) chống đoán sai
 *     nhánh (branch misprediction) trên pipeline CPU ARM64.
 * -------------------------------------------------------------------------- */
static inline uint32_t ce224_crc32(const uint8_t *data, size_t len)
{
    /* Giá trị khởi tạo chuẩn IEEE 802.3 CRC-32: toàn bộ 32 bit đều bằng 1 */
    uint32_t crc = 0xFFFFFFFFU;
    size_t   i;
    uint32_t b;

    /* Bảo vệ con trỏ NULL: tránh lỗi Segmentation Fault nếu bên gọi truyền sai */
    if (!data) {
        return 0U;
    }
    /* Duyệt tuần tự từng byte trong vùng dữ liệu đầu vào */
    for (i = 0U; i < len; i++) {
        /* Trộn byte hiện tại vào 8 bit thấp của thanh ghi CRC bằng phép XOR */
        crc ^= (uint32_t)data[i];
        /* Xử lý đủ 8 bit của byte vừa trộn (từ bit thấp nhất LSB ra ngoài) */
        for (b = 0U; b < 8U; b++) {
            /*
             * Kỹ thuật tạo mặt nạ không cần câu lệnh if (branchless):
             *   - Nếu bit thấp nhất (crc & 1U) == 1 -> -(int32_t)1 = -1 -> ép uint32_t thành 0xFFFFFFFFU.
             *   - Nếu bit thấp nhất (crc & 1U) == 0 -> -(int32_t)0 =  0 -> ép uint32_t thành 0x00000000U.
             */
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1U));
            /* Dịch phải 1 bit; nếu bit vừa rơi ra là 1 thì XOR với đa thức phản chiếu 0xEDB88320U */
            crc = (crc >> 1U) ^ (0xEDB88320U & mask);
        }
    }
    /* Đảo toàn bộ 32 bit ở bước kết thúc (XOR với 0xFFFFFFFFU) theo chuẩn IEEE 802.3 */
    return ~crc;
}

/* --------------------------------------------------------------------------
 * ENUM: ipc_event_type_t
 * Mục đích: Phân loại các sự kiện bất đồng bộ nhận được từ socket datagram
 *           /run/ce224/hmi.sock để vòng lặp UI LVGL cập nhật kịp thời.
 * -------------------------------------------------------------------------- */
typedef enum {
    IPC_EV_NONE        = 0, /* Không có sự kiện nào đang chờ */
    IPC_EV_SENSOR_UPD  = 1, /* server_tcp vừa ghi dữ liệu cảm biến/bơm mới vào SHM */
    IPC_EV_CHART_READY = 2, /* Database_manager.py đã ghi xong /run/ce224/chart.bin */
    IPC_EV_CHART_ERR   = 3, /* Truy vấn biểu đồ gặp lỗi (DB lỗi hoặc rỗng) */
    IPC_EV_BTN_INJECT  = 4, /* Sự kiện giả lập nhấn nút từ xa (phục vụ test tự động) */
    IPC_EV_PING        = 5  /* Gói kiểm tra sức sống tiến trình HMI */
} ipc_event_type_t;

/* --------------------------------------------------------------------------
 * STRUCT: ipc_event_t
 * Mục đích: Cấu trúc truyền sự kiện nội bộ trong tiến trình ce224_hmi sau khi
 *           giải mã gói tin văn bản nhận từ /run/ce224/hmi.sock.
 * -------------------------------------------------------------------------- */
typedef struct {
    ipc_event_type_t type;     /* Loại sự kiện (xem enum ipc_event_type_t) */
    uint32_t         arg0;     /* Tham số phụ dạng số nguyên (VD: mã nút hoặc mã lỗi) */
    char             text[64]; /* Chuỗi nội dung đi kèm (VD: thông báo lỗi biểu đồ, kết thúc '\0') */
} ipc_event_t;

/* --------------------------------------------------------------------------
 * NHÓM 6: GIAO DIỆN API IPC PHÍA TIẾN TRÌNH HMI (CÀI ĐẶT TRONG hmi_lvgl)
 * -------------------------------------------------------------------------- */

/*
 * HÀM: ipc_init
 * Mục đích: Khởi tạo kênh IPC phía HMI (mở /dev/shm/ce224_shm ở chế độ O_RDONLY
 *           + mmap, tạo socket datagram /run/ce224/hmi.sock ở chế độ non-blocking).
 * Tham số: Không có.
 * Trả về: 0 nếu thành công, giá trị âm (< 0) nếu thất bại.
 */
int32_t ipc_init(void);

/*
 * HÀM: ipc_deinit
 * Mục đích: Giải phóng tài nguyên IPC khi thoát ứng dụng HMI (munmap SHM,
 *           đóng file descriptor và gỡ file socket hmi.sock).
 * Tham số: Không có.
 * Trả về: Không có.
 */
void    ipc_deinit(void);

/*
 * HÀM: ipc_read_shm_snapshot
 * Mục đích: Đọc bản chụp nhất quán 128 B từ /dev/shm/ce224_shm bằng Seqlock
 *           C11 memory_order_acquire (LDAR trên ARM64). Tự động kiểm tra inode
 *           để phát hiện nếu ce224_tcp_server vừa khởi động lại và gắn lại mmap.
 * Tham số:
 *   - out: Con trỏ tới struct đích nhận bản chụp dữ liệu.
 * Trả về: true nếu chụp được dữ liệu hợp lệ (đúng magic/version & không rách),
 *         false nếu chưa có SHM hoặc quá số lần thử lại Seqlock.
 */
bool    ipc_read_shm_snapshot(ce224_shm_snapshot_t *out);

/*
 * HÀM: ipc_read_chart_blob
 * Mục đích: Mở và đọc trọn vẹn 600 byte từ /run/ce224/chart.bin, sau đó kiểm
 *           chứng magic ("CHRT"), version (2) và đối chiếu ce224_crc32().
 * Tham số:
 *   - out: Con trỏ tới struct đích nhận toàn bộ dữ liệu biểu đồ.
 * Trả về: true nếu file tồn tại và vượt qua kiểm tra magic + CRC32, ngược lại false.
 */
bool    ipc_read_chart_blob(ce224_chart_blob_t *out);

/*
 * NHÓM HÀM: ipc_request_chart / ipc_request_chart_time / ipc_request_chart_days
 * Mục đích: Gửi yêu cầu truy vấn biểu đồ lịch sử qua Unix SOCK_STREAM tới
 *           Database_manager.py (/run/ce224/db.sock) theo ngày ISO, mốc giờ
 *           (hh:mm:ss) hoặc số ngày gần nhất.
 * Tham số:
 *   - type    : Loại cảm biến cần vẽ (CHART_TEMP / CHART_AIR_HUM / CHART_SOIL_HUM).
 *   - date_iso: Chuỗi ngày định dạng "YYYY-MM-DD" (cho ipc_request_chart).
 *   - hh,mm,ss: Giờ, phút, giây cần truy vấn (cho ipc_request_chart_time).
 *   - days    : Số ngày cần tổng hợp (cho ipc_request_chart_days).
 * Trả về: 0 nếu gửi yêu cầu thành công, giá trị âm nếu kết nối DB lỗi/timeout.
 */
int32_t ipc_request_chart(ce224_chart_type_t type, const char *date_iso);
int32_t ipc_request_chart_time(ce224_chart_type_t type, uint8_t hh, uint8_t mm, uint8_t ss);
int32_t ipc_request_chart_days(ce224_chart_type_t type, uint8_t days);

/*
 * NHÓM HÀM: ipc_send_motor_cmd / ipc_send_mode_cmd
 * Mục đích: Gửi lệnh điều khiển an toàn (bật/tắt bơm hoặc chuyển chế độ AUTO/MANUAL)
 *           TRỰC TIẾP tới ce224_tcp_server qua /run/ce224/ctrl.sock và chờ
 *           ACK/NACK trong < 50 ms — hoàn toàn KHÔNG đi qua Python/SQLite.
 * Tham số:
 *   - state  : Trạng thái bơm mong muốn (0 = TẮT, 1 = BẬT).
 *   - is_auto: true = chế độ AUTO (ESP32 tự tưới), false = chế độ MANUAL.
 * Trả về: 0 nếu nhận được ACK "ok" từ server_tcp, giá trị âm nếu lỗi/NACK.
 */
int32_t ipc_send_motor_cmd(uint32_t state, bool is_auto);
int32_t ipc_send_mode_cmd(bool is_auto);

/*
 * HÀM: ipc_poll_events
 * Mục đích: Kiểm tra và đọc 1 gói thông báo (non-blocking) từ /run/ce224/hmi.sock
 *           để không bao giờ làm đứng vòng lặp vẽ 60 FPS của LVGL.
 * Tham số:
 *   - ev: Con trỏ tới struct nhận sự kiện đã phân tích.
 * Trả về: true nếu lấy được 1 sự kiện mới, false nếu hàng đợi đang rỗng.
 */
bool    ipc_poll_events(ipc_event_t *ev);

#ifdef __cplusplus
}
#endif

#endif /* CE224_IPC_H */
