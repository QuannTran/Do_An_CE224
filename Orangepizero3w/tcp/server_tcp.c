/*
 * ============================================================================
 * TỆP: server_tcp.c
 * VAI TRÒ: Tiến trình Cổng mạng biên Công nghiệp (CE224 v2 Edge TCP/UDP Gateway)
 *          chạy thường trú (systemd daemon) trên Orange Pi Zero 3W (ARM64 Linux).
 *          Đây là "trái tim điều phối thời gian thực" kết nối giữa phần cứng
 *          ESP32 ngoài hiện trường với màn hình cảm ứng LCD HMI, Web Flask và
 *          cơ sở dữ liệu lịch sử SQLite.
 *
 * INPUT / OUTPUT & QUAN HỆ VỚI CÁC TIẾN TRÌNH KHÁC:
 *   - Input từ mạng LAN (ESP32):
 *       + UDP cổng 5000: Gói quảng bá tìm máy chủ "HELLO_RX" -> trả "HELLO_ACK".
 *       + TCP cổng 5007 (chính) & 8080 (tương thích cũ): Khung JSON telemetry
 *         cảm biến (temperature, air_humidity, soil_humidity, pump, hmac...).
 *   - Input từ nội bộ Orange Pi (Mặt phẳng Điều khiển An toàn):
 *       + Unix SOCK_STREAM /run/ce224/ctrl.sock: Nhận trực tiếp lệnh SET_MODE,
 *         SET_MOTOR, GET_STATE, PING từ ce224_hmi và Web Flask (xác thực nhân
 *         Linux bằng SO_PEERCRED, không đi vòng qua Python).
 *   - Output phân phối đồng bộ/bất đồng bộ:
 *       + /dev/shm/ce224_shm (128 B): Single-Writer C11 Atomic Seqlock cho HMI.
 *       + /run/ce224/live_state.json: Ghi trên RAM tmpfs bằng atomic rename()
 *         cho Web Flask đọc mỗi 2 giây mà không hao mòn thẻ nhớ Flash.
 *       + /run/ce224/hmi.sock (SOCK_DGRAM): Đánh thức tiến trình HMI ngay lập tức.
 *       + /run/ce224/db.sock (SOCK_STREAM, timeout 25 ms): Đẩy sự kiện bất đồng bộ
 *         sang Database_manager.py để lưu SQLite lịch sử.
 *       + Phản hồi TCP JSON về ESP32 kèm tham số an toàn Fail-Safe (max_pump_sec,
 *         heartbeat_timeout_sec) và đẩy lệnh tức thời khi người dùng bấm nút.
 *
 * KIẾN TRÚC EMBEDDED LINUX PRODUCTION (ISO C11, ZERO-ALLOC, SINGLE-THREAD poll()):
 *   1. Đơn luồng sự kiện poll() + Zero Dynamic Allocation: Không dùng malloc/free
 *      trong toàn bộ vòng đời chạy 24/7; toàn bộ mảng client/bộ đệm cấp phát tĩnh.
 *   2. Single-Writer C11 Atomic SHM: Chỉ duy nhất tiến trình này ghi vào SHM
 *      bằng <stdatomic.h> (phát lệnh STLR / DMB ISH trên ARM64), triệt tiêu 100%
 *      lỗi tranh chấp đa tác giả (Multi-Writer Race Condition).
 *   3. Ủy quyền chế độ AUTO cho ESP32: Orange Pi không chạy vòng ngưỡng bơm ở
 *      chế độ AUTO mà đồng bộ lệnh xuống ESP32 tự xử lý cục bộ, đồng thời vẫn
 *      chạy chẩn đoán cảm biến (sensor_diag.c) và phát hiện mất kết nối > 15s.
 *   4. Bảo vệ an ninh & độ bền: Parse JSON bằng jsmn (zero-alloc), xác thực
 *      HMAC-SHA256 (ce224_hmac.c, chế độ compat/strict), TCP Keepalive và
 *      Idle Timeout chống tấn công Slowloris chiếm dụng slot socket.
 * ============================================================================
 */

/* Các tệp tiêu đề nội bộ dự án CE224 v2 */
#include "ce224_ipc.h"    /* Hợp đồng ABI 128 B SHM, đường dẫn socket, enum lỗi/mặt */
#include "sensor_diag.h"  /* Bộ kiểm định tính hợp lệ vật lý cảm biến (Plausibility Check) */
#include "ce224_hmac.h"   /* SHA-256, HMAC-SHA256 và so sánh thời gian hằng (constant-time) */
#include "jsmn.h"         /* Bộ tách token JSON zero-allocation */

/* Các tệp tiêu đề chuẩn POSIX / Linux Networking / System */
#include <arpa/inet.h>    /* htonl(), htons(), ntohs(), inet_ntop(), INET_ADDRSTRLEN */
#include <errno.h>        /* Biến mã lỗi hệ thống errno (EINTR, EAGAIN, EWOULDBLOCK...) */
#include <fcntl.h>        /* open(), fcntl(), O_CREAT, O_NONBLOCK, O_CLOEXEC */
#include <math.h>         /* Hỗ trợ số thực dấu phẩy động */
#include <netinet/in.h>   /* struct sockaddr_in, INADDR_ANY, IPPROTO_TCP */
#include <netinet/tcp.h>  /* TCP_KEEPIDLE, TCP_KEEPINTVL, TCP_KEEPCNT */
#include <poll.h>         /* Hệ thống giám sát I/O đa kênh poll(), struct pollfd, POLLIN */
#include <signal.h>       /* signal(), sig_atomic_t, SIGINT, SIGTERM, SIGPIPE */
#include <stdbool.h>      /* Kiểu bool, true, false */
#include <stddef.h>       /* size_t, offsetof() */
#include <stdint.h>       /* Kiểu số nguyên cố định độ rộng int32_t, uint64_t... */
#include <stdio.h>        /* printf(), fprintf(), snprintf(), fopen(), perror() */
#include <stdlib.h>       /* getenv(), strtof(), strtoll() */
#include <string.h>       /* memset(), memcpy(), memmove(), strcmp(), strlen() */
#include <sys/mman.h>     /* shm_open(), mmap(), munmap(), PROT_READ/WRITE, MAP_SHARED */
#include <sys/socket.h>   /* socket(), bind(), listen(), accept4(), setsockopt(), SO_PEERCRED */
#include <sys/stat.h>     /* stat(), mkdir(), chmod(), fchmod(), umask() */
#include <sys/un.h>       /* struct sockaddr_un cho Unix Domain Socket (AF_UNIX) */
#include <time.h>         /* clock_gettime(), CLOCK_MONOTONIC, CLOCK_REALTIME, localtime_r() */
#include <unistd.h>       /* close(), read(), write(), unlink(), ftruncate(), geteuid() */

/* --------------------------------------------------------------------------
 * NHÓM HẰNG SỐ CỔNG MẠNG (LAN UDP/TCP)
 * Mục đích: Xác định các cổng lắng nghe cố định cho giao tiếp với ESP32.
 * -------------------------------------------------------------------------- */
#define UDP_DISCOVERY_PORT       5000U /* Cổng UDP lắng nghe gói broadcast "HELLO_RX" từ ESP32 */
#define TCP_ESP32_PORT           5007U /* Cổng TCP chính nhận telemetry JSON & đẩy lệnh điều khiển */
#define TCP_LEGACY_PORT          8080U /* Cổng TCP phụ giữ tương thích ngược với firmware ESP32 cũ */

/* --------------------------------------------------------------------------
 * NHÓM HẰNG SỐ DUNG LƯỢNG BỘ ĐỆM, GIỚI HẠN KẾT NỐI & THỜI GIAN AN TOÀN
 * Mục đích: Khóa cứng toàn bộ giới hạn tài nguyên lúc biên dịch (Zero-Alloc)
 *           và thiết lập các chốt bảo vệ chống treo, chống Slowloris, Fail-Safe.
 * -------------------------------------------------------------------------- */
#define MAX_ESP_CLIENTS          8U    /* Tối đa 8 kết nối TCP ESP32 đồng thời trong mảng tĩnh */
#define MAX_CTRL_CLIENTS         8U    /* Tối đa 8 kết nối Unix ctrl.sock (HMI + Flask) đồng thời */
#define RX_BUF_CAP               2048U /* Bộ đệm nhận tĩnh 2 KB cho mỗi client (đủ lớn cho vài khung JSON) */
#define JSON_MAX_TOKENS          64U   /* Mảng tối đa 64 token jsmn trên stack khi giải mã 1 khung JSON */
#define POLL_FDS_CAP             (4U + MAX_ESP_CLIENTS + MAX_CTRL_CLIENTS) /* 4 socket lắng nghe + 8 ESP + 8 CTRL = 20 fd */
#define WATCHDOG_PERIOD_MS       10000ULL /* Chu kỳ gửi nhịp tim WATCHDOG=1 cho systemd (10 giây) */
#define ESP_IDLE_TIMEOUT_MS      30000ULL /* Ngắt socket ESP32 nếu im lặng quá 30 giây (chống Slowloris/zombie) */
#define CTRL_IDLE_TIMEOUT_MS     5000ULL  /* Ngắt socket ctrl.sock nếu client giữ kết nối rỗng quá 5 giây */
#define MAX_FRAMES_PER_TICK      8U    /* Tối đa 8 khung JSON mỗi lượt đọc (chống 1 client chiếm trọn CPU) */
#define FAILSAFE_MAX_PUMP_SEC    60U   /* Tham số Fail-Safe gửi ESP32: bơm chạy tối đa 60s liên tục sẽ tự cắt */
#define FAILSAFE_HB_TIMEOUT_SEC  15U   /* Tham số Fail-Safe gửi ESP32: mất nhịp tim server 15s sẽ về chế độ an toàn */
#define DEFAULT_TELEMETRY_INT_S  2U    /* Chu kỳ ESP32 gửi telemetry đề nghị (2 giây/gói) */
#define MIN_VALID_CLOCK_YEAR     2026  /* Mốc năm tối thiểu coi là đồng hồ hệ thống đã đồng bộ NTP chuẩn */
#define DEFAULT_PSK_PATH         "/etc/ce224/psk.key" /* Đường dẫn mặc định chứa khóa bí mật HMAC-SHA256 */

/* --------------------------------------------------------------------------
 * ENUM: auth_mode_t
 * Mục đích: Chọn chính sách kiểm tra chữ ký HMAC-SHA256 trên các gói telemetry
 *           TCP từ ESP32 (cấu hình qua --auth-mode hoặc biến CE224_AUTH_MODE).
 * -------------------------------------------------------------------------- */
typedef enum {
    AUTH_MODE_COMPAT = 0,  /* Chế độ tương thích: có "hmac" thì bắt buộc đúng; chưa có vẫn cho qua kèm 1 log cảnh báo */
    AUTH_MODE_STRICT = 1   /* Chế độ nghiêm ngặt: TỪ CHỐI mọi gói TCP không có hoặc sai chữ ký HMAC-SHA256 */
} auth_mode_t;

/* --------------------------------------------------------------------------
 * STRUCT: tcp_client_t
 * Mục đích: Một khe (slot) cố định quản lý trạng thái của 1 kết nối TCP ESP32
 *           trong mảng tĩnh g_esp_clients[MAX_ESP_CLIENTS].
 * -------------------------------------------------------------------------- */
typedef struct {
    int32_t  fd;                       /* File descriptor socket TCP (-1 nghĩa là slot đang trống) */
    char     rx_buf[RX_BUF_CAP];       /* Bộ đệm tích lũy dòng byte TCP để cắt tách khung JSON hoàn chỉnh */
    size_t   rx_len;                   /* Số byte hợp lệ hiện đang nằm chờ xử lý trong rx_buf */
    char     peer_ip[INET_ADDRSTRLEN]; /* Địa chỉ IPv4 dạng chuỗi (VD: "192.168.1.50") để log & thay thế slot cũ */
    uint16_t peer_port;                /* Cổng TCP phía thiết bị ESP32 (đã đổi về host byte order) */
    uint64_t last_rx_ms;               /* Mốc CLOCK_MONOTONIC (ms) nhận dữ liệu cuối (phục vụ sweep timeout 30s) */
    bool     warned_unsigned;          /* Cờ đánh dấu đã in 1 lần cảnh báo gói không ký HMAC (tránh spam log) */
} tcp_client_t;

/* --------------------------------------------------------------------------
 * STRUCT: ctrl_client_t
 * Mục đích: Một khe (slot) cố định quản lý 1 kết nối Unix SOCK_STREAM tới
 *           /run/ce224/ctrl.sock từ tiến trình ce224_hmi hoặc Web Flask.
 * -------------------------------------------------------------------------- */
typedef struct {
    int32_t  fd;                 /* File descriptor Unix socket (-1 nghĩa là slot đang trống) */
    char     rx_buf[RX_BUF_CAP]; /* Bộ đệm tích lũy chuỗi lệnh JSON từ HMI / Flask */
    size_t   rx_len;             /* Số byte hiện có trong rx_buf */
    uid_t    peer_uid;           /* UID tiến trình gọi do nhân Linux cung cấp qua SO_PEERCRED */
    pid_t    peer_pid;           /* PID tiến trình gọi do nhân Linux cung cấp qua SO_PEERCRED (để truy vết log) */
    uint64_t last_rx_ms;         /* Mốc CLOCK_MONOTONIC (ms) cuối cùng nhận lệnh (timeout 5s) */
} ctrl_client_t;

/* --------------------------------------------------------------------------
 * NHÓM BIẾN TOÀN CỤC TĨNH (FILE-SCOPE STATIC — KHÔNG XUẤT RA NGOÀI MODULE)
 * Lưu ý nhúng: Toàn bộ tài nguyên nằm trong vùng nhớ .bss/.data tĩnh (zero-alloc).
 * -------------------------------------------------------------------------- */

/*
 * Cờ điều khiển vòng lặp chính:
 *   - volatile: bắt buộc CPU đọc lại từ RAM mỗi vòng lặp, không tối ưu hóa vào thanh ghi.
 *   - sig_atomic_t: kiểu chuẩn C bảo đảm ghi/đọc nguyên tử khi bị ngắt bởi tín hiệu SIGINT/SIGTERM.
 */
static volatile sig_atomic_t g_running = 1;

/* Tài nguyên IPC cấp hệ thống */
static int32_t      g_shm_fd   = -1;   /* File descriptor của đối tượng POSIX SHM /ce224_shm */
static ce224_shm_t *g_shm      = NULL; /* Con trỏ ánh xạ mmap() trỏ trực tiếp tới vùng nhớ 128 B dùng chung */
static int32_t      g_dgram_fd = -1;   /* Unix SOCK_DGRAM không chặn dùng để bắn tín hiệu đánh thức hmi.sock */

/* Hai hồ kết nối tĩnh (Static Connection Pools) thay thế hoàn toàn malloc/linked-list */
static tcp_client_t  g_esp_clients[MAX_ESP_CLIENTS];
static ctrl_client_t g_ctrl_clients[MAX_CTRL_CLIENTS];

/*
 * Trạng thái tác giả duy nhất (Single Source of Truth cho Mặt phẳng 1):
 * Mọi thay đổi cảm biến, chế độ AUTO/MANUAL, trạng thái bơm đều cập nhật vào
 * g_state trước, rồi mới đồng bộ ra g_shm (SHM), live_state.json và HMI.
 */
static ce224_shm_payload_t g_state;
/* Cờ chống kích hoạt lặp: chỉ gửi sự kiện OFFLINE 1 lần duy nhất khi ESP32 mất sóng > 15s */
static bool                g_offline_marked = false;

/* Cấu hình bảo mật HMAC-SHA256 nạp từ dòng lệnh / biến môi trường / tệp PSK */
static auth_mode_t g_auth_mode = AUTH_MODE_COMPAT; /* Mặc định chế độ tương thích */
static uint8_t     g_psk[128];                     /* Bộ đệm tĩnh chứa khóa bí mật PSK tối đa 128 byte */
static size_t      g_psk_len   = 0U;               /* Độ dài khóa thực tế (0 = chưa cấu hình khóa PSK) */

