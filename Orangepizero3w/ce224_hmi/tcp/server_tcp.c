/*
 * server_tcp.c — CE224 Edge TCP/UDP Gateway Server (Orange Pi Zero 3W)
 *
 * Kiến trúc Embedded Linux Production (C99, Zero Dynamic Allocation, poll()-driven):
 *   1. UDP Discovery (port 5000): Phản hồi "HELLO_RX" -> "HELLO_ACK" cho ESP32.
 *   2. Persistent & Short-lived TCP Server (port 5007 & port 8080):
 *      - Hỗ trợ kết nối giữ liên tục lẫn đóng/mở từng gói từ ESP32.
 *      - Parse cả JSON phẳng ("temp"/"temperature", "hum"/"humidity"/"air_humidity",
 *        "soil"/"soil_moisture"/"soil_humidity") lẫn JSON lồng ("sensors": {...}).
 *   3. Control Channel (127.0.0.1:9001):
 *      - Nhận lệnh SET_MODE (AUTO/MANUAL) & SET_MOTOR (ON/OFF) từ Database_manager.py
 *        (khi người dùng thao tác trên màn hình LCD hoặc Web Flask) và push tức thì
 *        xuống tất cả kết nối ESP32 đang mở.
 *   4. Dual-Plane Split-SHM (/dev/shm/ce224_shm):
 *      - Ghi thẳng vùng Sensor + Pump (offset 0..79) dùng Seqlock & bắn "SENSOR_UPD"
 *        tới /run/ce224_hmi.sock (< 0.1 ms lên LCD), KHÔNG đụng vào vùng Chart (80..663).
 *      - Forward JSON sang /run/ce224_db.sock để Database_manager.py lưu SQLite 5p/lần.
 */

#include "irrigation_control.h"
#include "ce224_ipc.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define UDP_DISCOVERY_PORT    5000U
#define TCP_ESP32_PORT        5007U
#define TCP_LEGACY_PORT       8080U
#define TCP_CTRL_PORT         9001U

#define MAX_ESP_CLIENTS       4U
#define MAX_CTRL_CLIENTS      4U
#define RX_BUF_CAP            2048U
#define POLL_FDS_CAP          (4U + MAX_ESP_CLIENTS + MAX_CTRL_CLIENTS)
#define WATCHDOG_PERIOD_MS    10000ULL
#define MAX_FRAMES_PER_TICK   8U

typedef struct {
    int32_t  fd;
    char     rx_buf[RX_BUF_CAP];
    size_t   rx_len;
    char     peer_ip[INET_ADDRSTRLEN];
    uint16_t peer_port;
} tcp_client_t;

static volatile sig_atomic_t g_running = 1;

static int32_t      g_shm_fd   = -1;
static ce224_shm_t *g_shm      = NULL;
static int32_t      g_dgram_fd = -1;

static tcp_client_t g_esp_clients[MAX_ESP_CLIENTS];
static tcp_client_t g_ctrl_clients[MAX_CTRL_CLIENTS];

static uint32_t     g_cached_auto  = 0U;
static uint32_t     g_cached_motor = 0U;

/* ------------------------------------------------------------------ */
/* Helpers: Time, Signals, Systemd Notify                             */
/* ------------------------------------------------------------------ */
static void signal_handler(int sig)
{
    (void)sig;
    g_running = 0;
}

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000ULL) + ((uint64_t)ts.tv_nsec / 1000000ULL);
}

static uint64_t wall_epoch_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000ULL) + ((uint64_t)ts.tv_nsec / 1000000ULL);
}

static void format_iso_now(char *out, size_t cap)
{
    time_t    now = time(NULL);
    struct tm tm_now;
    if (localtime_r(&now, &tm_now) != NULL &&
        strftime(out, cap, "%Y-%m-%dT%H:%M:%S", &tm_now) > 0U) {
        return;
    }
    (void)snprintf(out, cap, "1970-01-01T00:00:00");
}

