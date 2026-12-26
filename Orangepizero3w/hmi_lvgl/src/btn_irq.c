/*
 * ============================================================================
 * FILE: btn_irq.c
 * VAI TRÒ: Cài đặt chi tiết Driver nút nhấn vật lý 2 Backend (Dual-Backend):
 *          (1) Linux Input Subsystem (evdev / gpio-keys DT Overlay) và
 *          (2) libgpiod v2 Hardware Edge Interrupt (dự phòng chuẩn).
 *
 * KIẾN TRÚC ĐA LUỒNG (PRODUCER - CONSUMER):
 *   [Phần cứng 4 nút nhấn PD1..PD4]
 *          | (Ngắt cạnh phần cứng -> Linux Kernel)
 *          v
 *   [Luồng nền: btn_irq_thread_fn] -- ngủ 0% CPU trong poll(fds, 2, 1000)
 *          | (Đọc evdev hoặc libgpiod v2 + lọc cooldown 80ms)
 *          | queue_push() [khóa Mutex q_lock]
 *          v
 *   [Static Ring Buffer: queue[32]]  <-- cũng nhận nút giả lập từ btn_irq_inject()
 *          | btn_irq_pop() [khóa Mutex q_lock]
 *          v
 *   [Luồng chính: main() / LVGL UI]
 *
 * CƠ CHẾ ĐÁNH THỨC TẮT AN TOÀN (SELF-PIPE TRICK):
 *   - stop_pipe[0] (đầu đọc) được đưa vào mảng poll() cùng với fd phần cứng.
 *   - Khi btn_irq_deinit() muốn thoát, nó ghi 1 byte vào stop_pipe[1] (đầu ghi).
 *   - Kernel đánh thức poll() ngay lập tức (< 1 ms), luồng nền thoát vòng lặp
 *     mà không phải chờ hết timeout 1000 ms -> pthread_join() dừng sạch sẽ.
 *
 * PHẦN CỨNG TƯƠNG TÁC:
 *   - /dev/input/eventX  (khi bật DT Overlay ce224-gpio-keys.dts)
 *   - /dev/gpiochip0     (Allwinner A733 / sun60iw2, chân PD1=97..PD4=100)
 *   - Mắc nút kéo xuống đất (Active-Low) kết hợp Pull-Up nội 3.3V trên SoC.
 * ============================================================================
 */

#include "btn_irq.h"

#include <errno.h>        /* Biến errno và mã lỗi hệ thống (EINTR, ...) */
#include <fcntl.h>        /* Cờ mở file/pipe: O_RDONLY, O_NONBLOCK, O_CLOEXEC */
#include <gpiod.h>        /* Thư viện libgpiod v2 điều khiển GPIO chuẩn mới trên Linux */
#include <linux/input.h>  /* struct input_event, EV_KEY, KEY_UP/DOWN/ENTER/OK/ESC */
#include <poll.h>         /* Hàm poll() và struct pollfd chờ sự kiện I/O 0% CPU */
#include <pthread.h>      /* Đa luồng POSIX: pthread_t, pthread_mutex_t */
#include <stdio.h>        /* printf, fprintf, perror */
#include <string.h>       /* memset, strerror */
#include <time.h>         /* clock_gettime, CLOCK_MONOTONIC, struct timespec */
#include <unistd.h>       /* read, write, close, pipe2 */

/*
 * ----------------------------------------------------------------------------
 * HẰNG SỐ CẤU HÌNH BỘ ĐỆM TĨNH (KHÔNG CẤP PHÁT ĐỘNG MALLOC)
 * ----------------------------------------------------------------------------
 */
#define BTN_COUNT          4U   /* Tổng số nút nhấn vật lý trên bảng mạch HMI (UP, DOWN, OK, ESC) */
#define BTN_QUEUE_CAP      32U  /* Sức chứa hàng đợi vòng FIFO (đủ chứa 32 lần bấm liên tiếp) */
#define BTN_EVENT_BUF_CAP  16U  /* Số sự kiện đọc tối đa trong 1 lần gọi syscall read / libgpiod */

/*
 * ----------------------------------------------------------------------------
 * STRUCT: btn_ctx_t
 * Mục đích: Gom toàn bộ trạng thái nội bộ (context) của driver nút nhấn vào
 *           một cấu trúc tĩnh duy nhất để quản lý tập trung và dễ reset.
 * ----------------------------------------------------------------------------
 */