/* ------------------------------------------------------------------ */
/* Helpers: Time, Signals, Systemd Notify, Runtime Directory          */
/* ------------------------------------------------------------------ */

/*
 * HÀM: signal_handler
 * Mục đích: Bộ xử lý tín hiệu dừng mềm (SIGINT khi nhấn Ctrl+C, SIGTERM khi
 *           systemd stop). Chỉ thực hiện đúng 1 thao tác async-signal-safe là
 *           đặt g_running = 0 để vòng lặp main thoát sạch và giải phóng tài nguyên.
 * Tham số:
 *   - sig: Mã tín hiệu hệ điều hành (không cần dùng tới, ép (void) tránh warning).
 * Trả về: Không có.
 */
static void signal_handler(int sig)
{
    (void)sig;
    g_running = 0;
}

/*
 * HÀM: monotonic_ms
 * Mục đích: Đọc đồng hồ đơn điệu của nhân Linux (CLOCK_MONOTONIC) đổi ra mili-giây.
 *           Đồng hồ này LUÔN tăng đều đặn từ lúc khởi động board và KHÔNG BAO GIỜ
 *           bị nhảy lùi/tiến khi dịch vụ NTP đồng bộ lại giờ thực -> lý tưởng cho
 *           mọi phép đo timeout (30s idle, 15s mất kết nối ESP32, 10s watchdog).
 * Tham số: Không có.
 * Trả về: Thời gian đơn điệu tính theo mili-giây (uint64_t), hoặc 0ULL nếu lỗi.
 */
static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    /* Đổi giây -> ms (*1000) và nano-giây -> ms (/1.000.000) bằng số nguyên 64-bit */
    return ((uint64_t)ts.tv_sec * 1000ULL) + ((uint64_t)ts.tv_nsec / 1000000ULL);
}

/*
 * HÀM: wall_epoch_ms
 * Mục đích: Đọc thời gian lịch thực tế (CLOCK_REALTIME — Unix Epoch tính từ
 *           01/01/1970 UTC) đổi ra mili-giây để lưu vào SHM/JSON cho giao diện
 *           hiển thị và đối chiếu bản ghi lịch sử SQLite.
 * Tham số: Không có.
 * Trả về: Mốc thời gian Epoch tính theo mili-giây, hoặc 0ULL nếu lỗi.
 */
static uint64_t wall_epoch_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000ULL) + ((uint64_t)ts.tv_nsec / 1000000ULL);
}

/*
 * HÀM: format_iso_now
 * Mục đích: Định dạng thời gian cục bộ hiện tại thành chuỗi ISO-8601 dạng
 *           "YYYY-MM-DDTHH:MM:SS" và kiểm tra xem đồng hồ hệ thống đã đồng bộ
 *           NTP hợp lệ chưa (năm >= MIN_VALID_CLOCK_YEAR = 2026).
 * Tham số:
 *   - out: Bộ đệm chuỗi đích.
 *   - cap: Sức chứa bộ đệm đích (khuyến nghị >= 24 byte).
 * Trả về: true nếu đồng hồ đã có năm >= 2026 (CE224_FLAG_CLOCK_VALID),
 *         false nếu board chưa đồng bộ NTP (VD đang kẹt ở năm 1970 sau khi mất điện).
 * Lưu ý: Dùng localtime_r() (phiên bản re-entrant an toàn) thay vì localtime().
 */
static bool format_iso_now(char *out, size_t cap)
{
    time_t    now = time(NULL);
    struct tm tm_now;
    /* localtime_r điền cấu trúc tm_now trên stack thay vì dùng biến tĩnh nội bộ libc */
    if (localtime_r(&now, &tm_now) != NULL &&
        strftime(out, cap, "%Y-%m-%dT%H:%M:%S", &tm_now) > 0U) {
        /* tm_year lưu số năm tính từ 1900 nên cộng 1900 để ra năm dương lịch thực */
        return ((tm_now.tm_year + 1900) >= MIN_VALID_CLOCK_YEAR);
    }
    /* Dự phòng an toàn nếu strftime thất bại: trả về mốc Epoch 1970 */
    (void)snprintf(out, cap, "1970-01-01T00:00:00");
    return false;
}

/*
 * HÀM: systemd_notify
 * Mục đích: Tự cài đặt giao thức sd_notify() nhẹ bằng Unix SOCK_DGRAM mà KHÔNG
 *           cần link thêm thư viện libsystemd. Dùng để báo cho systemd biết:
 *           "READY=1" (khởi động xong), "WATCHDOG=1" (nhịp tim sống mỗi 10s),
 *           "STOPPING=1" (đang thoát an toàn).
 * Tham số:
 *   - state: Chuỗi trạng thái chuẩn systemd (VD: "READY=1", "WATCHDOG=1").
 * Trả về: Không có (tự bỏ qua êm ái nếu chạy thủ công ngoài systemd không có NOTIFY_SOCKET).
 */
static void systemd_notify(const char *state)
{
    /* systemd tự truyền đường dẫn socket báo cáo qua biến môi trường NOTIFY_SOCKET */
    const char        *sock_path = getenv("NOTIFY_SOCKET");
    int32_t            fd;
    struct sockaddr_un addr;
    size_t             path_len;
    socklen_t          addr_len;

    /* Chỉ chấp nhận đường dẫn tuyệt đối ('/') hoặc Linux abstract namespace ('@') */
    if (!sock_path || !state || (sock_path[0] != '/' && sock_path[0] != '@')) {
        return;
    }
    path_len = strlen(sock_path);
    if (path_len >= sizeof(addr.sun_path)) {
        return;
    }

    /* SOCK_CLOEXEC đảm bảo fd tự đóng nếu tiến trình từng gọi exec() */
    fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, sock_path, path_len);
    /* Quy ước Linux Abstract Socket: thay ký tự '@' đầu tiên bằng byte '\0' */
    if (addr.sun_path[0] == '@') {
        addr.sun_path[0] = '\0';
    }
    /* Tính đúng chiều dài địa chỉ theo độ dài path thực (quan trọng với abstract socket) */
    addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + path_len);
    /* MSG_NOSIGNAL tránh nhận tín hiệu SIGPIPE làm chết tiến trình nếu systemd đóng socket */
    (void)sendto(fd, state, strlen(state), MSG_NOSIGNAL,
                 (const struct sockaddr *)&addr, addr_len);
    close(fd);
}

/*
 * HÀM: ensure_runtime_dir
 * Mục đích: Đảm bảo thư mục runtime trên RAM (/run/ce224) đã tồn tại trước khi
 *           tạo socket /run/ce224/ctrl.sock và file live_state.json.
 * Tham số: Không có.
 * Trả về: Không có (quyền 0750: chủ sở hữu rwx, nhóm ce224 r-x, người ngoài không truy cập).
 */
static void ensure_runtime_dir(void)
{
    struct stat st;
    if (stat(CE224_RUNTIME_DIR, &st) != 0) {
        (void)mkdir(CE224_RUNTIME_DIR, 0750);
    }
}

/*
 * HÀM: load_psk
 * Mục đích: Nạp khóa bí mật chia sẻ trước (PSK — Pre-Shared Key) vào mảng tĩnh
 *           g_psk[128] để phục vụ xác thực HMAC-SHA256 gói TCP từ ESP32.
 * Thứ tự ưu tiên:
 *   1. Biến môi trường CE224_PSK (tiện khi chạy test hoặc truyền từ systemd EnvironmentFile).
 *   2. Tệp nhị phân/văn bản psk_path (mặc định /etc/ce224/psk.key), tự cắt bỏ ký tự
 *      xuống dòng '\n', '\r' và dấu cách thừa ở cuối tệp.
 * Tham số:
 *   - psk_path: Đường dẫn tới tệp khóa PSK.
 * Trả về: Không có (cập nhật g_psk và g_psk_len).
 */
static void load_psk(const char *psk_path)
{
    const char *env_psk = getenv("CE224_PSK");
    FILE       *fp;
    size_t      n;

    /* Ưu tiên 1: Nạp trực tiếp từ biến môi trường nếu có */
    if (env_psk && env_psk[0] != '\0') {
        size_t len = strlen(env_psk);
        if (len > sizeof(g_psk)) {
            len = sizeof(g_psk); /* Cắt chặn an toàn không vượt quá 128 byte */
        }
        memcpy(g_psk, env_psk, len);
        g_psk_len = len;
        return;
    }

    /* Ưu tiên 2: Đọc từ tệp trên đĩa (thường có quyền 0640 chỉ root/ce224 đọc được) */
    if (!psk_path || psk_path[0] == '\0') {
        return;
    }
    fp = fopen(psk_path, "rb");
    if (!fp) {
        return; /* Không có tệp PSK: g_psk_len vẫn bằng 0 (chạy không kiểm tra HMAC) */
    }
    n = fread(g_psk, 1U, sizeof(g_psk), fp);
    fclose(fp);
    /* Loại bỏ các ký tự trắng/xuống dòng thừa do trình soạn thảo tự thêm ở cuối file key */
    while (n > 0U && (g_psk[n - 1U] == '\n' || g_psk[n - 1U] == '\r' || g_psk[n - 1U] == ' ')) {
        n--;
    }
    g_psk_len = n;
}

/* ------------------------------------------------------------------ */
/* Single-Writer C11 Atomic SHM (/dev/shm/ce224_shm, 128 B, 0640)     */
/* ------------------------------------------------------------------ */

/*
 * HÀM: init_shm_single_writer
 * Mục đích: Khởi tạo vùng nhớ dùng chung POSIX Shared Memory (/dev/shm/ce224_shm)
 *           với kích thước chính xác 128 byte (ce224_shm_t) và ánh xạ vào không
 *           gian địa chỉ của tiến trình qua mmap(MAP_SHARED).
 * Tham số: Không có.
 * Trả về: 0 nếu thành công (g_shm trỏ tới vùng nhớ hợp lệ), -1 nếu lỗi hệ thống.
 * Lưu ý bảo mật & Linux:
 *   - Chỉ tiến trình này mở O_CREAT | O_RDWR; HMI chỉ mở O_RDONLY.
 *   - Gọi fchmod(0640) tường minh sau shm_open để ép quyền nhóm đọc được bất chấp umask.
 */
static int32_t init_shm_single_writer(void)
{
    void *addr;

    /* Tạo mới (nếu chưa có) hoặc mở lại đối tượng SHM trên RAM /dev/shm/ce224_shm */
    g_shm_fd = shm_open(CE224_SHM_NAME, O_CREAT | O_RDWR, 0640);
    if (g_shm_fd < 0) {
        perror("[TCP-GW] shm_open");
        return -1;
    }
    /* Cố định quyền 0640: chủ tiến trình đọc/ghi (rw-), nhóm ce224 chỉ đọc (r--), khác (---) */
    (void)fchmod(g_shm_fd, 0640);

    /* Định kích thước chính xác 128 byte cho đối tượng SHM (bắt buộc trước khi gọi mmap) */
    if (ftruncate(g_shm_fd, (off_t)sizeof(ce224_shm_t)) != 0) {
        perror("[TCP-GW] ftruncate SHM");
        close(g_shm_fd);
        g_shm_fd = -1;
        return -1;
    }

    /* Ánh xạ 128 byte SHM vào không gian bộ nhớ ảo với cờ MAP_SHARED để tiến trình khác thấy tức thì */
    addr = mmap(NULL, sizeof(ce224_shm_t), PROT_READ | PROT_WRITE, MAP_SHARED, g_shm_fd, 0);
    if (addr == MAP_FAILED) {
        perror("[TCP-GW] mmap SHM");
        close(g_shm_fd);
        g_shm_fd = -1;
        return -1;
    }

    /* Lưu con trỏ đã ánh xạ để shm_publish_state() ghi trực tiếp với tốc độ RAM */
    g_shm = (ce224_shm_t *)addr;
    return 0;
}

/*
 * HÀM: shm_publish_state
 * Mục đích: Công bố bản sao mới nhất của g_state (120 byte) vào vùng nhớ SHM
 *           dùng chung theo giao thức Single-Writer C11 Atomic Seqlock, đảm bảo
 *           tiến trình HMI đang đọc đồng thời trên nhân CPU ARM64 khác KHÔNG BAO
 *           GIỜ đọc phải dữ liệu nửa cũ nửa mới (torn read) mà không cần khóa mutex!
 *
 * GIẢI THÍCH CHI TIẾT C11 ATOMIC MEMORY ORDERING TRÊN ARM64:
 *   CPU ARM64 (Cortex-A53 trên Orange Pi Zero 3W) có mô hình bộ nhớ yếu
 *   (Weakly-Ordered Memory): CPU và trình biên dịch có thể tự đảo thứ tự lệnh
 *   ghi RAM để tối ưu tốc độ nếu không có rào chắn bộ nhớ (memory barrier).
 *   Quy trình 4 bước chuẩn sau khóa chặt thứ tự quan sát giữa các nhân CPU:
 *     Bước 1: Đọc seq hiện tại bằng memory_order_relaxed (vì chỉ có DUY NHẤT 1
 *             Writer nên không cần đồng bộ với Writer nào khác). Chuẩn hóa về số
 *             chẵn `base` (cur & ~1U, tránh 0 bằng cách khởi đầu từ 2).
 *     Bước 2: Ghi seq = base + 1 (SỐ LẺ = "bắt đầu giao dịch ghi") rồi dựng hàng
 *             rào `atomic_thread_fence(memory_order_release)` (lệnh `dmb ish` trên
 *             ARM64) nhằm CẤM mọi phép ghi payload ở Bước 3 bị đẩy ngược lên trước
 *             thời điểm seq đổi sang số lẻ.
 *     Bước 3: Gọi memcpy() sao chép trọn vẹn 120 byte g_state vào g_shm->payload
 *             (hoàn toàn hợp lệ C11 vì payload không có qualifier _Atomic).
 *     Bước 4: Ghi seq = base + 2 (SỐ CHẴN = "giao dịch hoàn tất") với
 *             `memory_order_release` (phát trực tiếp lệnh `STLR` — Store-Release
 *             trên ARM64), đảm bảo 100% 120 byte payload đã nổi lên cache chia sẻ
 *             của mọi nhân CPU TRƯỚC KHI Reader nhìn thấy seq chuyển sang chẵn!
 * Tham số: Không có (đọc trực tiếp biến toàn cục g_state).
 * Trả về: Không có.
 */
static void shm_publish_state(void)
{
    uint32_t cur;
    uint32_t base;

    if (!g_shm) {
        return;
    }

    /* Đọc số thứ tự hiện tại (relaxed vì duy nhất 1 tiến trình ghi vào g_shm->seq) */
    cur  = atomic_load_explicit(&g_shm->seq, memory_order_relaxed);
    /* Xóa bit thấp nhất (~1U) để đảm bảo base là số chẵn; nếu đang 0 (khởi tạo) thì lấy 2U */
    base = (cur == 0U) ? 2U : (cur & ~1U);

    /* Pha mở Seqlock: ghi số LẺ báo hiệu cho Reader (HMI) biết Writer đang cập nhật payload */
    atomic_store_explicit(&g_shm->seq, base + 1U, memory_order_relaxed);
    /* Rào chắn bộ nhớ Release (ARM64: dmb ish): ngăn memcpy bên dưới bị sắp xếp lại lên trước */
    atomic_thread_fence(memory_order_release);

    /* Sao chép khối payload 120 byte không-atomic vào vùng nhớ chia sẻ */
    memcpy(&g_shm->payload, &g_state, sizeof(ce224_shm_payload_t));

    /* Pha đóng Seqlock (ARM64: lệnh STLR): đảm bảo mọi byte payload đã hoàn tất trước khi seq thành CHẴN */
    atomic_store_explicit(&g_shm->seq, base + 2U, memory_order_release);
}

/*
 * HÀM: json_escape_str
 * Mục đích: Chuẩn hóa một chuỗi văn bản thô trước khi nhúng vào giá trị chuỗi
 *           JSON `"..."` nhằm chống hỏng cú pháp JSON (hoặc JSON injection):
 *             - Ký tự `"` và `\` được chèn thêm `\` phía trước.
 *             - Ký tự xuống dòng/điều khiển (mã ASCII < 32) được thay bằng dấu cách `' '`.
 * Tham số:
 *   - src: Chuỗi nguồn cần lọc (an toàn nếu NULL).
 *   - dst: Bộ đệm chuỗi đích.
 *   - cap: Sức chứa tối đa của dst (byte).
 * Trả về: Không có (luôn kết thúc dst bằng '\0').
 */