static void systemd_notify(const char *state)
{
    const char        *sock_path = getenv("NOTIFY_SOCKET");
    int32_t            fd;
    struct sockaddr_un addr;
    size_t             path_len;
    socklen_t          addr_len;

    if (!sock_path || !state || (sock_path[0] != '/' && sock_path[0] != '@')) {
        return;
    }
    path_len = strlen(sock_path);
    if (path_len >= sizeof(addr.sun_path)) {
        return;
    }

    fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, sock_path, path_len);
    if (addr.sun_path[0] == '@') {
        addr.sun_path[0] = '\0';
    }
    addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + path_len);
    (void)sendto(fd, state, strlen(state), MSG_NOSIGNAL,
                 (const struct sockaddr *)&addr, addr_len);
    close(fd);
}

/* ------------------------------------------------------------------ */
/* Split-SHM Plane 1 (0..79 B) + Unix DGRAM Notify                    */
/* ------------------------------------------------------------------ */
static bool ensure_shm_rw(void)
{
    struct stat st;
    void       *addr;

    if (g_shm != NULL) {
        return true;
    }

    g_shm_fd = shm_open(CE224_SHM_NAME, O_RDWR, 0666);
    if (g_shm_fd < 0) {
        return false;
    }

    if (fstat(g_shm_fd, &st) != 0 || (size_t)st.st_size < sizeof(ce224_shm_t)) {
        close(g_shm_fd);
        g_shm_fd = -1;
        return false;
    }

    addr = mmap(NULL, sizeof(ce224_shm_t), PROT_READ | PROT_WRITE, MAP_SHARED, g_shm_fd, 0);
    if (addr == MAP_FAILED) {
        close(g_shm_fd);
        g_shm_fd = -1;
        return false;
    }

    g_shm = (ce224_shm_t *)addr;
    return true;
}

static bool shm_read_snapshot(ce224_shm_t *out)
{
    uint32_t attempt;
    if (!out || !ensure_shm_rw()) {
        return false;
    }

    for (attempt = 0U; attempt < 32U; attempt++) {
        uint32_t seq1 = g_shm->seq;
        __sync_synchronize();
        if ((seq1 & 1U) != 0U) {
            usleep(100U);
            continue;
        }
        memcpy(out, (const void *)g_shm, sizeof(ce224_shm_t));
        __sync_synchronize();
        if (g_shm->seq == seq1 && out->magic == CE224_SHM_MAGIC) {
            return true;
        }
    }
    return false;
}

/*
 * Chỉ ghi Plane 1 (offset 0..79 của ce224_shm_t) dùng Seqlock,
 * bảo toàn hoàn toàn mảng biểu đồ ở Plane 2 (offset 80..663).
 */
static void shm_write_plane1(float temp, float air, float soil,
                             uint32_t face, uint32_t motor, uint32_t auto_m,
                             const char *ts_iso)
{
    uint32_t base;
    if (!ensure_shm_rw()) {
        return;
    }

    base = g_shm->seq & ~1U;
    if (base == 0U) {
        base = 2U;
    }

    g_shm->seq = base + 1U;
    __sync_synchronize();

    g_shm->magic           = CE224_SHM_MAGIC;
    g_shm->version         = CE224_SHM_VERSION;
    g_shm->temperature     = temp;
    g_shm->air_humidity    = air;
    g_shm->soil_humidity   = soil;
    g_shm->face_state      = face;
    g_shm->motor_state     = motor;
    g_shm->auto_mode       = auto_m;
    g_shm->sensor_epoch_ms = wall_epoch_ms();
    if (ts_iso != NULL && ts_iso[0] != '\0') {
        (void)snprintf(g_shm->timestamp_str, sizeof(g_shm->timestamp_str), "%.31s", ts_iso);
    }

    __sync_synchronize();
    g_shm->seq = base + 2U;
}

static void send_unix_dgram(const char *sock_path, const char *payload)
{
    struct sockaddr_un dst;
    size_t             len;

    if (g_dgram_fd < 0 || !sock_path || !payload) {
        return;
    }

    memset(&dst, 0, sizeof(dst));
    dst.sun_family = AF_UNIX;
    (void)snprintf(dst.sun_path, sizeof(dst.sun_path), "%s", sock_path);
    len = strlen(payload);
    (void)sendto(g_dgram_fd, payload, len, MSG_DONTWAIT | MSG_NOSIGNAL,
                 (const struct sockaddr *)&dst, (socklen_t)sizeof(dst));
}

/* ------------------------------------------------------------------ */
/* Zero-Alloc Static JSON Parser & String Escaper                     */
/* ------------------------------------------------------------------ */
static const char *skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }
    return p;
}