typedef struct {
    /* Backend 1: Linux Input Subsystem (evdev / gpio-keys DT overlay) */
    bool                            use_evdev;  /* true = đang dùng evdev; false = đang dùng libgpiod v2 */
    int                             evdev_fd;   /* File descriptor của /dev/input/eventX (-1 nếu chưa mở) */

    /* Backend 2: libgpiod v2 hardware edge interrupt */
    struct gpiod_chip              *chip;       /* Tay cầm tới /dev/gpiochip0 mở qua gpiod_chip_open() */
    struct gpiod_line_request      *req;        /* Yêu cầu sở hữu độc quyền 4 chân GPIO đầu vào + ngắt */
    struct gpiod_edge_event_buffer *ev_buf;     /* Bộ đệm nhận các sự kiện ngắt cạnh từ kernel */
    int                             gpio_fd;    /* File descriptor ngắt cạnh lấy từ req để đưa vào poll() */

    /* Đồng bộ & vòng đời luồng nền */
    int                             stop_pipe[2];   /* Ống dẫn tự đánh thức: [0]=đầu đọc trong poll, [1]=đầu ghi dừng */
    pthread_t                       thread;         /* Định danh luồng nền btn_irq_thread_fn */
    bool                            thread_started; /* Cờ đánh dấu luồng đã khởi chạy để biết có cần pthread_join() */
    volatile bool                   running;        /* Cờ chạy vòng lặp (volatile để tránh trình biên dịch tối ưu cache thanh ghi) */

    /* Bảng ánh xạ chân GPIO <-> mã nút và bộ lọc chống nhấn đúp phần mềm */
    unsigned int                    offsets[BTN_COUNT];       /* Số line offset thực tế của 4 nút trên gpiochip */
    btn_id_t                        ids[BTN_COUNT];           /* Mã nút logic tương ứng theo chỉ số 0..3 */
    uint32_t                        cooldown_ms;              /* Thời gian chờ tối thiểu giữa 2 lần bấm cùng 1 nút (ms) */
    uint64_t                        last_press_ms[BTN_COUNT]; /* Mốc thời gian bấm hợp lệ gần nhất của từng nút (ms) */

    /* Static ring buffer (hàng đợi vòng tĩnh, tuyệt đối không dùng malloc) */
    pthread_mutex_t                 q_lock;               /* Khóa Mutex bảo vệ hàng đợi khỏi Race Condition giữa 2 luồng */
    btn_event_t                     queue[BTN_QUEUE_CAP]; /* Mảng cố định chứa các sự kiện nút nhấn đang chờ xử lý */
    uint32_t                        q_head;               /* Chỉ số vị trí ĐỌC tiếp theo (Consumer pop từ đây) */
    uint32_t                        q_tail;               /* Chỉ số vị trí GHI tiếp theo (Producer push vào đây) */
    uint32_t                        q_count;              /* Số phần tử hiện có trong hàng đợi (0 .. BTN_QUEUE_CAP) */
} btn_ctx_t;

/*
 * Biến toàn cục tĩnh (file-scope) lưu trạng thái duy nhất của module nút nhấn.
 * Khởi tạo sẵn các fd = -1 (chưa mở) và Mutex bằng macro tĩnh của POSIX.
 */
static btn_ctx_t g_btn = {
    .evdev_fd  = -1,                         /* Chưa mở thiết bị evdev */
    .gpio_fd   = -1,                         /* Chưa có fd sự kiện GPIO */
    .stop_pipe = { -1, -1 },                 /* Chưa tạo ống dẫn stop_pipe */
    .q_lock    = PTHREAD_MUTEX_INITIALIZER,  /* Khởi tạo tĩnh khóa Mutex cho hàng đợi */
};

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: monotonic_ms
 * Mục đích: Đọc đồng hồ đơn điệu CLOCK_MONOTONIC đổi sang đơn vị mili-giây.
 * Tại sao dùng CLOCK_MONOTONIC thay vì CLOCK_REALTIME?
 *   - Đồng hồ hệ thống (REALTIME) có thể nhảy tiến/lùi khi đồng bộ giờ NTP,
 *     làm sai lệch phép trừ tính cooldown 80 ms.
 *   - CLOCK_MONOTONIC chỉ tăng đều đặn từ lúc boot, miễn nhiễm với NTP.
 * @return   Số mili-giây đã trôi qua (0 nếu syscall lỗi).
 * ----------------------------------------------------------------------------
 */
static uint64_t monotonic_ms(void)
{
    struct timespec ts;  /* Chứa giây (tv_sec) và nano-giây (tv_nsec) */
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;     /* Fallback an toàn nếu gọi đồng hồ kernel thất bại */
    }
    /* Đổi giây -> ms (* 1000) và nano-giây -> ms (/ 1,000,000), dùng uint64_t tránh tràn số */
    return ((uint64_t)ts.tv_sec * 1000ULL) + ((uint64_t)ts.tv_nsec / 1000000ULL);
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: queue_push
 * Mục đích: Đưa 1 sự kiện nhấn nút vào cuối hàng đợi vòng tĩnh (Ring Buffer)
 *           một cách an toàn đa luồng (Thread-Safe).
 * Cơ chế:   Nếu hàng đợi đã đầy (q_count == BTN_QUEUE_CAP), sự kiện mới bị
 *           bỏ qua có kiểm soát (drop-tail) để không ghi đè dữ liệu cũ chưa đọc.
 * @param id     Mã nút nhấn logic.
 * @param ts_ms  Dấu thời gian lúc phát hiện nhấn nút (ms).
 * ----------------------------------------------------------------------------
 */