static void json_escape_str(const char *src, char *dst, size_t cap)
{
    size_t i = 0U;
    if (!dst || cap == 0U) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    /* Điều kiện (i + 2U) < cap luôn chừa đủ chỗ cho 2 ký tự escape (VD: '\"') + 1 byte '\0' */
    while (*src != '\0' && (i + 2U) < cap) {
        if (*src == '"' || *src == '\\') {
            dst[i++] = '\\';
            dst[i++] = *src;
        } else if (*src == '\n' || *src == '\r' || (unsigned char)*src < 32U) {
            dst[i++] = ' ';
        } else {
            dst[i++] = *src;
        }
        src++;
    }
    dst[i] = '\0';
}

/*
 * HÀM: publish_live_state_tmpfs
 * Mục đích: Xuất bản trạng thái sống mới nhất của hệ thống ra file JSON nằm
 *           trên RAM tmpfs (/run/ce224/live_state.json) để Web Flask đọc trực
 *           tiếp mỗi 2 giây mà KHÔNG khóa SQLite và KHÔNG ghi vào thẻ nhớ Flash.
 * Cơ chế Atomic Rename:
 *   1. Ghi trọn vẹn chuỗi JSON vào file tạm `/run/ce224/live_state.json.tmp`.
 *   2. Chỉ khi write() ghi đủ 100% số byte mới gọi `rename(tmp_path, live_state.json)`.
 *   3. Trên hệ thống tệp POSIX/tmpfs, `rename()` trong cùng thư mục là thao tác
 *      nguyên tử ở tầng kernel -> Web Flask luôn đọc được 1 file JSON trọn vẹn,
 *      KHÔNG BAO GIỜ gặp lỗi JSONParseError do đọc trúng lúc đang ghi nửa chừng!
 * Tham số: Không có (đọc trực tiếp g_state).
 * Trả về: Không có.
 */
static void publish_live_state_tmpfs(void)
{
    /* Nối chuỗi hằng lúc biên dịch: "/run/ce224/live_state.json.tmp" */
    static const char tmp_path[] = CE224_LIVE_JSON_PATH ".tmp";
    char              esc_status[64];
    char              buf[512];
    int               n;
    int32_t           fd;

    /* Lọc escape cho chuỗi status_text phòng trường hợp chứa dấu ngoặc kép hoặc gạch chéo */
    json_escape_str(g_state.status_text, esc_status, sizeof(esc_status));
    /* Đóng gói toàn bộ thông số từ g_state thành 1 dòng JSON chuẩn cho Web Flask */
    n = snprintf(
        buf, sizeof(buf),
        "{\"temperature\":%.2f,\"air_humidity\":%.2f,\"soil_humidity\":%.2f,"
        "\"face_state\":%u,\"motor_state\":%u,\"auto_mode\":%u,"
        "\"sensor_flags\":%u,\"fault_code\":%u,\"esp_connected\":%s,"
        "\"sensor_valid\":%s,\"esp_rx_count\":%u,"
        "\"sensor_epoch_ms\":%llu,\"sensor_mono_ms\":%llu,"
        "\"timestamp\":\"%.23s\",\"status\":\"%.60s\"}\n",
        (double)g_state.temperature, (double)g_state.air_humidity, (double)g_state.soil_humidity,
        g_state.face_state, g_state.motor_state, g_state.auto_mode,
        g_state.sensor_flags, g_state.fault_code,
        ((g_state.sensor_flags & CE224_FLAG_ESP_CONNECTED) != 0U) ? "true" : "false",
        ((g_state.sensor_flags & CE224_FLAG_SENSOR_VALID) != 0U) ? "true" : "false",
        g_state.esp_rx_count,
        (unsigned long long)g_state.sensor_epoch_ms,
        (unsigned long long)g_state.sensor_mono_ms,
        g_state.timestamp_str, esc_status);

    /* Nếu snprintf bị lỗi hoặc chuỗi vượt quá sức chứa buf[512] -> hủy ghi để không tạo JSON hỏng */
    if (n <= 0 || (size_t)n >= sizeof(buf)) {
        return;
    }

    /* Tạo/ghi đè file tạm trên RAM tmpfs với quyền 0640 và cờ O_CLOEXEC */
    fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0640);
    if (fd < 0) {
        return;
    }
    /* Chỉ thực hiện hoán đổi nguyên tử rename() nếu đã ghi trọn vẹn n byte */
    if (write(fd, buf, (size_t)n) == (ssize_t)n) {
        (void)fchmod(fd, 0640); /* Đảm bảo tiến trình Flask cùng nhóm ce224 đọc được */
        close(fd);
        (void)rename(tmp_path, CE224_LIVE_JSON_PATH);
    } else {
        /* Ghi lỗi giữa chừng -> đóng và xóa sạch file tạm, giữ nguyên file live_state cũ */
        close(fd);
        (void)unlink(tmp_path);
    }
}

/*
 * HÀM: notify_hmi_dgram
 * Mục đích: Bắn một gói datagram siêu nhẹ (VD: "SENSOR_UPD") tới Unix socket
 *           /run/ce224/hmi.sock để đánh thức tiến trình giao diện ce224_hmi
 *           cập nhật màn hình LCD ngay lập tức thay vì phải chờ chu kỳ polling.
 * Tham số:
 *   - payload: Chuỗi thông báo ngắn cần gửi.
 * Trả về: Không có (fire-and-forget: nếu HMI chưa chạy hoặc đang bận thì bỏ qua
 *         ngay lập tức nhờ cờ MSG_DONTWAIT, không bao giờ làm chậm Gateway).
 */
static void notify_hmi_dgram(const char *payload)
{
    struct sockaddr_un dst;
    size_t             len;

    if (g_dgram_fd < 0 || !payload) {
        return;
    }
    memset(&dst, 0, sizeof(dst));
    dst.sun_family = AF_UNIX;
    (void)snprintf(dst.sun_path, sizeof(dst.sun_path), "%s", CE224_HMI_SOCK);
    len = strlen(payload);
    /* MSG_DONTWAIT: không bao giờ block; MSG_NOSIGNAL: không phát SIGPIPE nếu đầu kia đóng */
    (void)sendto(g_dgram_fd, payload, len, MSG_DONTWAIT | MSG_NOSIGNAL,
                 (const struct sockaddr *)&dst, (socklen_t)sizeof(dst));
}

/*
 * HÀM: send_db_event_async
 * Mục đích: Đẩy sự kiện lịch sử (sensor_live, mode_event, pump_event) dưới dạng
 *           1 dòng JSON sang tiến trình Python Database_manager.py qua Unix
 *           SOCK_STREAM (/run/ce224/db.sock) để ghi vào SQLite.
 * Thiết kế tách biệt lỗi (Fault Isolation):
 *   - Đặt timeout gửi/nhận cực ngắn (SO_SNDTIMEO / SO_RCVTIMEO = 25 ms).
 *   - Nếu Database_manager.py bị sập hoặc SQLite đang bận, hàm này sẽ tự bỏ qua
 *     rất nhanh để KHÔNG BAO GIỜ làm tắc luồng điều khiển bơm thời gian thực!
 * Tham số:
 *   - json_line: Chuỗi JSON kết thúc bằng '\n' cần gửi cho DB service.
 * Trả về: Không có.
 */
static void send_db_event_async(const char *json_line)
{
    int32_t            fd;
    struct sockaddr_un dst;
    struct timeval     tv;
    size_t             len;

    if (!json_line) {
        return;
    }
    /* Mở một kết nối Unix stream ngắn hạn (short-lived) kèm cờ SOCK_CLOEXEC */
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return;
    }
    /* Áp trần thời gian chờ 25.000 micro-giây (25 ms) chống treo vòng lặp poll() chính */
    tv.tv_sec  = 0;
    tv.tv_usec = 25000;
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    memset(&dst, 0, sizeof(dst));
    dst.sun_family = AF_UNIX;
    (void)snprintf(dst.sun_path, sizeof(dst.sun_path), "%s", CE224_DB_SOCK);

    /* Nếu kết nối thành công tới db.sock -> gửi gói JSON và đóng socket ngay */
    if (connect(fd, (const struct sockaddr *)&dst, (socklen_t)sizeof(dst)) == 0) {
        len = strlen(json_line);
        (void)send(fd, json_line, len, MSG_NOSIGNAL);
    }
    close(fd);
}

/* ------------------------------------------------------------------ */
/* Zero-Allocation jsmn JSON Helpers                                  */
/* (Tiện ích trích xuất giá trị trực tiếp từ mảng token jsmn trên     */
/*  stack mà không sao chép thừa và không gọi malloc/free)            */
/* ------------------------------------------------------------------ */

/*
 * HÀM: jsmn_tok_eq
 * Mục đích: Kiểm tra một token JSMN_STRING trong chuỗi JSON gốc có trùng khớp
 *           chính xác 100% với chuỗi C hằng `s` hay không (dùng để so tên khóa).
 * Tham số:
 *   - json: Chuỗi văn bản JSON gốc.
 *   - tok : Con trỏ tới token cần kiểm tra.
 *   - s   : Chuỗi khóa đích cần so sánh (VD: "temperature", "cmd").
 * Trả về: true nếu đúng kiểu STRING, cùng độ dài và khớp từng ký tự; ngược lại false.
 */
static bool jsmn_tok_eq(const char *json, const jsmntok_t *tok, const char *s)
{
    size_t tlen;
    /* Chỉ so sánh với token loại chuỗi hợp lệ có khoảng [start, end) đúng thứ tự */
    if (!tok || tok->type != JSMN_STRING || tok->start < 0 || tok->end < tok->start) {
        return false;
    }
    /* Tính độ dài thực của lát cắt token rồi đối chiếu độ dài trước khi strncmp */
    tlen = (size_t)(tok->end - tok->start);
    return (strlen(s) == tlen) && (strncmp(json + tok->start, s, tlen) == 0);
}

/*
 * HÀM: jsmn_find_in_object
 * Mục đích: Tìm chỉ số (index) của token GIÁ TRỊ ứng với khóa `key` nằm TRỰC TIẾP
 *           bên trong JSON Object tại chỉ số `obj_idx` (không tìm nhầm vào các
 *           object lồng sâu hơn nhờ kiểm tra toks[i].parent == obj_idx).
 * Tham số:
 *   - json   : Chuỗi văn bản JSON gốc.
 *   - toks   : Mảng token do jsmn_parse() sinh ra.
 *   - ntoks  : Tổng số token hợp lệ trong mảng `toks`.
 *   - obj_idx: Chỉ số token JSMN_OBJECT cần tra cứu (0 nếu là root object).
 *   - key    : Tên khóa cần tìm (VD: "sensors", "temperature").
 * Trả về: Chỉ số của token giá trị (i + 1) nếu tìm thấy, hoặc -1 nếu không có.
 */
static int32_t jsmn_find_in_object(const char *json, const jsmntok_t *toks,
                                   int32_t ntoks, int32_t obj_idx, const char *key)
{
    int32_t i;
    /* Xác nhận obj_idx nằm trong mảng và đúng là một JSMN_OBJECT */
    if (obj_idx < 0 || obj_idx >= ntoks || toks[obj_idx].type != JSMN_OBJECT) {
        return -1;
    }
    /* Duyệt các token đứng sau obj_idx để tìm khóa là con trực tiếp của obj_idx */
    for (i = obj_idx + 1; i < ntoks; i++) {
        if (toks[i].parent == obj_idx && toks[i].type == JSMN_STRING) {
            /*
             * Trong bố cục phẳng của jsmn: ngay sau token khóa `i` là token giá trị `i + 1`
             * có trường `parent == i` (đã được đặt khi parser gặp dấu hai chấm `:`).
             */
            if (jsmn_tok_eq(json, &toks[i], key) && (i + 1) < ntoks &&
                toks[i + 1].parent == i) {
                return i + 1;
            }
        }
    }
    return -1;
}

/*
 * HÀM: jsmn_tok_to_float
 * Mục đích: Chuyển một token JSMN_PRIMITIVE (số thực/nguyên dạng chuỗi trong JSON)
 *           thành số dấu phẩy động `float` có kiểm tra cú pháp chặt chẽ.
 * Tham số:
 *   - json: Chuỗi JSON gốc.
 *   - tok : Token nguyên thủy cần chuyển đổi.
 *   - out : Con trỏ nhận giá trị float đầu ra.
 * Trả về: true nếu chuyển đổi thành công toàn bộ token; false nếu là null/true/false
 *         hoặc chứa ký tự rác không phải số.
 */
static bool jsmn_tok_to_float(const char *json, const jsmntok_t *tok, float *out)
{
    char  tmp[48]; /* Bộ đệm nhỏ trên stack để gắn '\0' trước khi đưa cho strtof() */
    char *endp = NULL;
    size_t len;
    float  v;

    if (!tok || !out || tok->type != JSMN_PRIMITIVE || tok->start < 0 || tok->end <= tok->start) {
        return false;
    }
    len = (size_t)(tok->end - tok->start);
    if (len >= sizeof(tmp)) {
        return false; /* Chặn số quá dài bất thường (> 47 ký tự) */
    }
    memcpy(tmp, json + tok->start, len);
    tmp[len] = '\0';
    /* Từ chối tường minh các từ khóa JSON không phải số */
    if (strcmp(tmp, "null") == 0 || strcmp(tmp, "true") == 0 || strcmp(tmp, "false") == 0) {
        return false;
    }
    /* strtof() phân tích số thực và gán endp trỏ tới ký tự đầu tiên không parse được */
    v = strtof(tmp, &endp);
    /* Bắt buộc parse hết toàn bộ chuỗi (*endp == '\0'), không chấp nhận dạng "25.5abc" */
    if (endp == tmp || *endp != '\0') {
        return false;
    }
    *out = v;
    return true;
}

/*
 * HÀM: jsmn_tok_to_i64
 * Mục đích: Chuyển một token JSMN_PRIMITIVE thành số nguyên 64-bit có dấu (`int64_t`).
 *           Hỗ trợ linh hoạt cả boolean JSON ("true" -> 1, "false" -> 0) lẫn số
 *           nguyên cơ số 10 (VD: pump = 1 / true, timestamp = 1734864000).
 * Tham số:
 *   - json: Chuỗi JSON gốc.
 *   - tok : Token nguyên thủy nguồn.
 *   - out : Con trỏ nhận kết quả int64_t.
 * Trả về: true nếu hợp lệ, false nếu không thể chuyển sang số nguyên/boolean.
 */
static bool jsmn_tok_to_i64(const char *json, const jsmntok_t *tok, int64_t *out)
{
    char     tmp[48];
    char    *endp = NULL;
    size_t   len;
    long long v;

    if (!tok || !out || tok->type != JSMN_PRIMITIVE || tok->start < 0 || tok->end <= tok->start) {
        return false;
    }
    len = (size_t)(tok->end - tok->start);
    if (len >= sizeof(tmp)) {
        return false;
    }
    memcpy(tmp, json + tok->start, len);
    tmp[len] = '\0';
    /* Ánh xạ boolean JSON sang 1/0 giúp tương thích cả ESP32/Python gửi true/false hay 1/0 */
    if (strcmp(tmp, "true") == 0) {
        *out = 1;
        return true;
    }
    if (strcmp(tmp, "false") == 0) {
        *out = 0;
        return true;
    }
    /* Chuyển chuỗi thập phân sang số nguyên 64-bit và kiểm tra không có ký tự thừa */
    v = strtoll(tmp, &endp, 10);
    if (endp == tmp || *endp != '\0') {
        return false;
    }
    *out = (int64_t)v;
    return true;
}

