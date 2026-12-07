/*
 * btn_irq.c — Hardware Edge Interrupt GPIO Button Driver (libgpiod v2 + poll)
 *
 * Cơ chế hoạt động:
 *   - Mở /dev/gpiochip0 và request cùng lúc 4 chân UP/DOWN/OK/ESC với:
 *       * Direction: INPUT
 *       * Bias: GPIOD_LINE_BIAS_PULL_UP (điện trở kéo lên nội bộ)
 *       * Active-Low: true (nhấn xuống GND = ACTIVE)
 *       * Edge: GPIOD_LINE_EDGE_RISING (tương ứng sườn xuống vật lý 3.3V -> GND)
 *       * Debounce: 20,000 µs (20 ms chống dội phím ngay trong Linux Kernel)
 *   - Thread riêng gọi poll() trên [gpio_fd, stop_pipe_rd]:
 *       * Khi không nhấn phím, thread ngủ hoàn toàn trong kernel (0% CPU).
 *       * Khi ngắt xảy ra, lọc thêm lớp Software Guard (80 ms) và đẩy sự kiện
 *         vào static ring buffer bảo vệ bởi pthread_mutex_t.
 */

#include "btn_irq.h"

#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <pthread.h>
#include <gpiod.h>

#define BTN_COUNT          4U
#define BTN_QUEUE_CAP      32U
#define BTN_EVENT_BUF_CAP  16U

typedef struct {
    struct gpiod_chip             *chip;
    struct gpiod_line_request     *req;
    struct gpiod_edge_event_buffer *ev_buf;
    int                            gpio_fd;
    int                            stop_pipe[2];
    pthread_t                      thread;
    bool                           thread_started;
    volatile bool                  running;

    unsigned int                   offsets[BTN_COUNT];
    btn_id_t                       ids[BTN_COUNT];
    uint32_t                       cooldown_ms;
    uint64_t                       last_press_ms[BTN_COUNT];

    /* Static ring buffer (không dùng malloc) */
    pthread_mutex_t                q_lock;
    btn_event_t                    queue[BTN_QUEUE_CAP];
    uint32_t                       q_head;
    uint32_t                       q_tail;
    uint32_t                       q_count;
} btn_ctx_t;

static btn_ctx_t g_btn = {
    .gpio_fd   = -1,
    .stop_pipe = { -1, -1 },
    .q_lock    = PTHREAD_MUTEX_INITIALIZER,
};

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return ((uint64_t)ts.tv_sec * 1000ULL) + ((uint64_t)ts.tv_nsec / 1000000ULL);
}

static void queue_push(btn_id_t id, uint64_t ts_ms)
{
    pthread_mutex_lock(&g_btn.q_lock);
    if (g_btn.q_count < BTN_QUEUE_CAP) {
        g_btn.queue[g_btn.q_tail].id           = id;
        g_btn.queue[g_btn.q_tail].timestamp_ms = ts_ms;
        g_btn.q_tail = (g_btn.q_tail + 1U) % BTN_QUEUE_CAP;
        g_btn.q_count++;
    }
    pthread_mutex_unlock(&g_btn.q_lock);
}

static int32_t find_offset_index(unsigned int offset)
{
    uint32_t i;
    for (i = 0U; i < BTN_COUNT; i++) {
        if (g_btn.offsets[i] == offset) {
            return (int32_t)i;
        }
    }
    return -1;
}

static void handle_gpio_readable(void)
{
    int ret = gpiod_line_request_read_edge_events(g_btn.req, g_btn.ev_buf,
                                                  BTN_EVENT_BUF_CAP);
    if (ret <= 0) {
        return;
    }

    size_t n_ev = gpiod_edge_event_buffer_get_num_events(g_btn.ev_buf);
    uint64_t now_ms = monotonic_ms();
    size_t i;

    for (i = 0U; i < n_ev; i++) {
        struct gpiod_edge_event *ev = gpiod_edge_event_buffer_get_event(g_btn.ev_buf,
                                                                        (unsigned long)i);
        if (!ev) {
            continue;
        }
        unsigned int off = gpiod_edge_event_get_line_offset(ev);
        int32_t idx = find_offset_index(off);
        if (idx < 0) {
            continue;
        }
        if ((now_ms - g_btn.last_press_ms[idx]) >= (uint64_t)g_btn.cooldown_ms) {
            g_btn.last_press_ms[idx] = now_ms;
            queue_push(g_btn.ids[idx], now_ms);
        }
    }
}