static void queue_push(btn_id_t id, uint64_t ts_ms)
{
    pthread_mutex_lock(&g_btn.q_lock);  /* Chiếm khóa Mutex: chỉ 1 luồng được chạm vào queue tại 1 thời điểm */
    if (g_btn.q_count < BTN_QUEUE_CAP) {
        g_btn.queue[g_btn.q_tail].id           = id;     /* Ghi mã nút vào vị trí đuôi (tail) */
        g_btn.queue[g_btn.q_tail].timestamp_ms = ts_ms;  /* Ghi dấu thời gian nhấn nút */
        /* Tăng chỉ số đuôi theo vòng tròn: khi đến 32 sẽ quay về 0 nhờ phép chia lấy dư % */
        g_btn.q_tail = (g_btn.q_tail + 1U) % BTN_QUEUE_CAP;
        g_btn.q_count++;  /* Tăng bộ đếm số sự kiện đang chờ */
    }
    pthread_mutex_unlock(&g_btn.q_lock);  /* Nhả khóa Mutex ngay sau khi thao tác xong */
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: find_offset_index
 * Mục đích: Tra ngược từ số chân GPIO vật lý (line offset) trả về bởi libgpiod
 *           sang chỉ số mảng nội bộ (0..3) để biết đó là nút UP/DOWN/OK/ESC.
 * @param offset  Số offset của chân GPIO vừa phát sinh ngắt cạnh.
 * @return        Chỉ số 0..3 nếu khớp; -1 nếu không thuộc 4 nút cấu hình.
 * ----------------------------------------------------------------------------
 */
static int32_t find_offset_index(unsigned int offset)
{
    uint32_t i;
    /* Vòng lặp hữu hạn đúng BTN_COUNT (4) phần tử */
    for (i = 0U; i < BTN_COUNT; i++) {
        if (g_btn.offsets[i] == offset) {
            return (int32_t)i;  /* Tìm thấy: trả về vị trí trong mảng ids[] & last_press_ms[] */
        }
    }
    return -1;  /* Không khớp bất kỳ nút nào */
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: handle_evdev_readable
 * Mục đích: Xử lý khi poll() báo /dev/input/eventX có dữ liệu mới (Backend 1).
 * Cơ chế:
 *   - Đọc 1 lô tối đa 16 struct input_event từ kernel trong 1 syscall read().
 *   - Lọc đúng loại sự kiện phím (EV_KEY) và đúng hành động NHẤN XUỐNG (value == 1).
 *     (Lưu ý trong Linux evdev: value == 0 là nhả nút, 1 là nhấn xuống, 2 là giữ đè lặp).
 *   - Áp dụng bộ lọc phần mềm cooldown_ms để chống rung dội tiếp điểm lần 2.
 * ----------------------------------------------------------------------------
 */
static void handle_evdev_readable(void)
{
    struct input_event evs[BTN_EVENT_BUF_CAP];  /* Bộ đệm cục bộ trên stack chứa tối đa 16 sự kiện evdev */
    ssize_t            n = read(g_btn.evdev_fd, evs, sizeof(evs));  /* Đọc không chặn từ kernel input queue */
    size_t             count;
    size_t             i;
    uint64_t           now_ms;

    if (n <= 0) {
        return;  /* Không có dữ liệu (EAGAIN) hoặc lỗi đọc -> bỏ qua */
    }
    /* Tính số lượng phần tử struct input_event đầy đủ vừa đọc được */
    count  = (size_t)n / sizeof(struct input_event);
    now_ms = monotonic_ms();  /* Lấy mốc thời gian 1 lần cho cả lô sự kiện */

    for (i = 0U; i < count; i++) {
        btn_id_t bid = BTN_NONE;
        int32_t  idx = -1;

        /* Chỉ quan tâm sự kiện phím bấm (EV_KEY) ở cạnh nhấn xuống (value == 1) */
        if (evs[i].type != EV_KEY || evs[i].value != 1) {
            continue;  /* Bỏ qua EV_SYN (đồng bộ), nhả nút (0), hoặc tự lặp (2) */
        }
        /* Ánh xạ mã phím chuẩn Linux sang mã nút logic của HMI CE224 */
        switch (evs[i].code) {
        case KEY_UP:    bid = BTN_UP;   idx = 0; break;  /* Phím mũi tên lên */
        case KEY_DOWN:  bid = BTN_DOWN; idx = 1; break;  /* Phím mũi tên xuống */
        case KEY_ENTER:                                  /* Chấp nhận cả KEY_ENTER lẫn KEY_OK */
        case KEY_OK:    bid = BTN_OK;   idx = 2; break;  /* Phím xác nhận */
        case KEY_ESC:   bid = BTN_ESC;  idx = 3; break;  /* Phím thoát / quay lại */
        default:        bid = BTN_NONE; idx = -1; break; /* Bỏ qua mọi mã phím lạ khác */
        }
        if (bid != BTN_NONE && idx >= 0) {
            /* Lớp bảo vệ phần mềm (SW Guard): chỉ nhận nếu đã qua đủ cooldown_ms từ lần nhấn trước */
            if ((now_ms - g_btn.last_press_ms[idx]) >= (uint64_t)g_btn.cooldown_ms) {
                g_btn.last_press_ms[idx] = now_ms;  /* Cập nhật mốc nhấn gần nhất cho nút này */
                queue_push(bid, now_ms);            /* Đẩy sự kiện vào hàng đợi cho luồng LVGL */
            }
        }
    }
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: handle_gpio_readable
 * Mục đích: Xử lý khi poll() báo fd của libgpiod v2 có ngắt cạnh mới (Backend 2).
 * Cơ chế:
 *   - Đọc tối đa 16 sự kiện cạnh từ kernel vào g_btn.ev_buf.
 *   - Duyệt từng sự kiện, lấy số chân GPIO (line offset) phát sinh ngắt,
 *     tra chỉ số nút, kiểm tra cửa sổ cooldown_ms rồi đẩy vào hàng đợi vòng.
 * ----------------------------------------------------------------------------
 */
static void handle_gpio_readable(void)
{
    /* Đọc lô sự kiện ngắt cạnh từ kernel FIFO vào bộ đệm ev_buf */
    int      ret = gpiod_line_request_read_edge_events(g_btn.req, g_btn.ev_buf,
                                                       BTN_EVENT_BUF_CAP);
    size_t   n_ev;
    uint64_t now_ms;
    size_t   i;

    if (ret <= 0) {
        return;  /* Không có sự kiện hoặc đọc lỗi */
    }

    /* Lấy chính xác số lượng sự kiện hiện đang nằm trong ev_buf */
    n_ev   = gpiod_edge_event_buffer_get_num_events(g_btn.ev_buf);
    now_ms = monotonic_ms();

    for (i = 0U; i < n_ev; i++) {
        /* Lấy con trỏ tới sự kiện ngắt cạnh thứ i trong bộ đệm (chỉ đọc, không cần free) */
        struct gpiod_edge_event *ev = gpiod_edge_event_buffer_get_event(g_btn.ev_buf,
                                                                        (unsigned long)i);
        unsigned int off;
        int32_t      idx;

        if (!ev) {
            continue;
        }
        /* Hỏi xem chân GPIO (offset) nào vừa chuyển mức gây ra ngắt này */
        off = gpiod_edge_event_get_line_offset(ev);
        idx = find_offset_index(off);
        if (idx < 0) {
            continue;  /* Offset lạ không nằm trong danh sách 4 nút -> bỏ qua */
        }
        /* Bộ lọc phần mềm cooldown_ms (bổ trợ thêm sau lớp lọc 20ms của kernel) */
        if ((now_ms - g_btn.last_press_ms[idx]) >= (uint64_t)g_btn.cooldown_ms) {
            g_btn.last_press_ms[idx] = now_ms;        /* Lưu thời điểm nhấn hợp lệ */
            queue_push(g_btn.ids[idx], now_ms);       /* Đưa vào hàng đợi vòng cho LVGL */
        }
    }
}

/*
 * ----------------------------------------------------------------------------
 * HÀM LUỒNG NỀN: btn_irq_thread_fn
 * Mục đích: Vòng lặp chính của luồng đọc nút nhấn chạy song song với LVGL.
 * Kiến trúc 0% CPU:
 *   - Dùng syscall poll() theo dõi đồng thời 2 file descriptor:
 *       fds[0]: Nguồn sự kiện phần cứng (evdev_fd hoặc gpio_fd)
 *       fds[1]: Đầu đọc stop_pipe[0] để nhận lệnh dừng ngay lập tức từ deinit()
 *   - Trong lúc không có ai bấm nút, nhân Linux đưa luồng này vào trạng thái
 *     SLEEP hoàn toàn (tiêu thụ ~0% CPU), chỉ đánh thức khi có ngắt điện áp
 *     trên chân GPIO hoặc có tín hiệu tắt chương trình.
 * @param arg  Tham số truyền vào pthread (không dùng).
 * @return     Luôn trả về NULL khi luồng kết thúc.
 * ----------------------------------------------------------------------------
 */
static void *btn_irq_thread_fn(void *arg)
{
    struct pollfd fds[2];  /* Mảng 2 nguồn sự kiện giao cho kernel giám sát */
    (void)arg;             /* Tránh cảnh báo -Wunused-parameter của trình biên dịch */

    /* Kênh 0: File descriptor của nút nhấn (tùy backend evdev hay libgpiod v2) */
    fds[0].fd      = g_btn.use_evdev ? g_btn.evdev_fd : g_btn.gpio_fd;
    fds[0].events  = POLLIN;  /* Đánh thức khi có dữ liệu sẵn sàng để đọc */
    fds[0].revents = 0;       /* Kernel sẽ điền kết quả sự kiện vào trường này */

    /* Kênh 1: Đầu đọc của ống dẫn stop_pipe (dùng để đánh thức thoát luồng tức thì) */
    fds[1].fd      = g_btn.stop_pipe[0];
    fds[1].events  = POLLIN;
    fds[1].revents = 0;

    while (g_btn.running) {
        /*
         * Ngủ tại kernel tối đa 1000 ms chờ 1 trong 2 fd sẵn sàng đọc.
         * Timeout 1000 ms đóng vai trò lưới an toàn để tự kiểm tra lại cờ g_btn.running.
         */
        int rc = poll(fds, 2U, 1000);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;  /* Bị ngắt tạm bởi tín hiệu POSIX (SIGINT/SIGTERM) -> kiểm tra lại vòng lặp */
            }
            perror("[BTN] poll");
            break;  /* Lỗi hệ thống thực sự -> thoát luồng để tránh vòng lặp vô hạn */
        }
        if (rc == 0) {
            continue;  /* Hết 1000 ms mà không ai bấm nút -> quay lại đầu vòng lặp kiểm tra running */
        }
        /* Ưu tiên kiểm tra kênh stop_pipe trước: nếu có lệnh dừng thì thoát ngay */
        if ((fds[1].revents & POLLIN) != 0) {
            uint8_t dummy = 0U;
            ssize_t r = read(g_btn.stop_pipe[0], &dummy, sizeof(dummy));  /* Rút sạch byte đánh thức */
            (void)r;
            break;  /* Thoát khỏi vòng lặp while để kết thúc luồng sạch sẽ */
        }
        /* Nếu có sự kiện phần cứng trên kênh 0 -> gọi bộ xử lý tương ứng với backend đang chạy */
        if ((fds[0].revents & POLLIN) != 0) {
            if (g_btn.use_evdev) {
                handle_evdev_readable();  /* Đọc struct input_event từ /dev/input/eventX */
            } else {
                handle_gpio_readable();   /* Đọc ngắt cạnh từ libgpiod v2 */
            }
        }
    }
    return NULL;
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: btn_irq_init
 * Mục đích: Khởi tạo toàn bộ tài nguyên cho driver nút nhấn (Dual-Backend).
 * Quy trình:
 *   1. Xóa sạch cấu trúc g_btn, khởi tạo Mutex và ánh xạ 4 mã nút logic.
 *   2. Tạo stop_pipe không chặn (O_CLOEXEC | O_NONBLOCK).
 *   3. Nếu cfg->evdev_path hợp lệ: thử mở /dev/input/eventX. Thành công -> chạy
 *      luồng nền chế độ evdev và kết thúc sớm. Thất bại -> in cảnh báo và fallback.
 *   4. Chế độ libgpiod v2: mở /dev/gpiochip0, cấu hình 4 chân INPUT + PULL_UP +
 *      ACTIVE_LOW + EDGE_RISING + DEBOUNCE 20ms.
 *      (Giải thích mạch điện: bình thường kéo lên 3.3V -> do active_low=true nên
 *       mức logic là 0/INACTIVE; khi nhấn nối xuống GND 0V -> mức logic nhảy lên
 *       1/ACTIVE, tương ứng sườn lên logic GPIOD_LINE_EDGE_RISING!).
 *   5. Lấy gpio_fd, tạo ev_buf và khởi chạy luồng nền btn_irq_thread_fn.
 * @param cfg  Cấu hình chân GPIO, thời gian debounce và đường dẫn evdev.
 * @return     0 nếu thành công; -1 nếu thất bại (tự động dọn dẹp tài nguyên).
 * ----------------------------------------------------------------------------
 */
int32_t btn_irq_init(const btn_config_t *cfg)
{
    const char                  *chip_path;
    uint32_t                     debounce_us;
    struct gpiod_line_settings  *settings = NULL;  /* Cấu hình chung áp cho cả 4 chân */
    struct gpiod_line_config    *line_cfg = NULL;  /* Bảng gán settings cho từng offset */
    struct gpiod_request_config *req_cfg  = NULL;  /* Thông tin tên tiến trình sở hữu (consumer) */
    int32_t                      rc       = -1;    /* Mặc định coi là lỗi cho tới khi hoàn tất bước cuối */

    if (!cfg) {
        return -1;  /* Kiểm tra con trỏ NULL đầu vào */
    }

    /* Đưa toàn bộ trạng thái g_btn về 0 và gán các fd về -1 (trạng thái chưa mở) */
    memset(&g_btn, 0, sizeof(g_btn));
    g_btn.evdev_fd     = -1;
    g_btn.gpio_fd      = -1;
    g_btn.stop_pipe[0] = -1;
    g_btn.stop_pipe[1] = -1;
    pthread_mutex_init(&g_btn.q_lock, NULL);  /* Khởi tạo Mutex bảo vệ hàng đợi vòng */

    /* Nếu người dùng truyền cooldown_ms == 0 thì dùng mặc định an toàn 80 ms */
    g_btn.cooldown_ms = (cfg->cooldown_ms > 0U) ? cfg->cooldown_ms : 80U;
    /* Cố định thứ tự ánh xạ 4 nút theo chỉ số mảng 0..3 */
    g_btn.ids[0] = BTN_UP;
    g_btn.ids[1] = BTN_DOWN;
    g_btn.ids[2] = BTN_OK;
    g_btn.ids[3] = BTN_ESC;

    /*
     * Tạo ống dẫn stop_pipe dùng để đánh thức poll() khi tắt chương trình:
     * - O_CLOEXEC : tự động đóng fd nếu tiến trình gọi exec() (tránh rò rỉ fd).
     * - O_NONBLOCK: lệnh write/read không bao giờ bị treo nếu ống đầy/rỗng.
     */
    if (pipe2(g_btn.stop_pipe, O_CLOEXEC | O_NONBLOCK) < 0) {
        perror("[BTN] pipe2");
        return -1;
    }

    /* Ưu tiên backend Linux Input Subsystem (evdev) nếu được cấu hình DT overlay gpio-keys */
    if (cfg->evdev_path && cfg->evdev_path[0] != '\0') {
        g_btn.evdev_fd = open(cfg->evdev_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (g_btn.evdev_fd >= 0) {
            g_btn.use_evdev = true;  /* Kích hoạt nhánh xử lý evdev trong luồng nền */
            g_btn.running   = true;
            if (pthread_create(&g_btn.thread, NULL, btn_irq_thread_fn, NULL) != 0) {
                perror("[BTN] pthread_create (evdev)");
                btn_irq_deinit();  /* Dọn sạch evdev_fd và stop_pipe trước khi thoát */
                return -1;
            }
            g_btn.thread_started = true;
            printf("[BTN] Linux Input evdev OK: %s (KEY_UP/DOWN/ENTER/ESC, 0%% CPU poll)\n",
                   cfg->evdev_path);
            return 0;  /* Khởi tạo thành công chế độ evdev, không cần cấu hình libgpiod */
        }
        /* Không mở được evdev (ví dụ chưa nạp DT overlay) -> báo nhẹ và tự động chuyển sang libgpiod v2 */
        fprintf(stderr, "[BTN] Cảnh báo: không mở được evdev %s (%s), fallback sang libgpiod v2.\n",
                cfg->evdev_path, strerror(errno));
    }

    /* Fallback chuẩn: libgpiod v2 Hardware Edge Interrupt + Internal Pull-Up + 20ms Debounce */
    chip_path   = (cfg->gpiochip_path && cfg->gpiochip_path[0] != '\0')
                      ? cfg->gpiochip_path
                      : "/dev/gpiochip0";
    debounce_us = (cfg->debounce_us > 0U) ? cfg->debounce_us : 20000U;  /* Mặc định 20000 us = 20 ms */

    /* Lưu số thứ tự chân GPIO vật lý tương ứng với mảng g_btn.ids[0..3] */
    g_btn.offsets[0] = (unsigned int)cfg->pin_up;
    g_btn.offsets[1] = (unsigned int)cfg->pin_down;
    g_btn.offsets[2] = (unsigned int)cfg->pin_ok;
    g_btn.offsets[3] = (unsigned int)cfg->pin_esc;

    /* Mở thiết bị nhân điều khiển GPIO (character device /dev/gpiochip0) */
    g_btn.chip = gpiod_chip_open(chip_path);
    if (!g_btn.chip) {
        fprintf(stderr, "[BTN] Không mở được %s: %s\n", chip_path, strerror(errno));
        goto cleanup;
    }

    /* Cấp phát 3 đối tượng cấu hình tạm của libgpiod v2 (sẽ được free ngay tại nhãn cleanup) */
    settings = gpiod_line_settings_new();
    line_cfg = gpiod_line_config_new();
    req_cfg  = gpiod_request_config_new();
    if (!settings || !line_cfg || !req_cfg) {
        goto cleanup;
    }

    /*
     * Cấu hình điện & ngắt cho cả 4 chân nút nhấn:
     *   - DIRECTION_INPUT : chế độ ngõ vào đọc trạng thái nút.
     *   - BIAS_PULL_UP    : bật điện trở kéo lên nội (không cần hàn trở kéo lên ngoài).
     *   - EDGE_RISING     : kết hợp với active_low=true bên dưới -> bắt đúng cạnh NHẤN nút
     *                       (điện áp vật lý rơi 3.3V -> 0V tương ứng mức logic tăng 0 -> 1).
     */
    if (gpiod_line_settings_set_direction(settings, GPIOD_LINE_DIRECTION_INPUT) < 0 ||
        gpiod_line_settings_set_bias(settings, GPIOD_LINE_BIAS_PULL_UP) < 0 ||
        gpiod_line_settings_set_edge_detection(settings, GPIOD_LINE_EDGE_RISING) < 0) {
        fprintf(stderr, "[BTN] Lỗi cấu hình line_settings: %s\n", strerror(errno));
        goto cleanup;
    }
    /* Đảo cực logic: mức 0V (nối đất khi nhấn) được xem là mức ACTIVE (1) */
    gpiod_line_settings_set_active_low(settings, true);
    /* Bật bộ lọc dội phím ở tầng Linux kernel (mặc định 20 ms) loại bỏ xung nhiễu cơ học */
    gpiod_line_settings_set_debounce_period_us(settings, (unsigned long)debounce_us);

    /* Áp dụng bộ cấu hình settings cho đồng thời cả 4 chân trong mảng offsets[] */
    if (gpiod_line_config_add_line_settings(line_cfg, g_btn.offsets, BTN_COUNT, settings) < 0) {
        fprintf(stderr, "[BTN] Lỗi add_line_settings: %s\n", strerror(errno));
        goto cleanup;
    }

    /* Đặt nhãn định danh "ce224_btn" (sẽ hiển thị khi chạy lệnh gpioinfo trên Linux) */
    gpiod_request_config_set_consumer(req_cfg, "ce224_btn");
    /* Xin cấp phát độc quyền 4 chân GPIO từ kernel */
    g_btn.req = gpiod_chip_request_lines(g_btn.chip, req_cfg, line_cfg);
    if (!g_btn.req) {
        fprintf(stderr, "[BTN] Không request được 4 chân IRQ (%u,%u,%u,%u): %s\n",
                cfg->pin_up, cfg->pin_down, cfg->pin_ok, cfg->pin_esc, strerror(errno));
        goto cleanup;
    }

    /* Tạo bộ đệm chứa tối đa 16 sự kiện cạnh để dùng lại suốt vòng đời tiến trình (không cấp phát lại) */
    g_btn.ev_buf = gpiod_edge_event_buffer_new(BTN_EVENT_BUF_CAP);
    if (!g_btn.ev_buf) {
        goto cleanup;
    }

    /* Lấy file descriptor gắn với yêu cầu ngắt GPIO để truyền vào hàm poll() */
    g_btn.gpio_fd = gpiod_line_request_get_fd(g_btn.req);
    if (g_btn.gpio_fd < 0) {
        goto cleanup;
    }

    /* Bật cờ chạy và khởi tạo luồng nền theo dõi ngắt phần cứng */
    g_btn.running = true;
    if (pthread_create(&g_btn.thread, NULL, btn_irq_thread_fn, NULL) != 0) {
        perror("[BTN] pthread_create");
        goto cleanup;
    }
    g_btn.thread_started = true;
    rc = 0;  /* Đánh dấu toàn bộ quá trình khởi tạo đã thành công */

    printf("[BTN] libgpiod v2 IRQ+PU+Debounce OK: UP=%u DOWN=%u OK=%u ESC=%u (debounce=%u us)\n",
           cfg->pin_up, cfg->pin_down, cfg->pin_ok, cfg->pin_esc, debounce_us);

cleanup:
    /* Luôn giải phóng 3 đối tượng cấu hình tạm dù thành công hay thất bại */
    if (req_cfg)  { gpiod_request_config_free(req_cfg); }
    if (line_cfg) { gpiod_line_config_free(line_cfg); }
    if (settings) { gpiod_line_settings_free(settings); }
    if (rc < 0) {
        /* Nếu có lỗi giữa chừng, thu hồi toàn bộ tài nguyên đã mở trước đó */
        btn_irq_deinit();
    }
    return rc;
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: btn_irq_deinit
 * Mục đích: Dừng an toàn luồng nền và thu hồi toàn bộ tài nguyên (GPIO, fd,
 *           stop_pipe, Mutex). An toàn ngay cả khi gọi trong lúc init dở dang.
 * ----------------------------------------------------------------------------
 */
void btn_irq_deinit(void)
{
    g_btn.running = false;  /* Hạ cờ chạy để luồng nền biết cần kết thúc */
    if (g_btn.stop_pipe[1] >= 0) {
        /* Ghi 1 byte bất kỳ vào đầu ghi của stop_pipe để đánh thức poll() ngay lập tức */
        uint8_t wake = 1U;
        ssize_t w = write(g_btn.stop_pipe[1], &wake, sizeof(wake));
        (void)w;
    }
    if (g_btn.thread_started) {
        /* Chờ luồng nền thoát hoàn toàn trước khi đóng các fd mà luồng đó đang dùng */
        (void)pthread_join(g_btn.thread, NULL);
        g_btn.thread_started = false;
    }
    /* Đóng fd evdev nếu đang chạy Backend 1 */
    if (g_btn.evdev_fd >= 0) {
        close(g_btn.evdev_fd);
        g_btn.evdev_fd = -1;
    }
    /* Giải phóng tài nguyên libgpiod v2 theo đúng thứ tự ngược lại lúc khởi tạo */
    if (g_btn.ev_buf) {
        gpiod_edge_event_buffer_free(g_btn.ev_buf);
        g_btn.ev_buf = NULL;
    }
    if (g_btn.req) {
        gpiod_line_request_release(g_btn.req);  /* Nhả quyền sở hữu 4 chân GPIO về cho hệ điều hành */
        g_btn.req = NULL;
    }
    if (g_btn.chip) {
        gpiod_chip_close(g_btn.chip);           /* Đóng tay cầm /dev/gpiochip0 */
        g_btn.chip = NULL;
    }
    /* Đóng cả 2 đầu đọc và ghi của ống dẫn stop_pipe */
    if (g_btn.stop_pipe[0] >= 0) {
        close(g_btn.stop_pipe[0]);
        g_btn.stop_pipe[0] = -1;
    }
    if (g_btn.stop_pipe[1] >= 0) {
        close(g_btn.stop_pipe[1]);
        g_btn.stop_pipe[1] = -1;
    }
    g_btn.gpio_fd = -1;  /* gpio_fd thuộc quyền sở hữu của req nên đã được kernel đóng khi release req */
    pthread_mutex_destroy(&g_btn.q_lock);  /* Hủy Mutex sau khi luồng nền đã hoàn toàn dừng */
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: btn_irq_pop
 * Mục đích: Rút 1 sự kiện nhấn nút đầu hàng đợi (FIFO) ra cho luồng chính LVGL.
 * Đặc tính: Non-blocking (trả về ngay nếu hàng đợi rỗng), an toàn đa luồng.
 * @param out  Con trỏ nhận bản sao của sự kiện vừa rút.
 * @return     true nếu có sự kiện; false nếu hàng đợi đang rỗng.
 * ----------------------------------------------------------------------------
 */
bool btn_irq_pop(btn_event_t *out)
{
    bool ok = false;
    if (!out) {
        return false;  /* Tránh ghi vào con trỏ NULL */
    }
    pthread_mutex_lock(&g_btn.q_lock);  /* Khóa Mutex đồng bộ với queue_push() ở luồng nền */
    if (g_btn.q_count > 0U) {
        *out = g_btn.queue[g_btn.q_head];                   /* Sao chép sự kiện tại đầu hàng đợi (head) */
        g_btn.q_head = (g_btn.q_head + 1U) % BTN_QUEUE_CAP; /* Dịch chuyển con trỏ đọc xoay vòng 0..31 */
        g_btn.q_count--;                                    /* Giảm số lượng sự kiện còn lại */
        ok = true;
    }
    pthread_mutex_unlock(&g_btn.q_lock);  /* Nhả khóa Mutex nhanh nhất có thể */
    return ok;
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: btn_irq_inject
 * Mục đích: Bơm một sự kiện nút nhấn từ phần mềm vào cùng hàng đợi với nút
 *           vật lý (phục vụ kiểm thử tự động hoặc lệnh "BTN UP/DOWN/OK/ESC"
 *           gửi qua Unix socket /run/ce224/hmi.sock).
 * @param id  Mã nút cần giả lập.
 * ----------------------------------------------------------------------------
 */
void btn_irq_inject(btn_id_t id)
{
    if (id != BTN_NONE) {
        queue_push(id, monotonic_ms());  /* Dùng chung hàng đợi có khóa Mutex -> an toàn đa luồng */
    }
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: btn_id_name
 * Mục đích: Trả về chuỗi tên ngắn dễ đọc của mã nút để ghi log chẩn đoán.
 * Lưu ý:    Có đầy đủ nhánh default theo chuẩn lập trình nhúng an toàn MISRA C.
 * @param id  Mã nút kiểu btn_id_t.
 * @return    Chuỗi tĩnh dạng "UP", "DOWN", "OK", "ESC" hoặc "NONE".
 * ----------------------------------------------------------------------------
 */
const char *btn_id_name(btn_id_t id)
{
    switch (id) {
    case BTN_UP:   return "UP";
    case BTN_DOWN: return "DOWN";
    case BTN_OK:   return "OK";
    case BTN_ESC:  return "ESC";
    case BTN_NONE:
    default:       return "NONE";  /* Bắt mọi giá trị ngoại lệ ngoài enum */
    }
}