/*
 * HÀM: jsmn_tok_to_str
 * Mục đích: Sao chép nội dung một token JSMN_STRING vào bộ đệm đích `out`
 *           (có giới hạn `cap` và tự động bỏ ký tự escape `\` đơn giản).
 * Tham số:
 *   - json: Chuỗi JSON gốc.
 *   - tok : Token chuỗi nguồn.
 *   - out : Bộ đệm chuỗi đích.
 *   - cap : Sức chứa tối đa của `out` (byte, bao gồm '\0').
 * Trả về: true nếu token đúng kiểu JSMN_STRING hợp lệ, ngược lại false.
 */
static bool jsmn_tok_to_str(const char *json, const jsmntok_t *tok, char *out, size_t cap)
{
    size_t i = 0U;
    int32_t p;

    if (!tok || !out || cap == 0U || tok->type != JSMN_STRING ||
        tok->start < 0 || tok->end < tok->start) {
        return false;
    }
    /* Giữ (i + 1U) < cap để luôn chừa ít nhất 1 byte cuối cho ký tự kết thúc '\0' */
    for (p = tok->start; p < tok->end && (i + 1U) < cap; p++) {
        /* Gỡ bỏ dấu gạch chéo escape `\` đứng trước ký tự đặc biệt (VD: `\"` -> `"`) */
        if (json[p] == '\\' && (p + 1) < tok->end) {
            p++;
        }
        out[i++] = json[p];
    }
    out[i] = '\0';
    return true;
}

/*
 * NHÓM HÀM TIỆN ÍCH CẤP CAO: jsmn_get_float / jsmn_get_i64 / jsmn_get_str
 * Mục đích: Kết hợp 2 bước "tìm khóa `key` trong object `obj_idx`" + "chuyển
 *           đổi sang kiểu C tương ứng" chỉ trong 1 lời gọi gọn gàng.
 * Trả về: true nếu tìm thấy khóa VÀ ép kiểu thành công; ngược lại false (không
 *         làm thay đổi biến `*out` nếu thất bại).
 */
static bool jsmn_get_float(const char *json, const jsmntok_t *toks, int32_t ntoks,
                           int32_t obj_idx, const char *key, float *out)
{
    int32_t idx = jsmn_find_in_object(json, toks, ntoks, obj_idx, key);
    return (idx >= 0) ? jsmn_tok_to_float(json, &toks[idx], out) : false;
}

static bool jsmn_get_i64(const char *json, const jsmntok_t *toks, int32_t ntoks,
                         int32_t obj_idx, const char *key, int64_t *out)
{
    int32_t idx = jsmn_find_in_object(json, toks, ntoks, obj_idx, key);
    return (idx >= 0) ? jsmn_tok_to_i64(json, &toks[idx], out) : false;
}

static bool jsmn_get_str(const char *json, const jsmntok_t *toks, int32_t ntoks,
                         int32_t obj_idx, const char *key, char *out, size_t cap)
{
    int32_t idx = jsmn_find_in_object(json, toks, ntoks, obj_idx, key);
    return (idx >= 0) ? jsmn_tok_to_str(json, &toks[idx], out, cap) : false;
}

/* ------------------------------------------------------------------ */
/* Networking Setup & Connection Hygiene (Keepalive + Idle Timeout)   */
/* ------------------------------------------------------------------ */

/*
 * HÀM: set_nonblocking
 * Mục đích: Bật cờ O_NONBLOCK trên một file descriptor socket để mọi lời gọi
 *           accept/recv/send trên socket đó KHÔNG BAO GIỜ chặn đứng vòng lặp
 *           đơn luồng poll() (nếu chưa có dữ liệu sẽ trả ngay -1 với EAGAIN).
 * Tham số:
 *   - fd: File descriptor socket cần cấu hình.
 * Trả về: Không có.
 */
static void set_nonblocking(int32_t fd)
{
    /* Đọc bộ cờ hiện tại bằng F_GETFL rồi hợp thêm bit O_NONBLOCK bằng F_SETFL */
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
}

/*
 * HÀM: enable_tcp_keepalive
 * Mục đích: Bật cơ chế dò kết nối chết ở tầng nhân TCP (TCP Keepalive) trên
 *           socket ESP32 để phát hiện nhanh tình trạng mất điện đột ngột / rớt
 *           Wi-Fi mà ESP32 không kịp gửi gói TCP FIN/RST (half-open connection).
 * Cấu hình thời gian phát hiện:
 *   - idle = 10s : Im lặng 10 giây bắt đầu gửi gói probe đầu tiên.
 *   - intvl = 5s : Nếu không thấy ACK, gửi nhắc lại mỗi 5 giây.
 *   - cnt = 3    : Sau 3 lần probe thất bại (10 + 5*3 = 25s), nhân Linux tự đánh
 *                  dấu socket lỗi (POLLERR/POLLHUP) để giải phóng slot.
 * Tham số:
 *   - fd: Socket TCP client ESP32 vừa accept().
 * Trả về: Không có.
 */
static void enable_tcp_keepalive(int32_t fd)
{
    int on    = 1;
    int idle  = 10;
    int intvl = 5;
    int cnt   = 3;

    (void)setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
#ifdef TCP_KEEPIDLE
    (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
#endif
#ifdef TCP_KEEPINTVL
    (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
#endif
#ifdef TCP_KEEPCNT
    (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
#endif
}

/*
 * HÀM: create_udp_server
 * Mục đích: Tạo socket UDP IPv4 non-blocking lắng nghe trên mọi giao diện mạng
 *           (INADDR_ANY = 0.0.0.0) tại cổng `port` (5000) để nhận gói quảng bá
 *           (broadcast) tìm IP Gateway tự động của ESP32.
 * Tham số:
 *   - port: Số cổng UDP (host byte order, VD: 5000U).
 * Trả về: File descriptor socket UDP (>= 0) nếu thành công, hoặc -1 nếu lỗi.
 */
static int32_t create_udp_server(uint16_t port)
{
    int32_t            fd;
    int                opt = 1;
    struct sockaddr_in addr;

    /* Tạo socket UDP IPv4 kèm SOCK_CLOEXEC chống rò rỉ fd sang tiến trình con */
    fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        perror("[TCP-GW] UDP socket");
        return -1;
    }
    /* SO_REUSEADDR: cho phép khởi động lại daemon ngay mà không gặp lỗi "Address already in use" */
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    /* SO_BROADCAST: cho phép nhận/gửi các gói quảng bá LAN 255.255.255.255 */
    (void)setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &opt, sizeof(opt));

    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY); /* Lắng nghe trên mọi card mạng (Wi-Fi/Ethernet) */
    addr.sin_port        = htons(port);       /* Đổi số cổng từ host order sang network Big-Endian */

    if (bind(fd, (const struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("[TCP-GW] UDP bind");
        close(fd);
        return -1;
    }
    set_nonblocking(fd);
    return fd;
}

/*
 * HÀM: create_tcp_listener
 * Mục đích: Tạo socket lắng nghe TCP IPv4 (AF_INET, SOCK_STREAM) non-blocking
 *           dùng cho cổng 5007 (chính) và cổng 8080 (tương thích cũ).
 * Tham số:
 *   - bind_addr_host: Địa chỉ IP gắn kết dạng host byte order (VD: INADDR_ANY).
 *   - port          : Cổng TCP lắng nghe (host byte order).
 * Trả về: File descriptor listening socket (>= 0) nếu thành công, -1 nếu lỗi.
 */
static int32_t create_tcp_listener(uint32_t bind_addr_host, uint16_t port)
{
    int32_t            fd;
    int                opt = 1;
    struct sockaddr_in addr;

    fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        perror("[TCP-GW] TCP socket");
        return -1;
    }
    /* SO_REUSEADDR + SO_REUSEPORT: đảm bảo restart dịch vụ tức thì dù có kết nối TIME_WAIT cũ */
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
#ifdef SO_REUSEPORT
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &opt, sizeof(opt));
#endif

    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(bind_addr_host);
    addr.sin_port        = htons(port);

    if (bind(fd, (const struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("[TCP-GW] TCP bind");
        close(fd);
        return -1;
    }
    /* Đặt hàng đợi chờ kết nối (backlog = 8) phù hợp số slot MAX_ESP_CLIENTS = 8 */
    if (listen(fd, 8) < 0) {
        perror("[TCP-GW] TCP listen");
        close(fd);
        return -1;
    }
    set_nonblocking(fd);
    return fd;
}

/*
 * HÀM: create_unix_ctrl_listener
 * Mục đích: Tạo Unix Domain Socket lắng nghe cho Mặt phẳng Điều khiển An toàn
 *           (/run/ce224/ctrl.sock, kiểu SOCK_STREAM, quyền 0660).
 * Tham số:
 *   - sock_path: Đường dẫn file socket trên hệ thống tệp tmpfs (/run/ce224/ctrl.sock).
 * Trả về: File descriptor listening socket (>= 0) nếu thành công, -1 nếu lỗi.
 * Lưu ý Linux: Luôn gọi unlink(sock_path) trước bind() để dọn sạch file socket cũ
 *              còn sót lại nếu lần chạy trước bị mất điện đột ngột.
 */
static int32_t create_unix_ctrl_listener(const char *sock_path)
{
    int32_t            fd;
    struct sockaddr_un addr;

    ensure_runtime_dir();
    /* Xóa đường dẫn socket cũ (nếu có) để bind() không báo lỗi EADDRINUSE */
    (void)unlink(sock_path);

    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        perror("[TCP-GW] Unix ctrl socket");
        return -1;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    (void)snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock_path);

    if (bind(fd, (const struct sockaddr *)&addr, (socklen_t)sizeof(addr)) < 0) {
        perror("[TCP-GW] Unix ctrl bind");
        close(fd);
        return -1;
    }
    /* Quyền 0660: cho phép chủ sở hữu và các dịch vụ cùng nhóm ce224 (HMI, Flask) kết nối */
    (void)chmod(sock_path, 0660);

    if (listen(fd, 8) < 0) {
        perror("[TCP-GW] Unix ctrl listen");
        close(fd);
        return -1;
    }
    set_nonblocking(fd);
    return fd;
}

/*
 * HÀM: init_pools
 * Mục đích: Khởi tạo sạch hai mảng kết nối tĩnh (g_esp_clients và g_ctrl_clients)
 *           về trạng thái trống hoàn toàn (fd = -1) trước khi vào vòng lặp chính.
 * Tham số: Không có.
 * Trả về: Không có.
 */
static void init_pools(void)
{
    size_t i;
    for (i = 0U; i < MAX_ESP_CLIENTS; i++) {
        memset(&g_esp_clients[i], 0, sizeof(g_esp_clients[i]));
        g_esp_clients[i].fd = -1;
    }
    for (i = 0U; i < MAX_CTRL_CLIENTS; i++) {
        memset(&g_ctrl_clients[i], 0, sizeof(g_ctrl_clients[i]));
        g_ctrl_clients[i].fd = -1;
    }
}

/*
 * HÀM: close_esp_client / close_ctrl_client
 * Mục đích: Đóng socket của 1 client ESP32 hoặc client điều khiển, đặt lại
 *           fd = -1 và rx_len = 0 để tái sử dụng slot ngay (không rò rỉ fd).
 * Tham số:
 *   - c: Con trỏ tới phần tử slot trong mảng tĩnh tương ứng.
 * Trả về: Không có.
 */
static void close_esp_client(tcp_client_t *c)
{
    if (c && c->fd >= 0) {
        close(c->fd);
        c->fd     = -1;
        c->rx_len = 0U;
    }
}

static void close_ctrl_client(ctrl_client_t *c)
{
    if (c && c->fd >= 0) {
        close(c->fd);
        c->fd     = -1;
        c->rx_len = 0U;
    }
}

/*
 * HÀM: has_active_esp_client
 * Mục đích: Kiểm tra hiện có ít nhất 1 thiết bị ESP32 đang giữ kết nối TCP
 *           hoạt động hay không (để trả cờ `"esp_connected"` trong gói ACK
 *           của các lệnh SET_MODE / SET_MOTOR trên ctrl.sock).
 * Tham số: Không có.
 * Trả về: true nếu tồn tại tối thiểu 1 slot có fd >= 0, ngược lại false.
 */
static bool has_active_esp_client(void)
{
    size_t i;
    for (i = 0U; i < MAX_ESP_CLIENTS; i++) {
        if (g_esp_clients[i].fd >= 0) {
            return true;
        }
    }
    return false;
}

/*
 * HÀM: accept_esp_client
 * Mục đích: Chấp nhận kết nối TCP mới từ ESP32 trên cổng 5007 hoặc 8080, bật
 *           non-blocking + TCP Keepalive và cấp phát 1 khe trong g_esp_clients[].
 * Chiến lược tự phục hồi khi đầy 8 slot:
 *   - Khi ESP32 rớt Wi-Fi rồi kết nối lại liên tục, các kết nối cũ có thể chưa
 *     kịp timeout 30s. Nếu cả 8 slot đều đầy, hàm ưu tiên tìm và thay thế slot
 *     cũ nhất có CÙNG ĐỊA CHỈ IP (`oldest_same_ip`) để ESP32 thật luôn kết nối
 *     lại được mà không bị chặn oan; chỉ từ chối nếu 8 IP khác nhau đang chiếm hết.
 * Tham số:
 *   - listen_fd: Socket đang lắng nghe (fd_tcp_5007 hoặc fd_tcp_8080).
 *   - tag      : Nhãn in log phân biệt nguồn kết nối ("TCP-5007" / "TCP-8080").
 * Trả về: Không có.
 */
static void accept_esp_client(int32_t listen_fd, const char *tag)
{
    struct sockaddr_in cli_addr;
    socklen_t          cli_len = (socklen_t)sizeof(cli_addr);
    /* accept4(..., SOCK_CLOEXEC): vừa chấp nhận kết nối vừa gắn cờ CLOEXEC nguyên tử */
    int32_t            cfd     = accept4(listen_fd, (struct sockaddr *)&cli_addr, &cli_len, SOCK_CLOEXEC);
    char               ip_str[INET_ADDRSTRLEN] = "";
    uint64_t           now_ms = monotonic_ms();
    int32_t            free_slot = -1;
    int32_t            oldest_same_ip = -1;
    uint64_t           oldest_same_ts = UINT64_MAX;
    size_t             i;

    if (cfd < 0) {
        return;
    }

    /* Thiết lập không chặn và bật TCP Keepalive ngay sau khi nhận kết nối */
    set_nonblocking(cfd);
    enable_tcp_keepalive(cfd);
    /* Chuyển địa chỉ IPv4 nhị phân sang chuỗi dễ đọc (VD: "192.168.1.42") */
    (void)inet_ntop(AF_INET, &cli_addr.sin_addr, ip_str, sizeof(ip_str));

    /* Quét toàn bộ hồ tĩnh: tìm khe trống đầu tiên, đồng thời ghi nhớ slot cũ nhất cùng IP */
    for (i = 0U; i < MAX_ESP_CLIENTS; i++) {
        if (g_esp_clients[i].fd < 0 && free_slot < 0) {
            free_slot = (int32_t)i;
        } else if (g_esp_clients[i].fd >= 0 && strcmp(g_esp_clients[i].peer_ip, ip_str) == 0) {
            if (g_esp_clients[i].last_rx_ms < oldest_same_ts) {
                oldest_same_ts = g_esp_clients[i].last_rx_ms;
                oldest_same_ip = (int32_t)i;
            }
        }
    }

    /* Nếu hết khe trống nhưng chính IP này đang giữ slot cũ -> đá slot cũ nhất ra thay bằng slot mới */
    if (free_slot < 0 && oldest_same_ip >= 0) {
        printf("[%s] Thay thế slot cũ của %s để ESP32 kết nối lại.\n", tag, ip_str);
        close_esp_client(&g_esp_clients[oldest_same_ip]);
        free_slot = oldest_same_ip;
    }

    /* Nếu cả 8 slot đều bị các IP khác chiếm giữ -> từ chối kết nối mới chống cạn kiệt tài nguyên */
    if (free_slot < 0) {
        printf("[%s] Đầy %u slot ESP32, từ chối %s.\n", tag, MAX_ESP_CLIENTS, ip_str);
        close(cfd);
        return;
    }

    /* Lưu đầy đủ siêu dữ liệu vào khe vừa cấp phát */
    memset(&g_esp_clients[free_slot], 0, sizeof(g_esp_clients[free_slot]));
    g_esp_clients[free_slot].fd         = cfd;
    g_esp_clients[free_slot].peer_port  = ntohs(cli_addr.sin_port);
    g_esp_clients[free_slot].last_rx_ms = now_ms;
    (void)snprintf(g_esp_clients[free_slot].peer_ip,
                   sizeof(g_esp_clients[free_slot].peer_ip), "%s", ip_str);

    printf("[%s] Kết nối ESP32 mới từ %s:%u (slot %d)\n",
           tag, ip_str, (unsigned int)g_esp_clients[free_slot].peer_port, free_slot);
    fflush(stdout);
}

/*
 * HÀM: accept_ctrl_client
 * Mục đích: Chấp nhận kết nối nội bộ vào /run/ce224/ctrl.sock và XÁC THỰC DANH
 *           TÍNH TIẾN TRÌNH GỌI Ở TẦNG NHÂN LINUX bằng tùy chọn SO_PEERCRED.
 *
 * GIẢI THÍCH BẢO MẬT SO_PEERCRED:
 *   - Với Unix Domain Socket trên Linux, nhân hệ điều hành điền trực tiếp
 *     struct ucred (gồm pid, uid, gid thực của tiến trình đầu kia) qua
 *     getsockopt(SO_PEERCRED) — tiến trình khách KHÔNG THỂ giả mạo thông tin này.
 *   - Chính sách cho phép: chỉ chấp nhận root (uid == 0), tiến trình chạy cùng
 *     UID (my_uid) hoặc cùng nhóm GID (my_gid, VD nhóm `ce224` của HMI & Flask).
 *     Mọi người dùng lạ khác trên máy đều bị đóng kết nối tức thì.
 * Tham số:
 *   - listen_fd: Socket lắng nghe /run/ce224/ctrl.sock.
 * Trả về: Không có.
 */
static void accept_ctrl_client(int32_t listen_fd)
{
    int32_t        cfd = accept4(listen_fd, NULL, NULL, SOCK_CLOEXEC);
    struct ucred   cred;
    socklen_t      clen = (socklen_t)sizeof(cred);
    uid_t          my_uid = geteuid();
    gid_t          my_gid = getegid();
    size_t         i;

    if (cfd < 0) {
        return;
    }

    /* Hỏi nhân Linux thông tin định danh (PID/UID/GID) của tiến trình vừa connect() */
    if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &clen) != 0) {
        close(cfd);
        return;
    }
    /* Kiểm soát truy cập tối thiểu: chỉ root, cùng UID hoặc cùng GID dịch vụ mới được điều khiển bơm */
    if (cred.uid != 0 && cred.uid != my_uid && cred.gid != my_gid) {
        fprintf(stderr, "[CTRL-UNIX] Từ chối peer trái phép pid=%ld uid=%u gid=%u\n",
                (long)cred.pid, (unsigned int)cred.uid, (unsigned int)cred.gid);
        close(cfd);
        return;
    }

    /* Gắn kết nối hợp lệ vào khe trống đầu tiên trong hồ tĩnh g_ctrl_clients[] */
    set_nonblocking(cfd);
    for (i = 0U; i < MAX_CTRL_CLIENTS; i++) {
        if (g_ctrl_clients[i].fd < 0) {
            memset(&g_ctrl_clients[i], 0, sizeof(g_ctrl_clients[i]));
            g_ctrl_clients[i].fd         = cfd;
            g_ctrl_clients[i].peer_uid   = cred.uid;
            g_ctrl_clients[i].peer_pid   = cred.pid;
            g_ctrl_clients[i].last_rx_ms = monotonic_ms();
            return;
        }
    }
    /* Nếu cả 8 slot điều khiển đều bận -> đóng kết nối mới tránh rò rỉ fd */
    close(cfd);
}

