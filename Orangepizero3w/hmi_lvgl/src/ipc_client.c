/*
 * ipc_client.c — POSIX Shared Memory (Seqlock) + Unix Domain DGRAM Socket IPC
 *
 * Giao tiếp hai chiều với Database_manager.py:
 *   - Đọc dữ liệu cảm biến & mảng điểm biểu đồ trực tiếp từ /dev/shm/ce224_shm
 *     qua Seqlock (không khóa mutex xuyên tiến trình, đọc tốc độ RAM).
 *   - Gửi yêu cầu (CHART_REQ, MOTOR_CMD, MODE_CMD) qua /run/ce224_db.sock.
 *   - Nhận thông báo (SENSOR_UPD, CHART_READY, BTN <KEY>) qua /run/ce224_hmi.sock.
 */

#include "ce224_ipc.h"
#include "btn_irq.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>

#define SEQLOCK_MAX_RETRIES  64U

static int               g_shm_fd   = -1;
static ce224_shm_t      *g_shm      = NULL;
static int               g_sock_fd  = -1;

static bool try_attach_shm(void)
{
    struct stat st;
    void       *addr;

    if (g_shm != NULL) {
        return true;
    }

    g_shm_fd = shm_open(CE224_SHM_NAME, O_RDONLY, 0666);
    if (g_shm_fd < 0) {
        return false;
    }

    if (fstat(g_shm_fd, &st) != 0 || (size_t)st.st_size < sizeof(ce224_shm_t)) {
        close(g_shm_fd);
        g_shm_fd = -1;
        return false;
    }

    addr = mmap(NULL, sizeof(ce224_shm_t), PROT_READ, MAP_SHARED, g_shm_fd, 0);
    if (addr == MAP_FAILED) {
        close(g_shm_fd);
        g_shm_fd = -1;
        return false;
    }

    g_shm = (ce224_shm_t *)addr;
    return true;
}