static void *btn_irq_thread_fn(void *arg)
{
    (void)arg;
    struct pollfd fds[2];
    fds[0].fd      = g_btn.gpio_fd;
    fds[0].events  = POLLIN;
    fds[0].revents = 0;

    fds[1].fd      = g_btn.stop_pipe[0];
    fds[1].events  = POLLIN;
    fds[1].revents = 0;

    while (g_btn.running) {
        int rc = poll(fds, 2U, 1000);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("[BTN] poll");
            break;
        }
        if (rc == 0) {
            continue;
        }
        if ((fds[1].revents & POLLIN) != 0) {
            uint8_t dummy = 0U;
            ssize_t r = read(g_btn.stop_pipe[0], &dummy, sizeof(dummy));
            (void)r;
            break;
        }
        if ((fds[0].revents & POLLIN) != 0) {
            handle_gpio_readable();
        }
    }
    return NULL;
}

int32_t btn_irq_init(const btn_config_t *cfg)
{
    const char                  *chip_path   = "/dev/gpiochip0";
    uint32_t                     debounce_us = 20000U;
    uint32_t                     cooldown_ms = 80U;
    struct gpiod_line_settings  *settings    = NULL;
    struct gpiod_line_config    *line_cfg    = NULL;
    struct gpiod_request_config *req_cfg     = NULL;
    int32_t                      rc          = -1;

    if (!cfg) {
        return -1;
    }

    if (cfg->gpiochip_path) {
        chip_path = cfg->gpiochip_path;
    }
    if (cfg->debounce_us > 0U) {
        debounce_us = cfg->debounce_us;
    }
    if (cfg->cooldown_ms > 0U) {
        cooldown_ms = cfg->cooldown_ms;
    }

    g_btn.offsets[0] = (unsigned int)cfg->pin_up;
    g_btn.offsets[1] = (unsigned int)cfg->pin_down;
    g_btn.offsets[2] = (unsigned int)cfg->pin_ok;
    g_btn.offsets[3] = (unsigned int)cfg->pin_esc;

    g_btn.ids[0] = BTN_UP;
    g_btn.ids[1] = BTN_DOWN;
    g_btn.ids[2] = BTN_OK;
    g_btn.ids[3] = BTN_ESC;

    g_btn.cooldown_ms = cooldown_ms;
    memset(g_btn.last_press_ms, 0, sizeof(g_btn.last_press_ms));
    g_btn.q_head  = 0U;
    g_btn.q_tail  = 0U;
    g_btn.q_count = 0U;

    if (pipe(g_btn.stop_pipe) != 0) {
        perror("[BTN] pipe");
        return -1;
    }

    g_btn.chip = gpiod_chip_open(chip_path);
    if (!g_btn.chip) {
        fprintf(stderr, "[BTN] Không mở được %s: %s\n", chip_path, strerror(errno));
        goto fail;
    }

    settings = gpiod_line_settings_new();
    line_cfg = gpiod_line_config_new();
    req_cfg  = gpiod_request_config_new();
    g_btn.ev_buf = gpiod_edge_event_buffer_new(BTN_EVENT_BUF_CAP);
    if (!settings || !line_cfg || !req_cfg || !g_btn.ev_buf) {
        fprintf(stderr, "[BTN] Lỗi khởi tạo libgpiod v2 structs\n");
        goto fail;
    }

    if (gpiod_line_settings_set_direction(settings, GPIOD_LINE_DIRECTION_INPUT) < 0 ||
        gpiod_line_settings_set_bias(settings, GPIOD_LINE_BIAS_PULL_UP) < 0 ||
        gpiod_line_settings_set_edge_detection(settings, GPIOD_LINE_EDGE_RISING) < 0) {
        fprintf(stderr, "[BTN] Không cấu hình được Pull-Up / Edge Interrupt: %s\n",
                strerror(errno));
        goto fail;
    }
    gpiod_line_settings_set_active_low(settings, true);
    gpiod_line_settings_set_debounce_period_us(settings, (unsigned long)debounce_us);

    if (gpiod_line_config_add_line_settings(line_cfg, g_btn.offsets,
                                            BTN_COUNT, settings) < 0) {
        fprintf(stderr, "[BTN] gpiod_line_config_add_line_settings lỗi: %s\n",
                strerror(errno));
        goto fail;
    }

    gpiod_request_config_set_consumer(req_cfg, "ce224_btn");

    g_btn.req = gpiod_chip_request_lines(g_btn.chip, req_cfg, line_cfg);
    if (!g_btn.req) {
        fprintf(stderr,
                "[BTN] Không request được 4 chân nút [%u,%u,%u,%u] trên %s: %s\n",
                g_btn.offsets[0], g_btn.offsets[1], g_btn.offsets[2], g_btn.offsets[3],
                chip_path, strerror(errno));
        goto fail;
    }

    g_btn.gpio_fd = gpiod_line_request_get_fd(g_btn.req);
    if (g_btn.gpio_fd < 0) {
        fprintf(stderr, "[BTN] gpiod_line_request_get_fd lỗi\n");
        goto fail;
    }

    g_btn.running = true;
    if (pthread_create(&g_btn.thread, NULL, btn_irq_thread_fn, NULL) != 0) {
        perror("[BTN] pthread_create");
        g_btn.running = false;
        goto fail;
    }
    g_btn.thread_started = true;
    rc = 0;

    printf("[BTN] IRQ+PU+Debounce OK: UP=%u DOWN=%u OK=%u ESC=%u (debounce=%u us)\n",
           g_btn.offsets[0], g_btn.offsets[1], g_btn.offsets[2], g_btn.offsets[3],
           debounce_us);

fail:
    if (req_cfg)  { gpiod_request_config_free(req_cfg); }
    if (line_cfg) { gpiod_line_config_free(line_cfg); }
    if (settings) { gpiod_line_settings_free(settings); }

    if (rc < 0) {
        btn_irq_deinit();
    }
    return rc;
}