/*
 * HÀM: push_json_to_all_esp32
 * Mục đích: Phát tức thì một chuỗi lệnh điều khiển JSON (SET_MODE / SET_MOTOR)
 *           tới TẤT CẢ thiết bị ESP32 đang giữ kết nối TCP hoạt động.
 * Tham số:
 *   - json_line: Chuỗi JSON hoàn chỉnh kết thúc bằng '\n'.
 * Trả về: Không có. Nếu socket nào trả lỗi cứng (khác EAGAIN/EWOULDBLOCK) thì
 *         lập tức đóng và giải phóng slot đó.
 */
static void push_json_to_all_esp32(const char *json_line)
{
    size_t len = strlen(json_line);
    size_t i;

    for (i = 0U; i < MAX_ESP_CLIENTS; i++) {
        if (g_esp_clients[i].fd >= 0) {
            /* MSG_NOSIGNAL ngăn nhận SIGPIPE nếu ESP32 đột ngột ngắt nguồn giữa lúc gửi */
            ssize_t sent = send(g_esp_clients[i].fd, json_line, len, MSG_NOSIGNAL);
            if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                printf("[TCP-ESP] Mất kết nối khi push tới %s:%u, đóng socket.\n",
                       g_esp_clients[i].peer_ip, (unsigned int)g_esp_clients[i].peer_port);
                close_esp_client(&g_esp_clients[i]);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Business Logic: UDP Discovery, ESP32 Telemetry & Direct Control    */
/* (Nghiệp vụ cốt lõi: Tự dò tìm IP LAN, Xử lý Telemetry & Điều khiển)*/
/* ------------------------------------------------------------------ */

/*
 * HÀM: handle_udp_discovery
 * Mục đích: Xử lý giao thức dò tìm Gateway tự động trên mạng LAN qua UDP 5000.
 *           Khi ESP32 khởi động và chưa biết IP động của Orange Pi, ESP32 phát
 *           quảng bá (broadcast) chuỗi "HELLO_RX" lên cổng 5000. Hàm này lập
 *           tức trả unicast "HELLO_ACK" về đúng địa chỉ nguồn (src) để ESP32
 *           học được IP của Orange Pi rồi mở kết nối TCP vào cổng 5007.
 * Tham số:
 *   - udp_fd: Socket UDP đang lắng nghe cổng 5000.
 * Trả về: Không có.
 */
static void handle_udp_discovery(int32_t udp_fd)
{
    char               buf[128];
    struct sockaddr_in src;
    socklen_t          slen = (socklen_t)sizeof(src);
    /* Chừa 1 byte cuối (sizeof(buf) - 1U) để gắn ký tự kết thúc chuỗi '\0' an toàn */
    ssize_t            n    = recvfrom(udp_fd, buf, sizeof(buf) - 1U, 0,
                                       (struct sockaddr *)&src, &slen);

    if (n <= 0) {
        return;
    }
    buf[(size_t)n] = '\0';
    /* Cắt bỏ ký tự xuống dòng hoặc khoảng trắng thừa ở cuối gói tin UDP */
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) {
        buf[--n] = '\0';
    }

    /* Đúng thông điệp bắt tay khám phá -> phản hồi ngay "HELLO_ACK" về đúng IP:port của ESP32 */
    if (strcmp(buf, "HELLO_RX") == 0) {
        static const char ack[] = "HELLO_ACK";
        char ip_str[INET_ADDRSTRLEN] = "";
        (void)inet_ntop(AF_INET, &src.sin_addr, ip_str, sizeof(ip_str));
        /* sizeof(ack) - 1U để gửi đúng 9 ký tự, không gửi byte '\0' */
        (void)sendto(udp_fd, ack, sizeof(ack) - 1U, MSG_NOSIGNAL,
                     (const struct sockaddr *)&src, slen);
        printf("[UDP-5000] Discovery HELLO_RX từ %s:%u -> HELLO_ACK\n",
               ip_str, (unsigned int)ntohs(src.sin_port));
        fflush(stdout);
    }
}

/*
 * HÀM: handle_esp_json_frame
 * Mục đích: Xử lý trọn vẹn MỘT khung JSON telemetry đã được tách sạch từ luồng
 *           TCP của ESP32 theo chuỗi xử lý 6 bước chuẩn công nghiệp:
 *             Bước 1: Phân tích cú pháp JSON bằng jsmn (zero-alloc), hỗ trợ cả
 *                     cấu trúc phẳng lẫn lồng trong đối tượng "sensors": {...}.
 *             Bước 2: Xác thực chữ ký mật mã HMAC-SHA256 (nếu đã nạp PSK) theo
 *                     chính sách AUTH_MODE_COMPAT hoặc AUTH_MODE_STRICT.
 *             Bước 3: Kiểm định tính hợp lệ vật lý cảm biến (sensor_diag.c:
 *                     NaN/Inf, vượt biên DHT22, tuột/chập dây cảm biến đất).
 *             Bước 4: Đồng bộ trạng thái bơm theo chế độ AUTO (phản ánh báo cáo
 *                     từ ESP32) hoặc MANUAL (giữ nguyên lệnh người dùng).
 *             Bước 5: Cập nhật g_state -> công bố C11 Atomic SHM + tmpfs JSON
 *                     + đánh thức HMI (< 0.1 ms) + đẩy log bất đồng bộ sang SQLite.
 *             Bước 6: Gửi JSON phản hồi lại ESP32 kèm tham số Fail-Safe Dead-Man
 *                     Switch (max_pump_sec = 60s, heartbeat_timeout_sec = 15s).
 * Tham số:
 *   - cli : Con trỏ tới slot kết nối TCP của ESP32 vừa gửi khung tin.
 *   - json: Chuỗi 1 đối tượng JSON hoàn chỉnh kết thúc '\0'.
 * Trả về: Không có.
 */
static void handle_esp_json_frame(tcp_client_t *cli, const char *json)
{
    jsmn_parser           parser;
    jsmntok_t             toks[JSON_MAX_TOKENS]; /* Mảng tĩnh 64 token trên stack (zero-alloc) */
    int32_t               ntoks;
    int32_t               sensor_obj;
    /* Khởi tạo giá trị mặc định từ trạng thái gần nhất (nếu gói chỉ cập nhật một phần) */
    float                 temp = g_state.temperature;
    float                 hum  = g_state.air_humidity;
    float                 soil = g_state.soil_humidity;
    bool                  has_t;
    bool                  has_h;
    bool                  has_s;
    int64_t               esp_pump_val = -1;
    int64_t               persist_flag = -1;
    int64_t               esp_ts_val   = 0;
    char                  device_id[36] = "esp32";
    char                  hmac_hex[80]  = "";
    bool                  has_hmac;
    ce224_sensor_sample_t sample;
    ce224_diag_result_t   diag;
    uint32_t              prev_motor = g_state.motor_state; /* Lưu lại để phát hiện sự kiện bơm đổi trạng thái */
    uint32_t              out_pump;
    char                  ts_iso[32];
    bool                  clock_ok;
    char                  out_msg[128];
    char                  esc_msg[256];
    char                  resp_buf[512];
    char                  db_pkt[512];

    /* Bước 1a: Tách token JSON bằng jsmn; bắt buộc phần tử gốc (toks[0]) phải là JSMN_OBJECT */
    jsmn_init(&parser);
    ntoks = jsmn_parse(&parser, json, strlen(json), toks, JSON_MAX_TOKENS);
    if (ntoks < 1 || toks[0].type != JSMN_OBJECT) {
        static const char bad_json[] =
            "{\"status\":\"error\",\"msg\":\"Malformed JSON\"}\n";
        (void)send(cli->fd, bad_json, sizeof(bad_json) - 1U, MSG_NOSIGNAL);
        return;
    }

    /* Bước 1b: Hỗ trợ linh hoạt cả JSON phẳng ở root (0) lẫn dạng lồng trong "sensors": {...} */
    sensor_obj = jsmn_find_in_object(json, toks, ntoks, 0, "sensors");
    if (sensor_obj < 0 || toks[sensor_obj].type != JSMN_OBJECT) {
        sensor_obj = 0; /* Không có object con "sensors" -> tìm thẳng ở root object (index 0) */
    }

    /* Đọc 3 thông số cảm biến với nhiều tên khóa tương thích (firmware mới & firmware cũ) */
    has_t = jsmn_get_float(json, toks, ntoks, sensor_obj, "temperature", &temp) ||
            jsmn_get_float(json, toks, ntoks, sensor_obj, "temp", &temp);
    has_h = jsmn_get_float(json, toks, ntoks, sensor_obj, "air_humidity", &hum) ||
            jsmn_get_float(json, toks, ntoks, sensor_obj, "humidity", &hum) ||
            jsmn_get_float(json, toks, ntoks, sensor_obj, "hum", &hum);
    has_s = jsmn_get_float(json, toks, ntoks, sensor_obj, "soil_humidity", &soil) ||
            jsmn_get_float(json, toks, ntoks, sensor_obj, "soil_moisture", &soil) ||
            jsmn_get_float(json, toks, ntoks, sensor_obj, "soil", &soil);

    /* Nếu gói JSON không chứa bất kỳ trường cảm biến nào -> từ chối và báo lỗi về ESP32 */
    if (!has_t && !has_h && !has_s) {
        static const char err_resp[] =
            "{\"pump\":0,\"mode\":\"MANUAL\",\"sensor_ok\":0,\"interval\":2,\"msg\":\"Missing sensor fields\"}\n";
        (void)send(cli->fd, err_resp, sizeof(err_resp) - 1U, MSG_NOSIGNAL);
        return;
    }

    /* Trích xuất siêu dữ liệu định danh thiết bị, timestamp và chữ ký HMAC (nếu có) ở cấp root */
    (void)jsmn_get_str(json, toks, ntoks, 0, "device", device_id, sizeof(device_id));
    (void)jsmn_get_i64(json, toks, ntoks, 0, "timestamp", &esp_ts_val);
    has_hmac = jsmn_get_str(json, toks, ntoks, 0, "hmac", hmac_hex, sizeof(hmac_hex));

    /*
     * Bước 2: Kiểm tra xác thực mật mã HMAC-SHA256 (chỉ chạy khi server đã nạp PSK):
     *   - Nếu gói có trường "hmac": LUÔN bắt buộc chữ ký đúng (kể cả ở chế độ compat).
     *   - Nếu gói KHÔNG có "hmac" và đang ở AUTH_MODE_STRICT: chặn đứng gói tin.
     *   - Nếu gói KHÔNG có "hmac" và đang ở AUTH_MODE_COMPAT: cho qua để tương thích
     *     firmware cũ nhưng in đúng 1 dòng cảnh báo cho mỗi phiên kết nối TCP.
     */
    if (g_psk_len > 0U) {
        if (has_hmac) {
            if (!ce224_verify_sensor_hmac(g_psk, g_psk_len, device_id,
                                          temp, hum, soil, esp_ts_val, hmac_hex)) {
                static const char auth_err[] =
                    "{\"status\":\"error\",\"msg\":\"Invalid HMAC signature\"}\n";
                fprintf(stderr, "[TCP-AUTH] Sai chữ ký HMAC từ %s:%u (device=%s)\n",
                        cli->peer_ip, (unsigned int)cli->peer_port, device_id);
                (void)send(cli->fd, auth_err, sizeof(auth_err) - 1U, MSG_NOSIGNAL);
                return;
            }
        } else if (g_auth_mode == AUTH_MODE_STRICT) {
            static const char req_err[] =
                "{\"status\":\"error\",\"msg\":\"HMAC authentication required\"}\n";
            fprintf(stderr, "[TCP-AUTH] Từ chối gói không có HMAC (strict) từ %s:%u\n",
                    cli->peer_ip, (unsigned int)cli->peer_port);
            (void)send(cli->fd, req_err, sizeof(req_err) - 1U, MSG_NOSIGNAL);
            return;
        } else if (!cli->warned_unsigned) {
            cli->warned_unsigned = true;
            printf("[TCP-AUTH] Cảnh báo (compat): %s:%u gửi telemetry chưa gắn HMAC.\n",
                   cli->peer_ip, (unsigned int)cli->peer_port);
            fflush(stdout);
        }
    }

    /* Bước 3: Chạy kiểm định tính hợp lệ vật lý cảm biến (sensor_diag.c) */
    sample.temperature   = temp;
    sample.air_humidity  = hum;
    sample.soil_humidity = soil;
    diag = ce224_validate_sensor(&sample);

    /*
     * Bước 4: Phối hợp chế độ AUTO / MANUAL theo kiến trúc CE224 v2:
     *   - AUTO (auto_mode == 1): ESP32 tự quyết định bật/tắt bơm cục bộ theo ngưỡng
     *     đất để an toàn khi mất Wi-Fi; Orange Pi chỉ tiếp nhận & phản ánh trạng thái
     *     bơm thực tế ESP32 gửi lên (qua khóa "pump" hoặc "motor_state") lên LCD/Flask.
     *   - MANUAL (auto_mode == 0): Orange Pi làm chủ lệnh bơm do người dùng bấm trên
     *     LCD/Web và liên tục nhắc lại trạng thái đó trong gói phản hồi về ESP32.
     */
    if (g_state.auto_mode != 0U) {
        if (jsmn_get_i64(json, toks, ntoks, 0, "pump", &esp_pump_val) ||
            jsmn_get_i64(json, toks, ntoks, 0, "motor_state", &esp_pump_val)) {
            g_state.motor_state = (esp_pump_val != 0) ? 1U : 0U;
        }
        out_pump = g_state.motor_state;
        if (diag.valid) {
            (void)snprintf(out_msg, sizeof(out_msg),
                           "AUTO mode active on ESP32.");
        } else {
            (void)snprintf(out_msg, sizeof(out_msg),
                           "AUTO warning: %.31s", diag.reason);
        }
    } else {
        out_pump = g_state.motor_state;
        (void)snprintf(out_msg, sizeof(out_msg),
                       "Manual mode: pump %s by user.", out_pump ? "ON" : "OFF");
    }

    /* Lấy chuỗi thời gian ISO-8601 hiện tại và kiểm tra trạng thái đồng bộ NTP */
    clock_ok = format_iso_now(ts_iso, sizeof(ts_iso));

    /* Bước 5a: Cập nhật toàn bộ trạng thái nguồn sự thật duy nhất (g_state) */
    g_state.magic           = CE224_SHM_MAGIC;
    g_state.version         = CE224_SHM_VERSION;
    g_state.temperature     = temp;
    g_state.air_humidity    = hum;
    g_state.soil_humidity   = soil;
    g_state.face_state      = (uint32_t)diag.face_state;
    g_state.sensor_epoch_ms = wall_epoch_ms(); /* Thời gian lịch cho hiển thị / SQLite */
    g_state.sensor_mono_ms  = monotonic_ms();  /* Thời gian đơn điệu cho giám sát stale > 15s */
    g_state.esp_rx_count++;                    /* Tăng bộ đếm gói hợp lệ đã nhận từ ESP32 */
    g_state.fault_code      = (uint32_t)diag.fault_code;
    /* Lắp ghép mặt nạ cờ bitmask trạng thái kết nối + cảm biến + đồng hồ NTP */
    g_state.sensor_flags    = CE224_FLAG_ESP_CONNECTED |
                              (diag.valid ? CE224_FLAG_SENSOR_VALID : CE224_FLAG_SENSOR_FAULT) |
                              (clock_ok ? CE224_FLAG_CLOCK_VALID : 0U);
    (void)snprintf(g_state.timestamp_str, sizeof(g_state.timestamp_str), "%.23s", ts_iso);
    (void)snprintf(g_state.status_text, sizeof(g_state.status_text), "%.31s", diag.reason);
    /* Xóa cờ offline vì vừa nhận được gói tin sống mới từ ESP32 */
    g_offline_marked = false;

    /* Bước 5b: Công bố tức thời (< 0.1 ms) lên SHM C11 Atomic + tmpfs JSON + đánh thức HMI */
    shm_publish_state();
    publish_live_state_tmpfs();
    notify_hmi_dgram("SENSOR_UPD");

    /*
     * Bước 5c: Đẩy sự kiện bất đồng bộ sang Database_manager.py (/run/ce224/db.sock).
     * Chỉ ghi vào cơ sở dữ liệu lịch sử khi cảm biến ĐẠT kiểm định vật lý (diag.valid)
     * để không làm ô nhiễm biểu đồ SQLite bằng các mẫu NaN hoặc dữ liệu tuột dây!
     */
    if (diag.valid) {
        bool pump_changed = (g_state.motor_state != prev_motor);
        (void)jsmn_get_i64(json, toks, ntoks, 0, "persist", &persist_flag);
        if (persist_flag >= 0) {
            /* Gói có cờ "persist" tường minh (VD: yêu cầu lưu ngay hoặc chỉ cập nhật) */
            (void)snprintf(
                db_pkt, sizeof(db_pkt),
                "{\"action\":\"sensor_live\",\"temperature\":%.2f,\"air_humidity\":%.2f,"
                "\"soil_humidity\":%.2f,\"face_state\":%u,\"motor_state\":%u,\"auto_mode\":%u,"
                "\"pump_changed\":%s,\"persist\":%s,\"timestamp\":\"%.31s\",\"source\":\"TCP\"}\n",
                (double)temp, (double)hum, (double)soil,
                g_state.face_state, g_state.motor_state, g_state.auto_mode,
                pump_changed ? "true" : "false",
                (persist_flag > 0) ? "true" : "false", ts_iso);
        } else {
            /* Gói định kỳ thông thường: để Database_manager.py tự quyết định chu kỳ lưu 5 phút */
            (void)snprintf(
                db_pkt, sizeof(db_pkt),
                "{\"action\":\"sensor_live\",\"temperature\":%.2f,\"air_humidity\":%.2f,"
                "\"soil_humidity\":%.2f,\"face_state\":%u,\"motor_state\":%u,\"auto_mode\":%u,"
                "\"pump_changed\":%s,\"timestamp\":\"%.31s\",\"source\":\"TCP\"}\n",
                (double)temp, (double)hum, (double)soil,
                g_state.face_state, g_state.motor_state, g_state.auto_mode,
                pump_changed ? "true" : "false", ts_iso);
        }
        send_db_event_async(db_pkt);
    }

    /*
     * Bước 6: Gửi phản hồi JSON về ESP32 kèm tham số Fail-Safe (Dead-Man Switch):
     *   - max_pump_sec (60s): trần thời gian chạy bơm liên tục chống ngập úng / cháy bơm.
     *   - heartbeat_timeout_sec (15s): nếu ESP32 không nhận phản hồi sau 15s sẽ tự về an toàn.
     */
    json_escape_str(out_msg, esc_msg, sizeof(esc_msg));
    (void)snprintf(
        resp_buf, sizeof(resp_buf),
        "{\"pump\":%u,\"mode\":\"%s\",\"auto_mode\":%u,\"sensor_ok\":%u,"
        "\"max_pump_sec\":%u,\"heartbeat_timeout_sec\":%u,"
        "\"interval\":%u,\"face\":%u,\"msg\":\"%.200s\"}\n",
        out_pump, g_state.auto_mode ? "AUTO" : "MANUAL", g_state.auto_mode,
        diag.valid ? 1U : 0U,
        FAILSAFE_MAX_PUMP_SEC, FAILSAFE_HB_TIMEOUT_SEC,
        DEFAULT_TELEMETRY_INT_S, g_state.face_state, esc_msg);

    (void)send(cli->fd, resp_buf, strlen(resp_buf), MSG_NOSIGNAL);

    printf("[TCP-ESP %s] T=%.1fC H=%.1f%% S=%.1f%% (%s) -> Mode=%s Pump=%u Face=%u\n",
           cli->peer_ip, (double)temp, (double)hum, (double)soil,
           diag.valid ? "OK" : diag.reason,
           g_state.auto_mode ? "AUTO" : "MANUAL", out_pump, g_state.face_state);
    fflush(stdout);
}

/*
 * HÀM: handle_ctrl_json_frame
 * Mục đích: Xử lý trực tiếp các lệnh trên Mặt phẳng Điều khiển An toàn
 *           (/run/ce224/ctrl.sock, SOCK_STREAM) đến từ ce224_hmi hoặc Web Flask.
 *           Độ trễ phản hồi < 10 ms và HOÀN TOÀN ĐỘC LẬP với tiến trình Python
 *           Database_manager.py (nếu DB treo/chết, nút tắt bơm vẫn chạy 100%).
 * Các lệnh hỗ trợ (trường "cmd"):
 *   1. "SET_MODE" : Đổi chế độ AUTO / MANUAL -> cập nhật SHM + push ngay xuống
 *                   ESP32 + trả ACK + đẩy log mode_event sang DB.
 *   2. "SET_MOTOR": Bật/tắt bơm thủ công (mặc định ép về MANUAL nếu không chỉ
 *                   định auto_mode) -> cập nhật SHM + push ngay xuống ESP32 +
 *                   trả ACK + đẩy watering_log (pump_event) sang DB.
 *   3. "GET_STATE": Trả ảnh chụp tức thời của toàn bộ trạng thái cảm biến & bơm.
 *   4. "PING"     : Trả "PONG" phục vụ kiểm tra sức khỏe (health-check).
 * Tham số:
 *   - cli : Con trỏ tới slot client điều khiển (đã xác thực SO_PEERCRED).
 *   - json: Khung lệnh JSON hoàn chỉnh kết thúc '\0'.
 * Trả về: Không có.
 */
static void handle_ctrl_json_frame(ctrl_client_t *cli, const char *json)
{
    jsmn_parser parser;
    jsmntok_t   toks[JSON_MAX_TOKENS];
    int32_t     ntoks;
    char        cmd_name[32] = "";
    char        source[24]   = "HMI"; /* Nguồn phát lệnh mặc định ("HMI" hoặc "WEB") để ghi nhật ký */
    int64_t     auto_val     = -1;
    int64_t     motor_val    = -1;
    char        ts_iso[32];
    char        push_buf[320];
    char        ack_buf[320];
    char        db_pkt[320];

    /* Phân tích JSON lệnh điều khiển bằng jsmn; bắt buộc là object có khóa "cmd" */
    jsmn_init(&parser);
    ntoks = jsmn_parse(&parser, json, strlen(json), toks, JSON_MAX_TOKENS);
    if (ntoks < 1 || toks[0].type != JSMN_OBJECT ||
        !jsmn_get_str(json, toks, ntoks, 0, "cmd", cmd_name, sizeof(cmd_name))) {
        static const char nack[] = "{\"status\":\"error\",\"msg\":\"Invalid ctrl JSON\"}\n";
        (void)send(cli->fd, nack, sizeof(nack) - 1U, MSG_NOSIGNAL);
        return;
    }
    (void)jsmn_get_str(json, toks, ntoks, 0, "source", source, sizeof(source));
    (void)format_iso_now(ts_iso, sizeof(ts_iso));

    /* ---- Lệnh 1: SET_MODE (chuyển chế độ vận hành AUTO <-> MANUAL) ---- */
    if (strcmp(cmd_name, "SET_MODE") == 0) {
        if (jsmn_get_i64(json, toks, ntoks, 0, "auto_mode", &auto_val)) {
            g_state.auto_mode = (auto_val != 0) ? 1U : 0U;
        }
        /* Công bố ngay trạng thái mới lên SHM, tmpfs và báo HMI vẽ lại giao diện */
        shm_publish_state();
        publish_live_state_tmpfs();
        notify_hmi_dgram("SENSOR_UPD");

        /* Đẩy lệnh tức thì xuống toàn bộ ESP32 đang kết nối mà không chờ kỳ telemetry 2s */
        (void)snprintf(
            push_buf, sizeof(push_buf),
            "{\"cmd\":\"SET_MODE\",\"mode\":\"%s\",\"auto_mode\":%u,\"pump\":%u,"
            "\"max_pump_sec\":%u,\"heartbeat_timeout_sec\":%u,"
            "\"interval\":%u,\"msg\":\"Mode changed to %s\"}\n",
            g_state.auto_mode ? "AUTO" : "MANUAL", g_state.auto_mode, g_state.motor_state,
            FAILSAFE_MAX_PUMP_SEC, FAILSAFE_HB_TIMEOUT_SEC, DEFAULT_TELEMETRY_INT_S,
            g_state.auto_mode ? "AUTO" : "MANUAL");
        push_json_to_all_esp32(push_buf);

        /* Trả gói xác nhận ACK về ngay cho HMI / Flask */
        (void)snprintf(
            ack_buf, sizeof(ack_buf),
            "{\"status\":\"ok\",\"cmd\":\"SET_MODE\",\"auto_mode\":%u,\"motor_state\":%u,"
            "\"esp_connected\":%s}\n",
            g_state.auto_mode, g_state.motor_state,
            has_active_esp_client() ? "true" : "false");
        (void)send(cli->fd, ack_buf, strlen(ack_buf), MSG_NOSIGNAL);

        /* Ghi log sự kiện đổi chế độ bất đồng bộ sang Database_manager.py (sau khi đã trả ACK) */
        (void)snprintf(
            db_pkt, sizeof(db_pkt),
            "{\"action\":\"mode_event\",\"auto_mode\":%u,\"motor_state\":%u,"
            "\"source\":\"%.20s\",\"timestamp\":\"%.31s\"}\n",
            g_state.auto_mode, g_state.motor_state, source, ts_iso);
        send_db_event_async(db_pkt);

        printf("[CTRL-UNIX pid=%ld src=%s] SET_MODE -> %s (ACK + pushed to ESP32)\n",
               (long)cli->peer_pid, source, g_state.auto_mode ? "AUTO" : "MANUAL");
        fflush(stdout);

    /* ---- Lệnh 2: SET_MOTOR (bật/tắt máy bơm thủ công) ---- */
    } else if (strcmp(cmd_name, "SET_MOTOR") == 0) {
        if (jsmn_get_i64(json, toks, ntoks, 0, "auto_mode", &auto_val)) {
            g_state.auto_mode = (auto_val != 0) ? 1U : 0U;
        } else {
            /* Quy tắc an toàn: người dùng bấm bật/tắt bơm thủ công luôn chuyển về MANUAL để tránh AUTO ghi đè */
            g_state.auto_mode = 0U;
        }
        /* Hỗ trợ cả khóa "motor_state" lẫn tên ngắn "state" */
        if (jsmn_get_i64(json, toks, ntoks, 0, "motor_state", &motor_val) ||
            jsmn_get_i64(json, toks, ntoks, 0, "state", &motor_val)) {
            g_state.motor_state = (motor_val != 0) ? 1U : 0U;
        }

        /* Công bố tức thời ra SHM + tmpfs + đánh thức HMI */
        shm_publish_state();
        publish_live_state_tmpfs();
        notify_hmi_dgram("SENSOR_UPD");

        /* Đẩy lệnh bật/tắt bơm xuống ESP32 ngay lập tức */
        (void)snprintf(
            push_buf, sizeof(push_buf),
            "{\"cmd\":\"SET_MOTOR\",\"pump\":%u,\"mode\":\"%s\",\"auto_mode\":%u,"
            "\"max_pump_sec\":%u,\"heartbeat_timeout_sec\":%u,"
            "\"interval\":%u,\"msg\":\"Manual pump %s from %.20s\"}\n",
            g_state.motor_state, g_state.auto_mode ? "AUTO" : "MANUAL", g_state.auto_mode,
            FAILSAFE_MAX_PUMP_SEC, FAILSAFE_HB_TIMEOUT_SEC, DEFAULT_TELEMETRY_INT_S,
            g_state.motor_state ? "ON" : "OFF", source);
        push_json_to_all_esp32(push_buf);

        /* Trả ACK tức thì về tiến trình điều khiển (HMI / Web Flask) */
        (void)snprintf(
            ack_buf, sizeof(ack_buf),
            "{\"status\":\"ok\",\"cmd\":\"SET_MOTOR\",\"auto_mode\":%u,\"motor_state\":%u,"
            "\"esp_connected\":%s}\n",
            g_state.auto_mode, g_state.motor_state,
            has_active_esp_client() ? "true" : "false");
        (void)send(cli->fd, ack_buf, strlen(ack_buf), MSG_NOSIGNAL);

        /* Ghi nhật ký tưới (watering_log) bất đồng bộ sang Database_manager.py */
        (void)snprintf(
            db_pkt, sizeof(db_pkt),
            "{\"action\":\"pump_event\",\"motor_state\":%u,\"auto_mode\":%u,"
            "\"soil_humidity\":%.2f,\"source\":\"%.20s\",\"timestamp\":\"%.31s\"}\n",
            g_state.motor_state, g_state.auto_mode,
            (double)g_state.soil_humidity, source, ts_iso);
        send_db_event_async(db_pkt);

        printf("[CTRL-UNIX pid=%ld src=%s] SET_MOTOR -> pump=%u mode=%s (ACK + pushed to ESP32)\n",
               (long)cli->peer_pid, source, g_state.motor_state,
               g_state.auto_mode ? "AUTO" : "MANUAL");
        fflush(stdout);

    /* ---- Lệnh 3: GET_STATE (đọc nhanh toàn bộ trạng thái hiện tại qua ctrl.sock) ---- */
    } else if (strcmp(cmd_name, "GET_STATE") == 0) {
        (void)snprintf(
            ack_buf, sizeof(ack_buf),
            "{\"status\":\"ok\",\"temperature\":%.2f,\"air_humidity\":%.2f,"
            "\"soil_humidity\":%.2f,\"face_state\":%u,\"motor_state\":%u,"
            "\"auto_mode\":%u,\"sensor_flags\":%u,\"fault_code\":%u,"
            "\"esp_connected\":%s}\n",
            (double)g_state.temperature, (double)g_state.air_humidity,
            (double)g_state.soil_humidity, g_state.face_state,
            g_state.motor_state, g_state.auto_mode,
            g_state.sensor_flags, g_state.fault_code,
            ((g_state.sensor_flags & CE224_FLAG_ESP_CONNECTED) != 0U) ? "true" : "false");
        (void)send(cli->fd, ack_buf, strlen(ack_buf), MSG_NOSIGNAL);

    /* ---- Lệnh 4: PING (kiểm tra kết nối ctrl.sock còn sống) ---- */
    } else if (strcmp(cmd_name, "PING") == 0) {
        static const char pong[] = "{\"status\":\"ok\",\"msg\":\"PONG\"}\n";
        (void)send(cli->fd, pong, sizeof(pong) - 1U, MSG_NOSIGNAL);

    /* ---- Lệnh không hợp lệ / không được hỗ trợ -> trả NACK lỗi ---- */
    } else {
        static const char unk[] = "{\"status\":\"error\",\"msg\":\"Unknown ctrl command\"}\n";
        (void)send(cli->fd, unk, sizeof(unk) - 1U, MSG_NOSIGNAL);
    }
}

/* ------------------------------------------------------------------ */
/* Stream Framing & Periodic Timeout / Stale-ESP32 Sweeper            */
/* (Tách khung JSON trên luồng TCP & Bộ quét dọn Timeout / Mất sóng)  */
/* ------------------------------------------------------------------ */

/*
 * HÀM: extract_next_frame_buf
 * Mục đích: Tách ĐÚNG MỘT khung đối tượng JSON hoàn chỉnh `{ ... }` ra khỏi bộ
 *           đệm luồng byte liên tục `rx_buf` (TCP Stream Framing).
 *
 * TẠI SAO PHẢI CÓ HÀM FRAMING NÀY TRÊN TCP?
 *   - TCP là giao thức luồng byte (byte stream), KHÔNG có ranh giới gói tin:
 *       + Một gói JSON có thể bị chia làm 2-3 lần recv() (TCP fragmentation).
 *       + Hoặc 2-3 gói JSON liên tiếp có thể dính liền vào nhau trong 1 lần recv()
 *         (TCP coalescing / Nagle's algorithm).
 *   - Hàm này dùng máy trạng thái đếm độ sâu ngoặc nhọn `depth` (có nhận biết
 *     trạng thái nằm trong chuỗi `"..."` và ký tự escape `\` để không đếm nhầm
 *     dấu `{` hay `}` nằm bên trong một chuỗi văn bản!):
 *       + Bỏ qua rác / khoảng trắng / dòng hỏng trước dấu `{` đầu tiên.
 *       + Khi `depth` mở từ 1 rồi giảm về đúng 0 -> sao chép khung hoàn chỉnh
 *         vào `out`, dồn các byte còn dư về đầu `rx_buf` bằng `memmove()`.
 *       + Nếu bộ đệm đầy cứng (RX_BUF_CAP - 1) mà vẫn chưa thấy khung hợp lệ ->
 *         xóa trắng `rx_len = 0` để chống tắc nghẽn do dữ liệu rác vô tận.
 * Tham số:
 *   - rx_buf : Bộ đệm tích lũy byte nhận của client (bị dịch chuyển khi cắt khung).
 *   - rx_len : Con trỏ tới độ dài hiện tại trong rx_buf (được cập nhật sau khi cắt).
 *   - out    : Bộ đệm đầu ra nhận 1 khung JSON hoàn chỉnh kết thúc '\0'.
 *   - out_cap: Sức chứa của `out`.
 * Trả về: true nếu tách được 1 khung JSON trọn vẹn; false nếu cần chờ thêm byte.
 */
static bool extract_next_frame_buf(char *rx_buf, size_t *rx_len, char *out, size_t out_cap)
{
    size_t i;
    size_t start_obj = 0U;    /* Vị trí dấu '{' mở đầu của khung JSON đang quét */
    bool   found_obj = false; /* Đã tìm thấy dấu '{' mở đầu hay chưa */
    int    depth     = 0;     /* Độ sâu lồng nhau của ngoặc nhọn: '{' cộng 1, '}' trừ 1 */
    bool   in_str    = false; /* Cờ đang ở bên trong cặp dấu ngoặc kép "..." */
    bool   escape    = false; /* Cờ ký tự trước đó là '\' (ký tự kế tiếp không phải biên chuỗi) */

    for (i = 0U; i < *rx_len; i++) {
        char ch = rx_buf[i];
        /* Giai đoạn tìm dấu '{' mở đầu khung JSON */
        if (!found_obj) {
            if (ch == '{') {
                found_obj = true;
                start_obj = i;
                depth     = 1;
            } else if (ch == '\n' && i > 0U) {
                /* Nếu gặp dòng rác không chứa '{' kết thúc bằng '\n' -> loại bỏ sạch dòng rác đó */
                size_t rem = *rx_len - (i + 1U);
                if (rem > 0U) {
                    memmove(rx_buf, rx_buf + i + 1U, rem);
                }
                *rx_len = rem;
                return false;
            }
            continue;
        }

        /* Nếu ký tự ngay trước là '\' trong chuỗi: bỏ qua ký tự hiện tại (VD: '\"' hoặc '\\') */
        if (escape) {
            escape = false;
            continue;
        }
        /* Khi đang ở trong chuỗi JSON "...": chỉ quan tâm '\' và dấu '"' đóng chuỗi */
        if (in_str) {
            if (ch == '\\') {
                escape = true;
            } else if (ch == '"') {
                in_str = false;
            }
            continue;
        }

        /* Đang ở ngoài chuỗi: cập nhật trạng thái vào chuỗi hoặc tăng/giảm độ sâu ngoặc nhọn */
        if (ch == '"') {
            in_str = true;
        } else if (ch == '{') {
            depth++;
        } else if (ch == '}') {
            depth--;
            /* depth về đúng 0 -> đã ghép đủ cặp ngoặc của toàn bộ đối tượng JSON gốc! */
            if (depth == 0) {
                size_t flen = (i - start_obj) + 1U;
                size_t rem;
                if (flen >= out_cap) {
                    flen = out_cap - 1U; /* Cắt chặn an toàn không tràn mảng out */
                }
                memcpy(out, rx_buf + start_obj, flen);
                out[flen] = '\0';

                /* Dồn phần byte dư của gói tin tiếp theo (nếu có) về đầu rx_buf bằng memmove (an toàn khi chồng vùng nhớ) */
                rem = *rx_len - (i + 1U);
                if (rem > 0U) {
                    memmove(rx_buf, rx_buf + i + 1U, rem);
                }
                *rx_len = rem;
                return true;
            }
        }
    }

    /* Nếu bộ đệm đầy chạm ngưỡng mà vẫn không đóng được JSON -> xả bỏ tránh treo vĩnh viễn */
    if (*rx_len >= (RX_BUF_CAP - 1U)) {
        *rx_len = 0U;
    }
    return false;
}

/*
 * HÀM: process_esp_read
 * Mục đích: Đọc dữ liệu non-blocking từ 1 socket TCP ESP32 khi poll() báo sẵn
 *           sàng (POLLIN / POLLERR / POLLHUP), cập nhật mốc thời gian hoạt động
 *           `last_rx_ms`, rồi vòng lặp tách và xử lý tối đa MAX_FRAMES_PER_TICK
 *           (8) khung JSON mỗi lượt để bảo đảm công bằng CPU cho các kênh khác.
 * Tham số:
 *   - cli: Con trỏ tới slot ESP32 cần đọc.
 * Trả về: Không có.
 */
static void process_esp_read(tcp_client_t *cli)
{
    ssize_t  n;
    size_t   avail;
    uint32_t guard;
    char     frame[RX_BUF_CAP];

    /* Tính dung lượng trống còn lại trong bộ đệm rx_buf (chừa 1 byte cho '\0') */
    avail = (RX_BUF_CAP - 1U) - cli->rx_len;
    if (avail == 0U) {
        /* Bộ đệm đã kín chỗ -> đặt lại về 0 để nhận luồng dữ liệu mới */
        cli->rx_len = 0U;
        avail = RX_BUF_CAP - 1U;
    }

    /* Đọc nối tiếp dữ liệu vào cuối vùng đang có trong cli->rx_buf */
    n = recv(cli->fd, cli->rx_buf + cli->rx_len, avail, 0);
    if (n == 0) {
        /* recv() trả về 0 nghĩa là ESP32 đã chủ động đóng kết nối TCP gọn gàng (FIN) */
        printf("[TCP-ESP] %s:%u đã ngắt kết nối.\n",
               cli->peer_ip, (unsigned int)cli->peer_port);
        fflush(stdout);
        close_esp_client(cli);
        return;
    }
    if (n < 0) {
        /* EAGAIN / EWOULDBLOCK là bình thường trên socket O_NONBLOCK; mọi lỗi khác đóng socket */
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            close_esp_client(cli);
        }
        return;
    }

    /* Ghi nhận mốc thời gian nhận byte mới (reset đồng hồ idle timeout 30s) */
    cli->last_rx_ms = monotonic_ms();
    cli->rx_len += (size_t)n;
    cli->rx_buf[cli->rx_len] = '\0';

    /*
     * Vòng lặp có cận trên cố định (bounded loop <= MAX_FRAMES_PER_TICK = 8):
     * Nếu 1 ESP32 dồn liên tục nhiều gói, chỉ xử lý tối đa 8 khung mỗi nhịp poll()
     * để kênh điều khiển khẩn cấp ctrl.sock (nút tắt bơm LCD) không bao giờ bị đói CPU.
     */
    for (guard = 0U; guard < MAX_FRAMES_PER_TICK; guard++) {
        if (!extract_next_frame_buf(cli->rx_buf, &cli->rx_len, frame, sizeof(frame))) {
            break;
        }
        handle_esp_json_frame(cli, frame);
    }
}

/*
 * HÀM: process_ctrl_read
 * Mục đích: Đọc dữ liệu lệnh điều khiển non-blocking từ 1 client nội bộ trên
 *           /run/ce224/ctrl.sock (ce224_hmi hoặc Web Flask), tách từng khung
 *           JSON và chuyển vào handle_ctrl_json_frame().
 * Tham số:
 *   - cli: Con trỏ tới slot client điều khiển cần đọc.
 * Trả về: Không có.
 */
static void process_ctrl_read(ctrl_client_t *cli)
{
    ssize_t  n;
    size_t   avail;
    uint32_t guard;
    char     frame[RX_BUF_CAP];

    avail = (RX_BUF_CAP - 1U) - cli->rx_len;
    if (avail == 0U) {
        cli->rx_len = 0U;
        avail = RX_BUF_CAP - 1U;
    }

    n = recv(cli->fd, cli->rx_buf + cli->rx_len, avail, 0);
    if (n == 0) {
        /* Client HMI/Flask đã nhận xong ACK và đóng kết nối sạch sẽ */
        close_ctrl_client(cli);
        return;
    }
    if (n < 0) {
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            close_ctrl_client(cli);
        }
        return;
    }

    cli->last_rx_ms = monotonic_ms();
    cli->rx_len += (size_t)n;
    cli->rx_buf[cli->rx_len] = '\0';

    /* Tách và thực thi tối đa MAX_FRAMES_PER_TICK lệnh điều khiển trong một lượt poll() */
    for (guard = 0U; guard < MAX_FRAMES_PER_TICK; guard++) {
        if (!extract_next_frame_buf(cli->rx_buf, &cli->rx_len, frame, sizeof(frame))) {
            break;
        }
        handle_ctrl_json_frame(cli, frame);
    }
}