static const char *json_find_key_value(const char *json, const char *key)
{
    const char *p = json;
    size_t      klen;

    if (!json || !key) {
        return NULL;
    }
    klen = strlen(key);

    while (*p != '\0') {
        if (*p == '"') {
            const char *kstart = p + 1;
            const char *q      = kstart;
            bool        match  = false;

            while (*q != '\0') {
                if (*q == '\\' && *(q + 1) != '\0') {
                    q += 2;
                    continue;
                }
                if (*q == '"') {
                    break;
                }
                q++;
            }
            if (*q != '"') {
                break;
            }

            if ((size_t)(q - kstart) == klen && strncmp(kstart, key, klen) == 0) {
                match = true;
            }

            p = skip_ws(q + 1);
            if (*p == ':') {
                p = skip_ws(p + 1);
                if (match) {
                    return p;
                }
            }
            continue;
        }
        p++;
    }
    return NULL;
}

static bool parse_json_float_key(const char *json, const char *key, float *out)
{
    const char *val = json_find_key_value(json, key);
    char       *endp = NULL;
    float       v;

    if (!val || !out) {
        return false;
    }
    if (!((*val >= '0' && *val <= '9') || *val == '-' || *val == '+')) {
        return false;
    }
    v = strtof(val, &endp);
    if (endp == val) {
        return false;
    }
    *out = v;
    return true;
}

static bool parse_json_int_key(const char *json, const char *key, int32_t *out)
{
    const char *val = json_find_key_value(json, key);
    char       *endp = NULL;
    long        v;

    if (!val || !out) {
        return false;
    }
    if (strncmp(val, "true", 4U) == 0) {
        *out = 1;
        return true;
    }
    if (strncmp(val, "false", 5U) == 0) {
        *out = 0;
        return true;
    }
    if (!((*val >= '0' && *val <= '9') || *val == '-' || *val == '+')) {
        return false;
    }
    v = strtol(val, &endp, 10);
    if (endp == val) {
        return false;
    }
    *out = (int32_t)v;
    return true;
}

static bool parse_json_str_key(const char *json, const char *key, char *out, size_t cap)
{
    const char *val = json_find_key_value(json, key);
    size_t      i   = 0U;

    if (!val || *val != '"' || !out || cap == 0U) {
        return false;
    }
    val++;
    while (*val != '\0' && *val != '"' && (i + 1U) < cap) {
        if (*val == '\\' && *(val + 1) != '\0') {
            val++;
        }
        out[i++] = *val++;
    }
    out[i] = '\0';
    return true;
}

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
    while (*src != '\0' && (i + 2U) < cap) {
        if (*src == '"' || *src == '\\') {
            dst[i++] = '\\';
            dst[i++] = *src;
        } else if (*src == '\n' || *src == '\r') {
            dst[i++] = ' ';
        } else {
            dst[i++] = *src;
        }
        src++;
    }
    dst[i] = '\0';
}

/* ------------------------------------------------------------------ */
/* Networking Setup & Client Table Helpers                            */
/* ------------------------------------------------------------------ */
static void set_nonblocking(int32_t fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
}

static int32_t create_udp_server(uint16_t port)
{
    int32_t            fd;
    int                opt = 1;
    struct sockaddr_in addr;

    fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        perror("[TCP-GW] UDP socket");
        return -1;
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    (void)setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &opt, sizeof(opt));

    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port        = htons(port);

    if (bind(fd, (const struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("[TCP-GW] UDP bind");
        close(fd);
        return -1;
    }
    set_nonblocking(fd);
    return fd;
}

static int32_t create_tcp_listener(uint32_t bind_addr_host, uint16_t port)
{
    int32_t            fd;
    int                opt = 1;
    struct sockaddr_in addr;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("[TCP-GW] TCP socket");
        return -1;
    }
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
    if (listen(fd, 8) < 0) {
        perror("[TCP-GW] TCP listen");
        close(fd);
        return -1;
    }
    set_nonblocking(fd);
    return fd;
}

static void init_client_pool(tcp_client_t *pool, size_t count)
{
    size_t i;
    for (i = 0U; i < count; i++) {
        memset(&pool[i], 0, sizeof(pool[i]));
        pool[i].fd = -1;
    }
}