int32_t ipc_init(void)
{
    struct sockaddr_un addr;
    int                flags;

    /* Thử gắn SHM ngay nếu Python đã tạo sẵn (nếu chưa sẽ tự gắn lại khi đọc) */
    (void)try_attach_shm();

    /* Tạo Unix Domain DGRAM socket lắng nghe từ Python và test tool */
    unlink(CE224_HMI_SOCK);
    g_sock_fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (g_sock_fd < 0) {
        perror("[IPC] socket");
        return -1;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, CE224_HMI_SOCK, sizeof(addr.sun_path) - 1U);

    if (bind(g_sock_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("[IPC] bind " CE224_HMI_SOCK);
        close(g_sock_fd);
        g_sock_fd = -1;
        return -1;
    }
    chmod(CE224_HMI_SOCK, 0666);

    flags = fcntl(g_sock_fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(g_sock_fd, F_SETFL, flags | O_NONBLOCK);
    }

    printf("[IPC] Socket %s sẵn sàng (SHM %s)\n",
           CE224_HMI_SOCK, g_shm ? "đã gắn" : "đang chờ Python");
    return 0;
}

void ipc_deinit(void)
{
    if (g_shm != NULL) {
        munmap((void *)g_shm, sizeof(ce224_shm_t));
        g_shm = NULL;
    }
    if (g_shm_fd >= 0) {
        close(g_shm_fd);
        g_shm_fd = -1;
    }
    if (g_sock_fd >= 0) {
        close(g_sock_fd);
        g_sock_fd = -1;
        unlink(CE224_HMI_SOCK);
    }
}

bool ipc_read_shm_snapshot(ce224_shm_t *out)
{
    uint32_t attempt;
    if (!out) {
        return false;
    }
    if (!try_attach_shm()) {
        return false;
    }

    /* Seqlock read loop với giới hạn số lần thử (bounded retry) */
    for (attempt = 0U; attempt < SEQLOCK_MAX_RETRIES; attempt++) {
        uint32_t seq1 = g_shm->seq;
        __sync_synchronize();

        if ((seq1 & 1U) != 0U) {
            /* Writer đang ghi — nhường CPU ngắn rồi thử lại */
            usleep(50U);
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

static int32_t send_db_msg(const char *msg)
{
    struct sockaddr_un dst;
    size_t             len;
    ssize_t            sent;

    if (g_sock_fd < 0 || !msg) {
        return -1;
    }

    memset(&dst, 0, sizeof(dst));
    dst.sun_family = AF_UNIX;
    strncpy(dst.sun_path, CE224_DB_SOCK, sizeof(dst.sun_path) - 1U);

    len  = strlen(msg);
    sent = sendto(g_sock_fd, msg, len, MSG_DONTWAIT,
                  (struct sockaddr *)&dst, sizeof(dst));
    if (sent < 0) {
        return -1;
    }
    return 0;
}

int32_t ipc_request_chart(ce224_chart_type_t type, const char *date_iso)
{
    char buf[96];
    const char *dstr = (date_iso && date_iso[0] != '\0') ? date_iso : "TODAY";
    (void)snprintf(buf, sizeof(buf), "CHART_REQ %u %s", (uint32_t)type, dstr);
    return send_db_msg(buf);
}

int32_t ipc_request_chart_time(ce224_chart_type_t type, uint8_t hh, uint8_t mm, uint8_t ss)
{
    char buf[64];
    (void)snprintf(buf, sizeof(buf), "CHART_REQ %u TIME %02u:%02u:%02u",
                   (uint32_t)type, (uint32_t)hh, (uint32_t)mm, (uint32_t)ss);
    return send_db_msg(buf);
}

int32_t ipc_request_chart_days(ce224_chart_type_t type, uint8_t days)
{
    char buf[48];
    uint8_t clamped = (days < 1U) ? 1U : ((days > 30U) ? 30U : days);
    (void)snprintf(buf, sizeof(buf), "CHART_REQ %u DAYS %u",
                   (uint32_t)type, (uint32_t)clamped);
    return send_db_msg(buf);
}

int32_t ipc_send_motor_cmd(uint32_t state, bool is_auto)
{
    char buf[64];
    (void)snprintf(buf, sizeof(buf), "MOTOR_CMD %u %s HMI",
                   state ? 1U : 0U, is_auto ? "AUTO" : "MANUAL");
    return send_db_msg(buf);
}

int32_t ipc_send_mode_cmd(bool is_auto)
{
    char buf[32];
    (void)snprintf(buf, sizeof(buf), "MODE_CMD %u HMI", is_auto ? 1U : 0U);
    return send_db_msg(buf);
}

bool ipc_poll_events(ipc_event_t *ev)
{
    char    buf[128];
    ssize_t n;

    if (g_sock_fd < 0 || !ev) {
        return false;
    }

    n = recvfrom(g_sock_fd, buf, sizeof(buf) - 1U, 0, NULL, NULL);
    if (n <= 0) {
        return false;
    }
    buf[n] = '\0';
    memset(ev, 0, sizeof(*ev));

    if (strncmp(buf, "SENSOR_UPD", 10U) == 0) {
        ev->type = IPC_EV_SENSOR_UPD;
        return true;
    }
    if (strncmp(buf, "CHART_READY", 11U) == 0) {
        ev->type = IPC_EV_CHART_READY;
        ev->arg0 = (uint32_t)strtoul(buf + 11U, NULL, 10);
        return true;
    }
    if (strncmp(buf, "CHART_ERR", 9U) == 0) {
        ev->type = IPC_EV_CHART_ERR;
        (void)snprintf(ev->text, sizeof(ev->text), "%.63s", buf + 9U);
        return true;
    }
    if (strncmp(buf, "BTN ", 4U) == 0) {
        const char *k = buf + 4U;
        ev->type = IPC_EV_BTN_INJECT;
        if (strncmp(k, "UP", 2U) == 0)        { ev->arg0 = (uint32_t)BTN_UP; }
        else if (strncmp(k, "DOWN", 4U) == 0) { ev->arg0 = (uint32_t)BTN_DOWN; }
        else if (strncmp(k, "OK", 2U) == 0)   { ev->arg0 = (uint32_t)BTN_OK; }
        else if (strncmp(k, "ESC", 3U) == 0)  { ev->arg0 = (uint32_t)BTN_ESC; }
        else                                  { ev->arg0 = (uint32_t)BTN_NONE; }
        return (ev->arg0 != (uint32_t)BTN_NONE);
    }
    if (strncmp(buf, "PING", 4U) == 0) {
        ev->type = IPC_EV_PING;
        return true;
    }
    return false;
}