/*
 * HÀM: sweep_idle_and_stale
 * Mục đích: Quét định kỳ mỗi 1 giây để thực hiện 3 nhiệm vụ vệ sinh & an toàn:
 *             1. Đóng các kết nối TCP ESP32 im lặng >= 30 giây (ESP_IDLE_TIMEOUT_MS):
 *                ngăn chặn kết nối "thây ma" (zombie) và tấn công Slowloris chiếm
 *                hết 8 slot của Gateway.
 *             2. Đóng các kết nối ctrl.sock im lặng >= 5 giây (CTRL_IDLE_TIMEOUT_MS).
 *             3. Giám sát mất tín hiệu ESP32 quá 15 giây (CE224_ESP_STALE_MS) bằng
 *                đồng hồ đơn điệu CLOCK_MONOTONIC (miễn nhiễm bước nhảy giờ NTP):
 *                nếu từng nhận gói (esp_rx_count > 0) mà > 15s không thấy gói mới
 *                thì lập tức bật cờ lỗi OFFLINE + mặt FACE_FAULT lên SHM, tmpfs và
 *                đánh thức HMI hiện cảnh báo đỏ "MAT KET NOI ESP32".
 * Tham số:
 *   - now_ms: Thời gian đơn điệu hiện tại (CLOCK_MONOTONIC tính theo ms).
 * Trả về: Không có.
 */