static void close_client(tcp_client_t *c)
{
    if (c && c->fd >= 0) {
        close(c->fd);
        c->fd     = -1;
        c->rx_len = 0U;
    }
}

static void accept_into_pool(int32_t listen_fd, tcp_client_t *pool, size_t count, const char *tag)
{
    struct sockaddr_in cli_addr;
    socklen_t          cli_len = (socklen_t)sizeof(cli_addr);
    int32_t            cfd     = accept(listen_fd, (struct sockaddr *)&cli_addr, &cli_len);
    size_t             i;

    if (cfd < 0) {
        return;
    }

    set_nonblocking(cfd);
    for (i = 0U; i < count; i++) {
        if (pool[i].fd < 0) {
            memset(&pool[i], 0, sizeof(pool[i]));
            pool[i].fd        = cfd;
            pool[i].peer_port = ntohs(cli_addr.sin_port);
            (void)inet_ntop(AF_INET, &cli_addr.sin_addr,
                            pool[i].peer_ip, sizeof(pool[i].peer_ip));
            printf("[%s] Kết nối mới từ %s:%u\n", tag, pool[i].peer_ip,
                   (unsigned int)pool[i].peer_port);
            fflush(stdout);
            return;
        }
    }

    printf("[%s] Đầy slot client, từ chối kết nối.\n", tag);
    close(cfd);
}