void btn_irq_deinit(void)
{
    if (g_btn.thread_started) {
        uint8_t sig = 1U;
        g_btn.running = false;
        if (g_btn.stop_pipe[1] >= 0) {
            ssize_t w = write(g_btn.stop_pipe[1], &sig, sizeof(sig));
            (void)w;
        }
        pthread_join(g_btn.thread, NULL);
        g_btn.thread_started = false;
    }
    if (g_btn.stop_pipe[0] >= 0) { close(g_btn.stop_pipe[0]); g_btn.stop_pipe[0] = -1; }
    if (g_btn.stop_pipe[1] >= 0) { close(g_btn.stop_pipe[1]); g_btn.stop_pipe[1] = -1; }
    if (g_btn.ev_buf) { gpiod_edge_event_buffer_free(g_btn.ev_buf); g_btn.ev_buf = NULL; }
    if (g_btn.req)    { gpiod_line_request_release(g_btn.req); g_btn.req = NULL; }
    if (g_btn.chip)   { gpiod_chip_close(g_btn.chip); g_btn.chip = NULL; }
    g_btn.gpio_fd = -1;
}

bool btn_irq_pop(btn_event_t *out)
{
    bool has_ev = false;
    if (!out) {
        return false;
    }
    pthread_mutex_lock(&g_btn.q_lock);
    if (g_btn.q_count > 0U) {
        *out = g_btn.queue[g_btn.q_head];
        g_btn.q_head = (g_btn.q_head + 1U) % BTN_QUEUE_CAP;
        g_btn.q_count--;
        has_ev = true;
    }
    pthread_mutex_unlock(&g_btn.q_lock);
    return has_ev;
}

void btn_irq_inject(btn_id_t id)
{
    if (id != BTN_NONE) {
        queue_push(id, monotonic_ms());
    }
}

const char *btn_id_name(btn_id_t id)
{
    switch (id) {
    case BTN_UP:   return "UP";
    case BTN_DOWN: return "DOWN";
    case BTN_OK:   return "OK";
    case BTN_ESC:  return "ESC";
    case BTN_NONE:
    default:       return "NONE";
    }
}