static void sweep_idle_and_stale(uint64_t now_ms)
{
    size_t i;

    /* 1. Quét dọn các kết nối TCP ESP32 quá hạn im lặng 30 giây */
    for (i = 0U; i < MAX_ESP_CLIENTS; i++) {
        if (g_esp_clients[i].fd >= 0 &&
            (now_ms - g_esp_clients[i].last_rx_ms) >= ESP_IDLE_TIMEOUT_MS) {
            printf("[TCP-ESP] Idle timeout (%llus) -> đóng %s:%u (chống Slowloris)\n",
                   (unsigned long long)(ESP_IDLE_TIMEOUT_MS / 1000ULL),
                   g_esp_clients[i].peer_ip, (unsigned int)g_esp_clients[i].peer_port);
            fflush(stdout);
            close_esp_client(&g_esp_clients[i]);
        }
    }

    /* 2. Quét dọn các kết nối Unix ctrl.sock bị treo quá 5 giây */
    for (i = 0U; i < MAX_CTRL_CLIENTS; i++) {
        if (g_ctrl_clients[i].fd >= 0 &&
            (now_ms - g_ctrl_clients[i].last_rx_ms) >= CTRL_IDLE_TIMEOUT_MS) {
            close_ctrl_client(&g_ctrl_clients[i]);
        }
    }

    /*
     * 3. Phát hiện mất tín hiệu ESP32 quá 15 giây (dùng CLOCK_MONOTONIC chống nhảy NTP).
     *    Biến g_offline_marked bảo đảm khối này chỉ chạy ĐÚNG 1 LẦN khi chuyển từ
     *    ONLINE -> OFFLINE, tránh ghi SHM/tmpfs lặp lại mỗi giây không cần thiết.
     */
    if (g_state.esp_rx_count > 0U && !g_offline_marked &&
        (now_ms - g_state.sensor_mono_ms) > CE224_ESP_STALE_MS) {
        g_offline_marked = true;
        g_state.sensor_flags &= ~CE224_FLAG_ESP_CONNECTED; /* Tắt cờ đang kết nối */
        g_state.sensor_flags |= CE224_FLAG_SENSOR_FAULT;   /* Bật cờ cảnh báo lỗi */
        g_state.fault_code    = (uint32_t)CE224_FAULT_ESP_OFFLINE;
        g_state.face_state    = (uint32_t)FACE_FAULT;      /* Đổi biểu cảm LCD sang mặt lỗi đỏ */
        (void)snprintf(g_state.status_text, sizeof(g_state.status_text), "MAT KET NOI ESP32");
        shm_publish_state();
        publish_live_state_tmpfs();
        notify_hmi_dgram("SENSOR_UPD");
        printf("[SAFETY] Mất tín hiệu ESP32 quá %llus -> báo OFFLINE lên HMI/Flask.\n",
               (unsigned long long)(CE224_ESP_STALE_MS / 1000ULL));
        fflush(stdout);
    }
}