static void push_json_to_all_esp32(const char *json_line)
{
    size_t len = strlen(json_line);
    size_t i;

    for (i = 0U; i < MAX_ESP_CLIENTS; i++) {
        if (g_esp_clients[i].fd >= 0) {
            ssize_t sent = send(g_esp_clients[i].fd, json_line, len, MSG_NOSIGNAL);
            if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                printf("[TCP-ESP] Mất kết nối khi push tới %s:%u, đóng socket.\n",
                       g_esp_clients[i].peer_ip, (unsigned int)g_esp_clients[i].peer_port);
                close_client(&g_esp_clients[i]);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Business Logic: ESP32 Sensor Frame & Control Command Handlers      */
/* ------------------------------------------------------------------ */
static void handle_udp_discovery(int32_t udp_fd)
{
    char               buf[128];
    struct sockaddr_in src;
    socklen_t          slen = (socklen_t)sizeof(src);
    ssize_t            n    = recvfrom(udp_fd, buf, sizeof(buf) - 1U, 0,
                                       (struct sockaddr *)&src, &slen);

    if (n <= 0) {
        return;
    }
    buf[(size_t)n] = '\0';
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) {
        buf[--n] = '\0';
    }

    if (strcmp(buf, "HELLO_RX") == 0) {
        static const char ack[] = "HELLO_ACK";
        char ip_str[INET_ADDRSTRLEN] = "";
        (void)inet_ntop(AF_INET, &src.sin_addr, ip_str, sizeof(ip_str));
        (void)sendto(udp_fd, ack, sizeof(ack) - 1U, MSG_NOSIGNAL,
                     (const struct sockaddr *)&src, slen);
        printf("[UDP-5000] Discovery HELLO_RX từ %s:%u -> HELLO_ACK\n",
               ip_str, (unsigned int)ntohs(src.sin_port));
        fflush(stdout);
    }
}

static void handle_esp_json_frame(tcp_client_t *cli, const char *json)
{
    float                temp = 0.0f;
    float                hum  = 0.0f;
    float                soil = 0.0f;
    bool                 has_t;
    bool                 has_h;
    bool                 has_s;
    ce224_shm_t          snap;
    SensorData_t         sdata;
    IrrigationDecision_t dec;
    uint32_t             active_auto;
    uint32_t             active_motor;
    int32_t              out_pump;
    int32_t              out_dur;
    int32_t              out_int;
    int32_t              persist_flag = -1;
    char                 out_msg[128];
    char                 esc_msg[256];
    char                 ts_iso[32];
    char                 resp_buf[512];
    char                 db_pkt[512];

    has_t = parse_json_float_key(json, "temperature", &temp) ||
            parse_json_float_key(json, "temp", &temp);
    has_h = parse_json_float_key(json, "air_humidity", &hum) ||
            parse_json_float_key(json, "humidity", &hum) ||
            parse_json_float_key(json, "hum", &hum);
    has_s = parse_json_float_key(json, "soil_humidity", &soil) ||
            parse_json_float_key(json, "soil_moisture", &soil) ||
            parse_json_float_key(json, "soil", &soil);

    if (!has_t && !has_h && !has_s) {
        static const char err_resp[] =
            "{\"pump\":0,\"mode\":\"MANUAL\",\"duration\":0,\"interval\":5,\"msg\":\"Missing sensor fields\"}\n";
        (void)send(cli->fd, err_resp, sizeof(err_resp) - 1U, MSG_NOSIGNAL);
        return;
    }

    /* Đọc trạng thái mới nhất từ SHM để đồng bộ tức thì với LCD & Flask */
    if (shm_read_snapshot(&snap)) {
        g_cached_auto  = (snap.auto_mode != 0U) ? 1U : 0U;
        g_cached_motor = (snap.motor_state != 0U) ? 1U : 0U;
        if (!has_t) { temp = snap.temperature; }
        if (!has_h) { hum  = snap.air_humidity; }
        if (!has_s) { soil = snap.soil_humidity; }
    }

    sdata.temperature   = temp;
    sdata.humidity      = hum;
    sdata.soil_moisture = soil;

    active_auto = g_cached_auto;
    if (active_auto != 0U) {
        dec      = evaluate_irrigation(&sdata);
        out_pump = dec.pump_state ? 1 : 0;
        out_dur  = dec.duration_sec;
        out_int  = dec.interval_sec;
        (void)snprintf(out_msg, sizeof(out_msg), "%s", dec.message);
    } else {
        dec.face_state = compute_face_state_c(temp, soil);
        out_pump       = (int32_t)g_cached_motor;
        out_dur        = 0;
        out_int        = 5;
        (void)snprintf(out_msg, sizeof(out_msg), "Manual mode: pump %s by user.",
                       out_pump ? "ON" : "OFF");
    }

    active_motor   = out_pump ? 1U : 0U;
    g_cached_motor = active_motor;

    format_iso_now(ts_iso, sizeof(ts_iso));

    /* 1. Split-SHM Plane 1 write (< 0.1 ms lên màn hình LCD) */
    shm_write_plane1(temp, hum, soil, (uint32_t)dec.face_state,
                     active_motor, active_auto, ts_iso);
    send_unix_dgram(CE224_HMI_SOCK, "SENSOR_UPD");

    /* 2. Forward tới Database_manager.py để lưu SQLite (5 phút/lần) & ghi watering_log */
    (void)parse_json_int_key(json, "persist", &persist_flag);
    if (persist_flag >= 0) {
        (void)snprintf(
            db_pkt, sizeof(db_pkt),
            "{\"action\":\"sensor_live\",\"sensors\":{\"temperature\":%.2f,"
            "\"air_humidity\":%.2f,\"soil_humidity\":%.2f},\"motor_state\":%u,"
            "\"auto_mode\":%u,\"persist\":%s,\"shm_already_written\":true,"
            "\"timestamp\":\"%.31s\",\"source\":\"TCP\"}",
            (double)temp, (double)hum, (double)soil,
            active_motor, active_auto,
            (persist_flag > 0) ? "true" : "false", ts_iso);
    } else {
        (void)snprintf(
            db_pkt, sizeof(db_pkt),
            "{\"action\":\"sensor_live\",\"sensors\":{\"temperature\":%.2f,"
            "\"air_humidity\":%.2f,\"soil_humidity\":%.2f},\"motor_state\":%u,"
            "\"auto_mode\":%u,\"shm_already_written\":true,"
            "\"timestamp\":\"%.31s\",\"source\":\"TCP\"}",
            (double)temp, (double)hum, (double)soil,
            active_motor, active_auto, ts_iso);
    }
    send_unix_dgram(CE224_DB_SOCK, db_pkt);

    /* 3. Trả JSON quyết định tưới về cho ESP32 */
    json_escape_str(out_msg, esc_msg, sizeof(esc_msg));
    (void)snprintf(
        resp_buf, sizeof(resp_buf),
        "{\"pump\":%d,\"mode\":\"%s\",\"duration\":%d,\"interval\":%d,\"face\":%d,\"msg\":\"%.250s\"}\n",
        out_pump, active_auto ? "AUTO" : "MANUAL",
        out_dur, out_int, dec.face_state, esc_msg);

    (void)send(cli->fd, resp_buf, strlen(resp_buf), MSG_NOSIGNAL);

    printf("[TCP-ESP %s] T=%.1fC H=%.1f%% S=%.1f%% -> Mode=%s Pump=%d Face=%d\n",
           cli->peer_ip, (double)temp, (double)hum, (double)soil,
           active_auto ? "AUTO" : "MANUAL", out_pump, dec.face_state);
    fflush(stdout);
}

static void handle_ctrl_json_frame(const char *json)
{
    char        cmd_name[32] = "";
    int32_t     auto_val     = -1;
    int32_t     motor_val    = -1;
    ce224_shm_t snap;
    char        push_buf[256];

    if (!parse_json_str_key(json, "cmd", cmd_name, sizeof(cmd_name))) {
        return;
    }

    if (strcmp(cmd_name, "SET_MODE") == 0) {
        if (parse_json_int_key(json, "auto_mode", &auto_val)) {
            g_cached_auto = (auto_val != 0) ? 1U : 0U;
        }
        if (shm_read_snapshot(&snap)) {
            g_cached_motor = (snap.motor_state != 0U) ? 1U : 0U;
            if (snap.auto_mode != g_cached_auto) {
                shm_write_plane1(snap.temperature, snap.air_humidity, snap.soil_humidity,
                                 snap.face_state, g_cached_motor, g_cached_auto,
                                 snap.timestamp_str);
                send_unix_dgram(CE224_HMI_SOCK, "SENSOR_UPD");
            }
        }
        (void)snprintf(
            push_buf, sizeof(push_buf),
            "{\"cmd\":\"SET_MODE\",\"mode\":\"%s\",\"auto_mode\":%u,\"pump\":%u,"
            "\"duration\":0,\"interval\":5,\"msg\":\"Mode changed to %s\"}\n",
            g_cached_auto ? "AUTO" : "MANUAL", g_cached_auto, g_cached_motor,
            g_cached_auto ? "AUTO" : "MANUAL");
        push_json_to_all_esp32(push_buf);
        printf("[CTRL-9001] SET_MODE -> %s (pushed to ESP32)\n",
               g_cached_auto ? "AUTO" : "MANUAL");
        fflush(stdout);
    } else if (strcmp(cmd_name, "SET_MOTOR") == 0) {
        if (parse_json_int_key(json, "auto_mode", &auto_val)) {
            g_cached_auto = (auto_val != 0) ? 1U : 0U;
        }
        if (parse_json_int_key(json, "motor_state", &motor_val)) {
            g_cached_motor = (motor_val != 0) ? 1U : 0U;
        }
        if (shm_read_snapshot(&snap)) {
            if (snap.motor_state != g_cached_motor || snap.auto_mode != g_cached_auto) {
                shm_write_plane1(snap.temperature, snap.air_humidity, snap.soil_humidity,
                                 snap.face_state, g_cached_motor, g_cached_auto,
                                 snap.timestamp_str);
                send_unix_dgram(CE224_HMI_SOCK, "SENSOR_UPD");
            }
        }
        (void)snprintf(
            push_buf, sizeof(push_buf),
            "{\"cmd\":\"SET_MOTOR\",\"pump\":%u,\"mode\":\"%s\",\"duration\":0,"
            "\"interval\":5,\"msg\":\"Manual pump %s from HMI/Flask\"}\n",
            g_cached_motor, g_cached_auto ? "AUTO" : "MANUAL",
            g_cached_motor ? "ON" : "OFF");
        push_json_to_all_esp32(push_buf);
        printf("[CTRL-9001] SET_MOTOR -> pump=%u mode=%s (pushed to ESP32)\n",
               g_cached_motor, g_cached_auto ? "AUTO" : "MANUAL");
        fflush(stdout);
    }
}

/*
 * Tách từng frame JSON {...} hoàn chỉnh hoặc dòng kết thúc bằng '\n'
 * từ stream buffer TCP (chịu được phân mảnh TCP hoặc nhiều gói dồn).
 */
static bool extract_next_frame(tcp_client_t *cli, char *out, size_t out_cap)
{
    size_t i;
    size_t start_obj = 0U;
    bool   found_obj = false;
    int    depth     = 0;
    bool   in_str    = false;
    bool   escape    = false;

    for (i = 0U; i < cli->rx_len; i++) {
        char ch = cli->rx_buf[i];
        if (!found_obj) {
            if (ch == '{') {
                found_obj = true;
                start_obj = i;
                depth     = 1;
            } else if (ch == '\n' && i > 0U) {
                /* Gói text phi-JSON kết thúc bằng \n -> bỏ qua sạch */
                size_t rem = cli->rx_len - (i + 1U);
                if (rem > 0U) {
                    memmove(cli->rx_buf, cli->rx_buf + i + 1U, rem);
                }
                cli->rx_len = rem;
                return false;
            }
            continue;
        }

        if (escape) {
            escape = false;
            continue;
        }
        if (in_str) {
            if (ch == '\\') {
                escape = true;
            } else if (ch == '"') {
                in_str = false;
            }
            continue;
        }

        if (ch == '"') {
            in_str = true;
        } else if (ch == '{') {
            depth++;
        } else if (ch == '}') {
            depth--;
            if (depth == 0) {
                size_t flen = (i - start_obj) + 1U;
                size_t rem;
                if (flen >= out_cap) {
                    flen = out_cap - 1U;
                }
                memcpy(out, cli->rx_buf + start_obj, flen);
                out[flen] = '\0';

                rem = cli->rx_len - (i + 1U);
                if (rem > 0U) {
                    memmove(cli->rx_buf, cli->rx_buf + i + 1U, rem);
                }
                cli->rx_len = rem;
                return true;
            }
        }
    }

    if (cli->rx_len >= (RX_BUF_CAP - 1U)) {
        cli->rx_len = 0U;
    }
    return false;
}

static void process_client_read(tcp_client_t *cli, bool is_ctrl)
{
    ssize_t n;
    size_t  avail;
    uint32_t guard;
    char    frame[RX_BUF_CAP];

    avail = (RX_BUF_CAP - 1U) - cli->rx_len;
    if (avail == 0U) {
        cli->rx_len = 0U;
        avail = RX_BUF_CAP - 1U;
    }

    n = recv(cli->fd, cli->rx_buf + cli->rx_len, avail, 0);
    if (n == 0) {
        if (!is_ctrl) {
            printf("[TCP-ESP] %s:%u đã ngắt kết nối.\n",
                   cli->peer_ip, (unsigned int)cli->peer_port);
            fflush(stdout);
        }
        close_client(cli);
        return;
    }
    if (n < 0) {
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            close_client(cli);
        }
        return;
    }

    cli->rx_len += (size_t)n;
    cli->rx_buf[cli->rx_len] = '\0';

    for (guard = 0U; guard < MAX_FRAMES_PER_TICK; guard++) {
        if (!extract_next_frame(cli, frame, sizeof(frame))) {
            break;
        }
        if (is_ctrl) {
            handle_ctrl_json_frame(frame);
        } else {
            handle_esp_json_frame(cli, frame);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Main Event Loop                                                    */
/* ------------------------------------------------------------------ */
int main(void)
{
    int32_t     fd_udp      = -1;
    int32_t     fd_tcp_5007 = -1;
    int32_t     fd_tcp_8080 = -1;
    int32_t     fd_ctrl     = -1;
    uint64_t    last_wd     = 0ULL;
    ce224_shm_t init_snap;
    size_t      i;

    signal(SIGINT,  signal_handler);
    signal(SIGTERM, signal_handler);
    signal(SIGPIPE, SIG_IGN);

    irrigation_init();
    init_client_pool(g_esp_clients, MAX_ESP_CLIENTS);
    init_client_pool(g_ctrl_clients, MAX_CTRL_CLIENTS);

    g_dgram_fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (g_dgram_fd >= 0) {
        set_nonblocking(g_dgram_fd);
    }

    if (shm_read_snapshot(&init_snap)) {
        g_cached_auto  = (init_snap.auto_mode != 0U) ? 1U : 0U;
        g_cached_motor = (init_snap.motor_state != 0U) ? 1U : 0U;
    }

    fd_udp      = create_udp_server(UDP_DISCOVERY_PORT);
    fd_tcp_5007 = create_tcp_listener(INADDR_ANY, TCP_ESP32_PORT);
    fd_tcp_8080 = create_tcp_listener(INADDR_ANY, TCP_LEGACY_PORT);
    fd_ctrl     = create_tcp_listener(INADDR_LOOPBACK, TCP_CTRL_PORT);

    if (fd_udp < 0 || fd_tcp_5007 < 0 || fd_tcp_8080 < 0 || fd_ctrl < 0) {
        fprintf(stderr, "[TCP-GW] Khởi tạo socket thất bại!\n");
        if (fd_udp >= 0)      { close(fd_udp); }
        if (fd_tcp_5007 >= 0) { close(fd_tcp_5007); }
        if (fd_tcp_8080 >= 0) { close(fd_tcp_8080); }
        if (fd_ctrl >= 0)     { close(fd_ctrl); }
        return 1;
    }

    systemd_notify("READY=1");
    printf("[TCP-GW] Ready (Split-SHM Plane 1): UDP=%u | TCP=%u,%u | CTRL=127.0.0.1:%u\n",
           UDP_DISCOVERY_PORT, TCP_ESP32_PORT, TCP_LEGACY_PORT, TCP_CTRL_PORT);
    fflush(stdout);

    last_wd = monotonic_ms();

    while (g_running) {
        struct pollfd fds[POLL_FDS_CAP];
        nfds_t        nfds = 0U;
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

        idx_udp = nfds;
        fds[nfds].fd = fd_udp;      fds[nfds].events = POLLIN; fds[nfds].revents = 0; nfds++;
        idx_5007 = nfds;
        fds[nfds].fd = fd_tcp_5007; fds[nfds].events = POLLIN; fds[nfds].revents = 0; nfds++;
        idx_8080 = nfds;
        fds[nfds].fd = fd_tcp_8080; fds[nfds].events = POLLIN; fds[nfds].revents = 0; nfds++;
        idx_ctrl = nfds;
        fds[nfds].fd = fd_ctrl;     fds[nfds].events = POLLIN; fds[nfds].revents = 0; nfds++;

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

        rc = poll(fds, nfds, 1000);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("[TCP-GW] poll");
            break;
        }

        if (rc > 0) {
            nfds_t k;
            if (fds[idx_udp].revents & POLLIN) {
                handle_udp_discovery(fd_udp);
            }
            if (fds[idx_5007].revents & POLLIN) {
                accept_into_pool(fd_tcp_5007, g_esp_clients, MAX_ESP_CLIENTS, "TCP-5007");
            }
            if (fds[idx_8080].revents & POLLIN) {
                accept_into_pool(fd_tcp_8080, g_esp_clients, MAX_ESP_CLIENTS, "TCP-8080");
            }
            if (fds[idx_ctrl].revents & POLLIN) {
                accept_into_pool(fd_ctrl, g_ctrl_clients, MAX_CTRL_CLIENTS, "CTRL-9001");
            }

            for (k = esp_start; k < ctrl_start; k++) {
                if (fds[k].revents & (POLLIN | POLLERR | POLLHUP)) {
                    process_client_read(&g_esp_clients[esp_map[k - esp_start]], false);
                }
            }
            for (k = ctrl_start; k < nfds; k++) {
                if (fds[k].revents & (POLLIN | POLLERR | POLLHUP)) {
                    process_client_read(&g_ctrl_clients[ctrl_map[k - ctrl_start]], true);
                }
            }
        }

        now_ms = monotonic_ms();
        if ((now_ms - last_wd) >= WATCHDOG_PERIOD_MS) {
            systemd_notify("WATCHDOG=1");
            last_wd = now_ms;
        }
    }

    systemd_notify("STOPPING=1");
    for (i = 0U; i < MAX_ESP_CLIENTS; i++) {
        close_client(&g_esp_clients[i]);
    }
    for (i = 0U; i < MAX_CTRL_CLIENTS; i++) {
        close_client(&g_ctrl_clients[i]);
    }
    close(fd_udp);
    close(fd_tcp_5007);
    close(fd_tcp_8080);
    close(fd_ctrl);
    if (g_dgram_fd >= 0) {
        close(g_dgram_fd);
    }
    if (g_shm != NULL) {
        munmap((void *)g_shm, sizeof(ce224_shm_t));
    }
    if (g_shm_fd >= 0) {
        close(g_shm_fd);
    }
    printf("[TCP-GW] Đã thoát an toàn.\n");
    return 0;
}