/* ------------------------------------------------------------------ */
/* Main Event Loop (Vòng lặp sự kiện chính đơn luồng poll())          */
/* ------------------------------------------------------------------ */

/*
 * HÀM: print_usage
 * Mục đích: In hướng dẫn sử dụng các tùy chọn dòng lệnh của ce224_tcp_server.
 * Tham số:
 *   - prog: Tên tệp thực thi (argv[0]).
 * Trả về: Không có.
 */
static void print_usage(const char *prog)
{
    printf("Sử dụng: %s [tùy chọn]\n"
           "  --auth-mode <compat|strict>  Chế độ xác thực HMAC TCP (mặc định: compat)\n"
           "  --psk-file <path>            File khóa bí mật PSK (mặc định: %s)\n"
           "  --help                       Hiển thị trợ giúp\n",
           prog, DEFAULT_PSK_PATH);
}

/*
 * HÀM: main
 * Mục đích: Điểm vào chương trình của dịch vụ ce224_tcp_server.
 * Vòng đời 4 giai đoạn:
 *   1. Cấu hình & Khởi tạo nền: Đọc tham số CLI/ENV, đăng ký signal dừng mềm
 *      (SIGINT/SIGTERM) và bỏ qua SIGPIPE, đặt umask 0027, nạp PSK, xóa hồ tĩnh.
 *   2. Dựng hạ tầng IPC & Socket: Mở Single-Writer SHM 128 B + trạng thái chờ
 *      ban đầu, tạo socket datagram đánh thức HMI, mở 4 socket lắng nghe
 *      (UDP 5000, TCP 5007, TCP 8080, Unix /run/ce224/ctrl.sock), báo READY=1
 *      cho systemd.
 *   3. Vòng lặp đa kênh poll() (timeout 1000 ms): Không ngừng gom các fd đang
 *      hoạt động vào mảng `fds[POLL_FDS_CAP]`, chờ sự kiện I/O (ngủ 0% CPU khi
 *      rảnh), điều phối xử lý UDP/TCP/CTRL, đồng thời mỗi 1 giây quét timeout/
 *      mất kết nối ESP32 và mỗi 10 giây báo nhịp tim WATCHDOG=1 cho systemd.
 *   4. Thu hồi tài nguyên sạch sẽ (Graceful Shutdown): Báo STOPPING=1, đóng
 *      toàn bộ socket client & listener, gỡ file /run/ce224/ctrl.sock, munmap
 *      và đóng fd SHM rồi thoát với mã 0.
 * Tham số:
 *   - argc, argv: Số lượng và mảng chuỗi tham số dòng lệnh.
 * Trả về: 0 khi thoát an toàn hoặc xem --help; 1 khi tham số sai hoặc khởi tạo lỗi.
 */
int main(int argc, char *argv[])
{
    const char *psk_path     = DEFAULT_PSK_PATH;
    const char *env_auth     = getenv("CE224_AUTH_MODE");
    int32_t     fd_udp       = -1;
    int32_t     fd_tcp_5007  = -1;
    int32_t     fd_tcp_8080  = -1;
    int32_t     fd_ctrl_unix = -1;
    uint64_t    last_wd      = 0ULL;
    uint64_t    last_sweep   = 0ULL;
    size_t      i;
    int         arg;

    /* ---- Giai đoạn 1: Phân tích cấu hình từ biến môi trường & tham số dòng lệnh ---- */
    if (env_auth && strcmp(env_auth, "strict") == 0) {
        g_auth_mode = AUTH_MODE_STRICT;
    }
    for (arg = 1; arg < argc; arg++) {
        if (strcmp(argv[arg], "--auth-mode") == 0 && (arg + 1) < argc) {
            arg++;
            g_auth_mode = (strcmp(argv[arg], "strict") == 0)
                              ? AUTH_MODE_STRICT
                              : AUTH_MODE_COMPAT;
        } else if (strcmp(argv[arg], "--psk-file") == 0 && (arg + 1) < argc) {
            psk_path = argv[++arg];
        } else if (strcmp(argv[arg], "--help") == 0 || strcmp(argv[arg], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Tham số không hợp lệ: %s\n", argv[arg]);
            print_usage(argv[0]);
            return 1;
        }
    }

    /* Đăng ký xử lý dừng mềm (Ctrl+C / systemctl stop) và chặn chết tiến trình do SIGPIPE */
    signal(SIGINT,  signal_handler);
    signal(SIGTERM, signal_handler);
    signal(SIGPIPE, SIG_IGN);

    /* Khóa mặt nạ quyền tạo file (0027): mặc định ẩn toàn bộ quyền của người dùng ngoài nhóm */
    umask(0027);
    ensure_runtime_dir();
    load_psk(psk_path);
    init_pools();

    /* ---- Giai đoạn 2: Khởi tạo Single-Writer SHM & 4 cổng lắng nghe ---- */
    if (init_shm_single_writer() < 0) {
        return 1;
    }

    /* Khởi tạo trạng thái ban đầu an toàn trước khi nhận gói đầu tiên từ ESP32 */
    memset(&g_state, 0, sizeof(g_state));
    g_state.magic           = CE224_SHM_MAGIC;
    g_state.version         = CE224_SHM_VERSION;
    g_state.face_state      = (uint32_t)FACE_NORMAL;
    g_state.motor_state     = 0U; /* Mặc định khởi động an toàn: BƠM TẮT */
    g_state.auto_mode       = 0U; /* Mặc định khởi động an toàn: CHẾ ĐỘ MANUAL */
    g_state.sensor_epoch_ms = wall_epoch_ms();
    g_state.sensor_mono_ms  = monotonic_ms();
    if (format_iso_now(g_state.timestamp_str, sizeof(g_state.timestamp_str))) {
        g_state.sensor_flags |= CE224_FLAG_CLOCK_VALID;
    }
    (void)snprintf(g_state.status_text, sizeof(g_state.status_text), "CHO KET NOI ESP32");
    /* Công bố trạng thái khởi động ngay để HMI và Web Flask có dữ liệu hợp lệ tức thì */
    shm_publish_state();
    publish_live_state_tmpfs();

    /* Tạo socket datagram non-blocking dùng chung cho mọi lần gọi notify_hmi_dgram() */
    g_dgram_fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (g_dgram_fd >= 0) {
        set_nonblocking(g_dgram_fd);
    }

    /* Mở đồng thời 4 cổng lắng nghe: UDP 5000, TCP 5007, TCP 8080 và Unix /run/ce224/ctrl.sock */
    fd_udp       = create_udp_server(UDP_DISCOVERY_PORT);
    fd_tcp_5007  = create_tcp_listener(INADDR_ANY, TCP_ESP32_PORT);
    fd_tcp_8080  = create_tcp_listener(INADDR_ANY, TCP_LEGACY_PORT);
    fd_ctrl_unix = create_unix_ctrl_listener(CE224_CTRL_SOCK);

    /* Nếu bất kỳ cổng cốt lõi nào thất bại -> đóng sạch các cổng đã mở và thoát lỗi để systemd restart */
    if (fd_udp < 0 || fd_tcp_5007 < 0 || fd_tcp_8080 < 0 || fd_ctrl_unix < 0) {
        fprintf(stderr, "[TCP-GW] Khởi tạo socket thất bại!\n");
        if (fd_udp >= 0)       { close(fd_udp); }
        if (fd_tcp_5007 >= 0)  { close(fd_tcp_5007); }
        if (fd_tcp_8080 >= 0)  { close(fd_tcp_8080); }
        if (fd_ctrl_unix >= 0) { close(fd_ctrl_unix); }
        return 1;
    }

    /* Báo systemd biết dịch vụ đã sẵn sàng phục vụ (Type=notify) */
    systemd_notify("READY=1");
    printf("[TCP-GW] Ready v2 (Single-Writer C11 Atomic SHM %zuB): UDP=%u | TCP=%u,%u | CTRL=%s | Auth=%s (psk=%s)\n",
           sizeof(ce224_shm_t), UDP_DISCOVERY_PORT, TCP_ESP32_PORT, TCP_LEGACY_PORT,
           CE224_CTRL_SOCK,
           (g_auth_mode == AUTH_MODE_STRICT) ? "strict" : "compat",
           (g_psk_len > 0U) ? "loaded" : "none");
    fflush(stdout);

    last_wd    = monotonic_ms();
    last_sweep = last_wd;

    /* ---- Giai đoạn 3: Vòng lặp sự kiện đơn luồng poll() ---- */
    while (g_running) {
        struct pollfd fds[POLL_FDS_CAP];   /* Bảng giám sát tối đa 20 fd trên stack */
        nfds_t        nfds = 0U;
        /*
         * Mảng ánh xạ ngược (esp_map / ctrl_map): vì mảng fds[] chỉ nạp các client
         * đang hoạt động (fd >= 0), ta lưu chỉ số slot thật `i` tương ứng với từng
         * vị trí trong fds[] để tra ngược O(1) sau khi poll() trả về.
         */
        size_t        esp_map[MAX_ESP_CLIENTS];
        size_t        ctrl_map[MAX_CTRL_CLIENTS];
        nfds_t        idx_udp;
        nfds_t        idx_5007;
        nfds_t        idx_8080;
        nfds_t        idx_ctrl;
        nfds_t        esp_start;
        nfds_t        ctrl_start;
        int           rc;
        uint64_t      now_ms;

        /* Nạp 4 socket lắng nghe cố định vào 4 vị trí đầu của bảng pollfd */
        idx_udp = nfds;
        fds[nfds].fd = fd_udp;       fds[nfds].events = POLLIN; fds[nfds].revents = 0; nfds++;
        idx_5007 = nfds;
        fds[nfds].fd = fd_tcp_5007;  fds[nfds].events = POLLIN; fds[nfds].revents = 0; nfds++;
        idx_8080 = nfds;
        fds[nfds].fd = fd_tcp_8080;  fds[nfds].events = POLLIN; fds[nfds].revents = 0; nfds++;
        idx_ctrl = nfds;
        fds[nfds].fd = fd_ctrl_unix; fds[nfds].events = POLLIN; fds[nfds].revents = 0; nfds++;

        /* Nạp toàn bộ kết nối TCP ESP32 đang hoạt động và ghi lại ánh xạ vị trí -> slot */
        esp_start = nfds;
        for (i = 0U; i < MAX_ESP_CLIENTS; i++) {
            if (g_esp_clients[i].fd >= 0) {
                esp_map[nfds - esp_start] = i;
                fds[nfds].fd      = g_esp_clients[i].fd;
                fds[nfds].events  = POLLIN;
                fds[nfds].revents = 0;
                nfds++;
            }
        }
        /* Nạp toàn bộ kết nối Unix ctrl.sock đang hoạt động và ghi lại ánh xạ vị trí -> slot */
        ctrl_start = nfds;
        for (i = 0U; i < MAX_CTRL_CLIENTS; i++) {
            if (g_ctrl_clients[i].fd >= 0) {
                ctrl_map[nfds - ctrl_start] = i;
                fds[nfds].fd      = g_ctrl_clients[i].fd;
                fds[nfds].events  = POLLIN;
                fds[nfds].revents = 0;
                nfds++;
            }
        }

        /*
         * Nhường CPU cho nhân Linux chờ sự kiện I/O với timeout 1000 ms (1 giây):
         *   - Có gói tin đến: đánh thức ngay trong vài micro-giây.
         *   - Không có gói tin: tự tỉnh dậy sau 1s để chạy sweep timeout & watchdog.
         */
        rc = poll(fds, nfds, 1000);
        if (rc < 0) {
            /* EINTR nghĩa là poll() bị ngắt bởi tín hiệu (VD: SIGINT/SIGTERM) -> quay lên kiểm tra g_running */
            if (errno == EINTR) {
                continue;
            }
            perror("[TCP-GW] poll");
            break;
        }

        /* Nếu có ít nhất 1 socket phát sinh sự kiện (rc > 0) -> phân tuyến xử lý */
        if (rc > 0) {
            nfds_t k;
            if ((fds[idx_udp].revents & POLLIN) != 0) {
                handle_udp_discovery(fd_udp);
            }
            if ((fds[idx_5007].revents & POLLIN) != 0) {
                accept_esp_client(fd_tcp_5007, "TCP-5007");
            }
            if ((fds[idx_8080].revents & POLLIN) != 0) {
                accept_esp_client(fd_tcp_8080, "TCP-8080");
            }
            if ((fds[idx_ctrl].revents & POLLIN) != 0) {
                accept_ctrl_client(fd_ctrl_unix);
            }

            /* Xử lý đọc dữ liệu hoặc lỗi/đóng kết nối (POLLERR | POLLHUP) của các slot ESP32 */
            for (k = esp_start; k < ctrl_start; k++) {
                if ((fds[k].revents & (POLLIN | POLLERR | POLLHUP)) != 0) {
                    process_esp_read(&g_esp_clients[esp_map[k - esp_start]]);
                }
            }
            /* Xử lý đọc lệnh điều khiển hoặc đóng kết nối của các slot ctrl.sock (HMI / Flask) */
            for (k = ctrl_start; k < nfds; k++) {
                if ((fds[k].revents & (POLLIN | POLLERR | POLLHUP)) != 0) {
                    process_ctrl_read(&g_ctrl_clients[ctrl_map[k - ctrl_start]]);
                }
            }
        }

        /* Tác vụ định kỳ theo đồng hồ đơn điệu CLOCK_MONOTONIC */
        now_ms = monotonic_ms();
        /* Mỗi >= 1 giây: quét dọn kết nối idle và phát hiện ESP32 mất sóng > 15s */
        if ((now_ms - last_sweep) >= 1000ULL) {
            sweep_idle_and_stale(now_ms);
            last_sweep = now_ms;
        }
        /* Mỗi >= 10 giây: gửi nhịp tim WATCHDOG=1 để systemd biết tiến trình không bị treo */
        if ((now_ms - last_wd) >= WATCHDOG_PERIOD_MS) {
            systemd_notify("WATCHDOG=1");
            last_wd = now_ms;
        }
    }

    /* ---- Giai đoạn 4: Dừng mềm và giải phóng toàn bộ tài nguyên sạch sẽ ---- */
    systemd_notify("STOPPING=1");
    for (i = 0U; i < MAX_ESP_CLIENTS; i++) {
        close_esp_client(&g_esp_clients[i]);
    }
    for (i = 0U; i < MAX_CTRL_CLIENTS; i++) {
        close_ctrl_client(&g_ctrl_clients[i]);
    }
    close(fd_udp);
    close(fd_tcp_5007);
    close(fd_tcp_8080);
    close(fd_ctrl_unix);
    /* Xóa file Unix socket điều khiển trên tmpfs khi dịch vụ dừng */
    (void)unlink(CE224_CTRL_SOCK);
    if (g_dgram_fd >= 0) {
        close(g_dgram_fd);
    }
    /* Gỡ ánh xạ SHM và đóng fd (giữ lại đối tượng /dev/shm/ce224_shm để HMI không bị SIGBUS) */
    if (g_shm != NULL) {
        munmap((void *)g_shm, sizeof(ce224_shm_t));
    }
    if (g_shm_fd >= 0) {
        close(g_shm_fd);
    }
    printf("[TCP-GW] Đã thoát an toàn.\n");
    return 0;
}
