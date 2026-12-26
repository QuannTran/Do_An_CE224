/*
 * ============================================================================
 * FILE: ipc_client.c
 * VAI TRÒ: Tầng giao tiếp liên tiến trình (IPC Client) của dịch vụ CE224 v2 HMI
 *          (ce224_hmi) trên Orange Pi Zero 3W.
 *
 * KIẾN TRÚC PHÂN TÁCH 3 MẶT PHẲNG ĐỘC LẬP (3-PLANE ARCHITECTURE):
 *   1. Mặt phẳng Dữ liệu Cảm biến Thời gian thực (Telemetry Read Plane):
 *      - Kênh   : POSIX Shared Memory /dev/shm/ce224_shm (đúng 128 B, mở O_RDONLY).
 *      - Đồng bộ: C11 Atomic Acquire Seqlock (không khóa Mutex, không chặn Writer,
 *                 chuẩn mô hình bộ nhớ Weakly-Ordered trên ARM64 dùng LDAR + fence).
 *      - Tự phục hồi: Định kỳ kiểm tra st_ino của file SHM; nếu tiến trình
 *        ce224_tcp_server khởi động lại và tạo inode mới, tự động munmap và gắn lại.
 *   2. Mặt phẳng Điều khiển An toàn (Safety-Critical Control Plane):
 *      - Kênh   : Unix Domain Socket /run/ce224/ctrl.sock (AF_UNIX SOCK_STREAM)
 *                 kết nối TRỰC TIẾP tới tiến trình C ce224_tcp_server.
 *      - Đặc tính: Gửi lệnh JSON SET_MOTOR / SET_MODE và nhận ACK/NACK trong
 *                  < 50 ms, hoàn toàn KHÔNG phụ thuộc Python Database_manager.py.
 *   3. Mặt phẳng Lịch sử & Biểu đồ (History / Chart Plane) + Thông báo Đẩy:
 *      - Yêu cầu: Gửi lệnh CHART_REQ qua /run/ce224/db.sock (AF_UNIX SOCK_STREAM)
 *                 tới tiến trình Python Database_manager.py.
 *      - Kết quả: Đọc tệp nhị phân nguyên tử /run/ce224/chart.bin (600 B, ghi bằng
 *                 kỹ thuật tmp + atomic rename) và kiểm tra mã magic + IEEE CRC32.
 *      - Thông báo bất đồng bộ: Mở socket máy chủ /run/ce224/hmi.sock (AF_UNIX
 *                 SOCK_DGRAM, non-blocking) để nhận tín hiệu SENSOR_UPD, CHART_READY,
 *                 CHART_ERR, BTN (giả lập nút nhấn) và PING từ các tiến trình khác.
 *
 * KIẾN TRÚC LUỒNG:
 *   - Toàn bộ các hàm trong file này được gọi tuần tự từ Luồng chính (Main Thread).
 *   - Các RPC Unix Socket đều đặt timeout cứng 50 ms nên không bao giờ làm treo UI.
 * ============================================================================
 */

#include "ce224_ipc.h"    /* Khai báo struct SHM 128B, Chart 600B, CRC32, đường dẫn socket */
#include "btn_irq.h"      /* Mã enum BTN_UP/DOWN/OK/ESC cho gói giả lập nút nhấn "BTN ..." */

#include <errno.h>        /* Mã lỗi hệ thống errno */
#include <fcntl.h>        /* O_RDONLY, O_CLOEXEC, O_NONBLOCK, fcntl() */
#include <stdio.h>        /* printf, fprintf, perror, snprintf */
#include <stdlib.h>       /* strtoul */
#include <string.h>       /* memset, memcpy, strlen, strncmp, strstr */
#include <sys/mman.h>     /* shm_open, mmap, munmap, PROT_READ, MAP_SHARED */
#include <sys/socket.h>   /* socket, bind, connect, send, recv, recvfrom, setsockopt */
#include <sys/stat.h>     /* stat, fstat, mkdir, chmod, struct stat */
#include <sys/time.h>     /* struct timeval cho SO_SNDTIMEO / SO_RCVTIMEO */
#include <sys/un.h>       /* struct sockaddr_un cho Unix Domain Socket (AF_UNIX) */
#include <unistd.h>       /* close, read, unlink, usleep */

/*
 * ----------------------------------------------------------------------------
 * HẰNG SỐ ĐỒNG BỘ SEQLOCK, KIỂM TRA INODE & TIMEOUT RPC
 * ----------------------------------------------------------------------------
 */
#define SEQLOCK_MAX_RETRIES     64U    /* Số lần thử đọc lại tối đa nếu Writer đang ghi dở SHM */
#define INODE_CHECK_STRIDE      8U     /* Cứ mỗi 8 lần đọc SHM thì gọi stat() kiểm tra đổi inode 1 lần */
#define UNIX_STREAM_TIMEOUT_US  50000  /* Hạn mức chờ gửi/nhận RPC Unix Stream: 50,000 us = 50 ms */

/*
 * ----------------------------------------------------------------------------
 * BIẾN TRẠNG THÁI TĨNH TOÀN CỤC (CHỈ DÙNG NỘI BỘ TRONG ipc_client.c)
 * ----------------------------------------------------------------------------
 */
static int                g_shm_fd       = -1;    /* File descriptor của /dev/shm/ce224_shm (-1 = chưa mở) */
static const ce224_shm_t *g_shm          = NULL;  /* Con trỏ vùng nhớ ánh xạ mmap chỉ đọc (const) */
static ino_t              g_shm_ino      = 0;     /* Số inode của file SHM đang gắn để phát hiện restart */
static uint32_t           g_read_counter = 0U;    /* Bộ đếm số lần đọc SHM phục vụ chu kỳ INODE_CHECK_STRIDE */
static int                g_sock_fd      = -1;    /* Socket SOCK_DGRAM lắng nghe tại /run/ce224/hmi.sock */

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: detach_shm
 * Mục đích: Gỡ ánh xạ vùng nhớ dùng chung (munmap) và đóng file descriptor SHM,
 *           đưa trạng thái về sạch sẽ (gọi khi tắt chương trình hoặc re-attach).
 * ----------------------------------------------------------------------------
 */
static void detach_shm(void)
{
    if (g_shm != NULL) {
        /* Gỡ ánh xạ 128 byte khỏi không gian địa chỉ tiến trình (ép bỏ const qua uintptr_t) */
        munmap((void *)(uintptr_t)g_shm, sizeof(ce224_shm_t));
        g_shm = NULL;
    }
    if (g_shm_fd >= 0) {
        close(g_shm_fd);  /* Đóng fd tới /dev/shm/ce224_shm */
        g_shm_fd = -1;
    }
    g_shm_ino = 0;  /* Xóa số inode cũ */
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: try_attach_shm
 * Mục đích: Đảm bảo con trỏ g_shm đang ánh xạ vào đúng phiên bản /dev/shm/ce224_shm
 *           mới nhất do ce224_tcp_server quản lý.
 *
 * TẠI SAO PHẢI TỰ ĐỘNG PHÁT HIỆN ĐỔI INODE (AUTO INODE RE-ATTACH)?
 *   - Trong Linux, khi tiến trình ce224_tcp_server bị khởi động lại, nó có thể
 *     xóa (shm_unlink) và tạo mới file /dev/shm/ce224_shm với 1 số inode khác.
 *   - Nếu ce224_hmi vẫn giữ bản mmap cũ (trỏ vào "orphan inode" đã bị unlink),
 *     màn hình sẽ bị đóng băng dữ liệu cảm biến mãi mãi!
 *   - Do đó cứ sau mỗi INODE_CHECK_STRIDE (8) lần đọc, hàm gọi stat() so sánh
 *     st.st_ino với g_shm_ino; nếu khác nhau sẽ tự động detach_shm() và gắn lại.
 *
 * @return  true nếu SHM đã sẵn sàng để đọc; false nếu ce224-tcp chưa tạo SHM.
 * ----------------------------------------------------------------------------
 */
static bool try_attach_shm(void)
{
    struct stat st;
    void       *addr;

    if (g_shm != NULL) {
        /* Kiểm tra định kỳ phát hiện orphan inode nếu ce224-tcp vừa recreate SHM */
        g_read_counter++;
        if ((g_read_counter % INODE_CHECK_STRIDE) == 0U) {
            if (stat(CE224_SHM_PATH, &st) == 0 && st.st_ino != g_shm_ino) {
                /* Số inode trên hệ thống file đã đổi -> tiến trình server vừa tạo lại SHM mới */
                printf("[IPC] Phát hiện SHM inode đổi (%llu -> %llu), tự động gắn lại.\n",
                       (unsigned long long)g_shm_ino, (unsigned long long)st.st_ino);
                fflush(stdout);
                detach_shm();  /* Gỡ vùng nhớ mồ côi cũ để rơi xuống đoạn mở & mmap lại bên dưới */
            } else {
                return true;   /* Inode vẫn khớp -> tiếp tục dùng bản mmap hiện tại */
            }
        } else {
            return true;       /* Chưa đến chu kỳ kiểm tra stat() -> thoát nhanh không tốn syscall */
        }
    }

    /* Mở vùng POSIX Shared Memory chỉ đọc (O_RDONLY) và tự đóng khi exec (O_CLOEXEC) */
    g_shm_fd = shm_open(CE224_SHM_NAME, O_RDONLY | O_CLOEXEC, 0);
    if (g_shm_fd < 0) {
        return false;  /* Server ce224-tcp chưa chạy hoặc chưa tạo SHM */
    }

    /* Kiểm tra kích thước tệp SHM phải đủ tối thiểu 128 bytes (tránh lỗi SIGBUS khi truy cập mmap) */
    if (fstat(g_shm_fd, &st) != 0 || (size_t)st.st_size < sizeof(ce224_shm_t)) {
        close(g_shm_fd);
        g_shm_fd = -1;
        return false;
    }

    /* Ánh xạ 128 bytes SHM vào bộ nhớ tiến trình với quyền chỉ đọc (PROT_READ) dùng chung (MAP_SHARED) */
    addr = mmap(NULL, sizeof(ce224_shm_t), PROT_READ, MAP_SHARED, g_shm_fd, 0);
    if (addr == MAP_FAILED) {
        close(g_shm_fd);
        g_shm_fd = -1;
        return false;
    }

    g_shm     = (const ce224_shm_t *)addr;  /* Lưu con trỏ truy cập trực tiếp RAM dùng chung */
    g_shm_ino = st.st_ino;                  /* Ghi nhớ inode hiện tại để theo dõi về sau */
    return true;
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: ensure_runtime_dir
 * Mục đích: Đảm bảo thư mục runtime trên RAM tmpfs (/run/ce224) đã tồn tại
 *           trước khi tạo tệp socket /run/ce224/hmi.sock.
 * ----------------------------------------------------------------------------
 */
static void ensure_runtime_dir(void)
{
    struct stat st;
    if (stat(CE224_RUNTIME_DIR, &st) != 0) {
        /* Tạo thư mục với quyền 0750 (chủ sở hữu rwx, nhóm r-x, người ngoài không truy cập) */
        (void)mkdir(CE224_RUNTIME_DIR, 0750);
    }
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ipc_init
 * Mục đích: Khởi tạo tầng IPC cho HMI:
 *   1. Đảm bảo thư mục /run/ce224 tồn tại.
 *   2. Thử gắn sẵn vào SHM /dev/shm/ce224_shm (không lỗi nếu server chưa chạy,
 *      vì ipc_read_shm_snapshot sẽ tự thử gắn lại sau).
 *   3. Tạo Unix Domain Socket kiểu Datagram (SOCK_DGRAM) tại /run/ce224/hmi.sock,
 *      cấp quyền 0660 và bật cờ O_NONBLOCK để hàm ipc_poll_events() không bao giờ chặn.
 * @return  0 nếu thành công; -1 nếu không thể tạo hoặc bind socket HMI.
 * ----------------------------------------------------------------------------
 */
int32_t ipc_init(void)
{
    struct sockaddr_un addr;  /* Cấu trúc địa chỉ đường dẫn Unix Domain Socket */
    int                flags;

    ensure_runtime_dir();
    (void)try_attach_shm();   /* Thử gắn SHM sớm; nếu chưa có sẽ tự động thử lại khi đọc */

    /* Xóa tệp socket cũ còn sót lại từ phiên chạy trước (nếu tiến trình từng bị kill đột ngột) */
    (void)unlink(CE224_HMI_SOCK);
    /* Tạo socket AF_UNIX loại SOCK_DGRAM (gửi từng gói tin độc lập, không cần giữ kết nối) */
    g_sock_fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (g_sock_fd < 0) {
        perror("[IPC] socket");
        return -1;
    }

    /* Điền địa chỉ đường dẫn "/run/ce224/hmi.sock" vào struct sockaddr_un */
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    (void)snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", CE224_HMI_SOCK);

    /* Gắn socket vào đường dẫn trên hệ thống file tmpfs để tiến trình khác có thể gửi gói tới */
    if (bind(g_sock_fd, (struct sockaddr *)&addr, (socklen_t)sizeof(addr)) != 0) {
        perror("[IPC] bind " CE224_HMI_SOCK);
        close(g_sock_fd);
        g_sock_fd = -1;
        return -1;
    }
    /* Cho phép cả chủ sở hữu và tiến trình cùng nhóm (vd: Python / Web service) gửi gói vào socket */
    (void)chmod(CE224_HMI_SOCK, 0660);

    /* Chuyển socket sang chế độ không chặn (O_NONBLOCK) để vòng lặp LVGL thăm dò tức thời */
    flags = fcntl(g_sock_fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(g_sock_fd, F_SETFL, flags | O_NONBLOCK);
    }

    printf("[IPC] Socket %s sẵn sàng (mode 0660 | SHM %s)\n",
           CE224_HMI_SOCK, g_shm ? "đã gắn" : "đang chờ ce224-tcp");
    return 0;
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ipc_deinit
 * Mục đích: Giải phóng tài nguyên IPC khi HMI dừng: gỡ ánh xạ SHM, đóng socket
 *           và xóa tệp /run/ce224/hmi.sock khỏi tmpfs.
 * ----------------------------------------------------------------------------
 */
void ipc_deinit(void)
{
    detach_shm();
    if (g_sock_fd >= 0) {
        close(g_sock_fd);
        g_sock_fd = -1;
        (void)unlink(CE224_HMI_SOCK);  /* Dọn sạch tệp socket trên /run/ce224 */
    }
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ipc_read_shm_snapshot
 * Mục đích: Đọc một bản chụp nhất quán (tear-free snapshot) toàn bộ dữ liệu
 *           cảm biến 128 bytes từ /dev/shm/ce224_shm bằng thuật toán C11 Acquire Seqlock.
 *
 * GIẢI THÍCH THUẬT TOÁN SEQLOCK TRÊN KIẾN TRÚC ARM64 (WEAKLY-ORDERED MEMORY):
 *   - Tiến trình ghi (Writer: ce224_tcp_server) trước khi ghi tăng seq từ số CHẴN
 *     lên số LẺ (Release), ghi xong 120 byte payload lại tăng seq lên số CHẴN kế tiếp.
 *   - Trên CPU ARM64 (Allwinner A733), bộ xử lý có thể đảo thứ tự lệnh đọc bộ nhớ
 *     (Out-of-Order Load). Nếu không có rào chắn bộ nhớ (Memory Barrier), CPU có
 *     thể đọc payload TRƯỚC khi kiểm tra seq1 hoặc SAU khi kiểm tra seq2 -> dữ liệu
 *     bị "xé" (nửa cũ nửa mới)!
 *   - Quy trình 5 bước chuẩn C11 dưới đây triệt tiêu hoàn toàn lỗi này:
 *       (1) Đọc seq1 với memory_order_acquire -> phát lệnh máy ARM64 "LDAR",
 *           cấm mọi lệnh đọc phía sau trôi lên trước seq1.
 *       (2) Nếu seq1 là số LẺ ((seq1 & 1U) != 0): Writer đang ghi dở -> ngủ 50 us thử lại.
 *       (3) memcpy 120 byte payload ra bản chụp cục bộ out->payload.
 *       (4) Dựng rào chắn atomic_thread_fence(memory_order_acquire) -> phát lệnh
 *           DMB trên ARM64, bắt buộc mọi phép đọc trong memcpy phải hoàn tất xong
 *           TRƯỚC khi CPU được phép đọc seq2 ở bước 5.
 *       (5) Đọc seq2: nếu seq1 == seq2 (chứng tỏ Writer không hề xen vào giữa lúc
 *           ta đang copy) VÀ khớp magic ("CE24") + version (2) -> bản chụp chuẩn 100%!
 *
 * @param out  Con trỏ struct đích nhận bản sao dữ liệu SHM không còn _Atomic.
 * @return     true nếu đọc được bản chụp nhất quán; false nếu chưa có SHM hoặc quá số lần thử.
 * ----------------------------------------------------------------------------
 */
bool ipc_read_shm_snapshot(ce224_shm_snapshot_t *out)
{
    uint32_t attempt;

    if (!out) {
        return false;
    }
    if (!try_attach_shm()) {
        return false;  /* SHM chưa tồn tại hoặc không thể ánh xạ */
    }

    /*
     * C11 Acquire Seqlock (chuẩn ARM64 Weakly-Ordered Memory):
     *   - atomic_load_explicit(..., memory_order_acquire) phát lệnh LDAR trên ARM64.
     *   - atomic_thread_fence(memory_order_acquire) ngăn payload read trôi xuống sau seq2.
     */
    for (attempt = 0U; attempt < SEQLOCK_MAX_RETRIES; attempt++) {
        /* Bước 1: Tải nguyên tử seq1 kèm rào chắn Acquire (ARM64 LDAR) */
        uint32_t seq1 = atomic_load_explicit(&g_shm->seq, memory_order_acquire);
        uint32_t seq2;

        /* Bước 2: Bit thấp nhất == 1 nghĩa là số lẻ -> Writer đang sửa dữ liệu -> nhường 50 us */
        if ((seq1 & 1U) != 0U) {
            usleep(50U);
            continue;
        }

        /* Bước 3: Sao chép toàn bộ 120 byte payload không-atomic sang vùng nhớ cục bộ */
        memcpy(&out->payload, &g_shm->payload, sizeof(ce224_shm_payload_t));
        /* Bước 4: Rào chắn bộ nhớ đảm bảo memcpy kết thúc trước khi tải seq2 */
        atomic_thread_fence(memory_order_acquire);

        /* Bước 5: Tải lại seq2 và đối chiếu với seq1 + chữ ký ABI (magic & version) */
        seq2 = atomic_load_explicit(&g_shm->seq, memory_order_relaxed);
        if (seq1 == seq2 &&
            out->payload.magic == CE224_SHM_MAGIC &&
            out->payload.version == CE224_SHM_VERSION) {
            out->seq = seq1;  /* Lưu số phiên bản dữ liệu để UI biết khi nào có mẫu mới */
            return true;
        }
    }
    return false;  /* Thất bại sau 64 lần thử (Writer ghi quá dày hoặc dữ liệu chưa hợp lệ) */
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ipc_read_chart_blob
 * Mục đích: Đọc trọn khối dữ liệu biểu đồ lịch sử 600 bytes từ /run/ce224/chart.bin
 *           do Database_manager.py xuất ra, đồng thời xác thực toàn vẹn dữ liệu.
 * Lớp bảo vệ toàn vẹn 3 tầng:
 *   1. Phía Python ghi vào chart.bin.tmp rồi gọi atomic rename() -> không bao giờ
 *      đọc phải file đang ghi nửa chừng.
 *   2. Kiểm tra đọc đủ đúng 600 bytes, đúng magic ("CHRT") và đúng version (2).
 *   3. Tính lại mã kiểm tra IEEE 802.3 CRC32 trên 592 byte đầu (từ offset 0 tới
 *      trước trường crc32 bằng offsetof) và so sánh khớp tuyệt đối với out->crc32.
 * @param out  Con trỏ struct ce224_chart_blob_t nhận dữ liệu biểu đồ.
 * @return     true nếu file hợp lệ 100%; false nếu thiếu file, sai ABI hoặc hỏng CRC32.
 * ----------------------------------------------------------------------------
 */
bool ipc_read_chart_blob(ce224_chart_blob_t *out)
{
    int      fd;
    ssize_t  n;
    uint32_t calc_crc;

    if (!out) {
        return false;
    }

    /* Mở file nhị phân biểu đồ chỉ đọc trên RAM tmpfs */
    fd = open(CE224_CHART_BIN_PATH, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }

    /* Đọc một mạch toàn bộ 600 bytes cấu trúc ce224_chart_blob_t rồi đóng file ngay */
    n = read(fd, out, sizeof(ce224_chart_blob_t));
    close(fd);
    if (n != (ssize_t)sizeof(ce224_chart_blob_t)) {
        return false;  /* Tệp bị thiếu kích thước -> từ chối */
    }
    /* Kiểm tra chữ ký đầu gói và phiên bản giao thức */
    if (out->magic != CE224_CHART_MAGIC || out->version != CE224_CHART_VERSION) {
        return false;
    }

    /* Tính CRC32 cho vùng byte [0 .. offsetof(crc32) - 1] = 592 byte đầu tiên */
    calc_crc = ce224_crc32((const uint8_t *)out, offsetof(ce224_chart_blob_t, crc32));
    if (calc_crc != out->crc32) {
        fprintf(stderr, "[IPC] chart.bin lỗi CRC32 (calc=0x%08X != file=0x%08X)\n",
                calc_crc, out->crc32);
        return false;  /* Dữ liệu bị sai lệch bit -> loại bỏ không vẽ biểu đồ lỗi */
    }
    return true;
}

/*
 * ----------------------------------------------------------------------------
 * HÀM NỘI BỘ: unix_stream_rpc
 * Mục đích: Thực hiện một cuộc gọi yêu cầu - phản hồi ngắn (Request/Response RPC)
 *           qua Unix Domain Socket hướng kết nối (AF_UNIX SOCK_STREAM).
 * Đặc tính an toàn công nghiệp:
 *   - Đặt giới hạn thời gian cứng SO_SNDTIMEO và SO_RCVTIMEO = 50 ms: nếu máy
 *     chủ đích bị treo hoặc tắt, hàm tự động thoát nhanh không làm đứng giao diện LVGL.
 *   - Dùng cờ MSG_NOSIGNAL khi send(): ngăn nhân Linux bắn tín hiệu SIGPIPE làm
 *     chết tiến trình HMI nếu phía máy chủ đóng kết nối đột ngột.
 * @param sock_path  Đường dẫn socket đích (/run/ce224/ctrl.sock hoặc /run/ce224/db.sock).
 * @param req_line   Chuỗi lệnh yêu cầu kết thúc bằng '\n'.
 * @param resp_out   Bộ đệm nhận chuỗi phản hồi ACK/NACK (có thể NULL nếu không cần đọc).
 * @param resp_cap   Kích thước bộ đệm resp_out (byte).
 * @return           0 nếu gửi (và nhận phản hồi nếu yêu cầu) thành công; -1 nếu lỗi/timeout.
 * ----------------------------------------------------------------------------
 */
static int32_t unix_stream_rpc(const char *sock_path, const char *req_line,
                               char *resp_out, size_t resp_cap)
{
    int                fd;
    struct sockaddr_un dst;
    struct timeval     tv;
    size_t             len;
    ssize_t            sent;
    ssize_t            n;

    if (!sock_path || !req_line) {
        return -1;
    }

    /* Mở socket AF_UNIX kiểu SOCK_STREAM (đảm bảo toàn vẹn thứ tự byte và có ACK kết nối) */
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }

    /* Cài đặt timeout 50 ms cho cả chiều gửi và chiều nhận để bảo vệ tính thời gian thực của HMI */
    tv.tv_sec  = 0;
    tv.tv_usec = UNIX_STREAM_TIMEOUT_US;
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    /* Thiết lập địa chỉ đích của socket Unix */
    memset(&dst, 0, sizeof(dst));
    dst.sun_family = AF_UNIX;
    (void)snprintf(dst.sun_path, sizeof(dst.sun_path), "%s", sock_path);

    /* Kết nối tới tiến trình máy chủ (ce224_tcp_server hoặc Database_manager.py) */
    if (connect(fd, (const struct sockaddr *)&dst, (socklen_t)sizeof(dst)) != 0) {
        close(fd);
        return -1;
    }

    /* Gửi toàn bộ chuỗi yêu cầu (cờ MSG_NOSIGNAL chống sập tiến trình vì SIGPIPE) */
    len  = strlen(req_line);
    sent = send(fd, req_line, len, MSG_NOSIGNAL);
    if (sent != (ssize_t)len) {
        close(fd);
        return -1;
    }

    /* Nếu người gọi có truyền bộ đệm nhận phản hồi -> đọc câu trả lời và chèn '\0' kết thúc */
    if (resp_out && resp_cap > 1U) {
        n = recv(fd, resp_out, resp_cap - 1U, 0);
        if (n <= 0) {
            close(fd);
            return -1;  /* Lỗi mạng, máy chủ đóng sớm hoặc hết hạn 50 ms */
        }
        resp_out[n] = '\0';
    }

    close(fd);  /* Đóng kết nối ngắn (ephemeral connection) ngay sau mỗi lần RPC */
    return 0;
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ipc_request_chart
 * Mục đích: Yêu cầu Database_manager.py tổng hợp biểu đồ theo ngày cụ thể
 *           (ví dụ "2026-05-01" hoặc "TODAY") qua /run/ce224/db.sock.
 * @param type      Loại biểu đồ (CHART_TEMP / CHART_AIR_HUM / CHART_SOIL_HUM).
 * @param date_iso  Chuỗi ngày chuẩn ISO "YYYY-MM-DD" (nếu NULL/rỗng dùng "TODAY").
 * @return          0 nếu Database_manager.py đã nhận lệnh; -1 nếu lỗi kết nối.
 * ----------------------------------------------------------------------------
 */
int32_t ipc_request_chart(ce224_chart_type_t type, const char *date_iso)
{
    char        req[128];
    char        resp[160];
    const char *dstr = (date_iso && date_iso[0] != '\0') ? date_iso : "TODAY";
    (void)snprintf(req, sizeof(req), "CHART_REQ %u %s\n", (uint32_t)type, dstr);
    return unix_stream_rpc(CE224_DB_SOCK, req, resp, sizeof(resp));
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ipc_request_chart_time
 * Mục đích: Yêu cầu Database_manager.py truy vấn biểu đồ quanh một mốc giờ cụ
 *           thể (HH:MM:SS) trong ngày hiện tại qua /run/ce224/db.sock.
 * @param type  Loại cảm biến cần vẽ biểu đồ.
 * @param hh    Giờ (0..23).
 * @param mm    Phút (0..59).
 * @param ss    Giây (0..59).
 * @return      0 nếu gửi yêu cầu thành công; -1 nếu lỗi.
 * ----------------------------------------------------------------------------
 */
int32_t ipc_request_chart_time(ce224_chart_type_t type, uint8_t hh, uint8_t mm, uint8_t ss)
{
    char req[96];
    char resp[160];
    /* Định dạng 2 chữ số có số 0 đứng đầu (%02u) tạo chuỗi "CHART_REQ <type> TIME HH:MM:SS\n" */
    (void)snprintf(req, sizeof(req), "CHART_REQ %u TIME %02u:%02u:%02u\n",
                   (uint32_t)type, (uint32_t)hh, (uint32_t)mm, (uint32_t)ss);
    return unix_stream_rpc(CE224_DB_SOCK, req, resp, sizeof(resp));
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ipc_request_chart_days
 * Mục đích: Yêu cầu Database_manager.py tổng hợp biểu đồ nhiều ngày gần nhất
 *           (kẹp an toàn trong khoảng 1..30 ngày) qua /run/ce224/db.sock.
 * @param type  Loại biểu đồ cảm biến.
 * @param days  Số ngày muốn xem (tự động kẹp vào [1..30]).
 * @return      0 nếu gửi yêu cầu thành công; -1 nếu lỗi.
 * ----------------------------------------------------------------------------
 */
int32_t ipc_request_chart_days(ce224_chart_type_t type, uint8_t days)
{
    char    req[96];
    char    resp[160];
    /* Kẹp giá trị days trong đoạn [1..30] để tránh truy vấn SQLite quá tải hoặc số 0 vô nghĩa */
    uint8_t clamped = (days < 1U) ? 1U : ((days > 30U) ? 30U : days);
    (void)snprintf(req, sizeof(req), "CHART_REQ %u DAYS %u\n",
                   (uint32_t)type, (uint32_t)clamped);
    return unix_stream_rpc(CE224_DB_SOCK, req, resp, sizeof(resp));
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ipc_send_motor_cmd
 * Mục đích: Gửi lệnh BẬT/TẮT máy bơm trực tiếp tới ce224_tcp_server qua kênh
 *           mặt phẳng điều khiển /run/ce224/ctrl.sock và kiểm tra phản hồi JSON.
 * Ưu điểm kiến trúc: Đi thẳng C -> C (bỏ qua Python/SQLite) nên dù cơ sở dữ liệu
 *                    đang bận, thao tác bật/tắt bơm vẫn phản hồi trong vài ms.
 * @param state    0 = TẮT bơm, khác 0 = BẬT bơm.
 * @param is_auto  false = chế độ Thủ công (MANUAL), true = Tự động (AUTO).
 * @return         0 nếu server trả về chứa "\"status\":\"ok\""; -1 nếu lỗi/NACK.
 * ----------------------------------------------------------------------------
 */
int32_t ipc_send_motor_cmd(uint32_t state, bool is_auto)
{
    char req[160];
    char resp[192];

    /* Đóng gói chuỗi lệnh JSON chuẩn hóa 0/1 kèm nhãn nguồn "HMI" */
    (void)snprintf(
        req, sizeof(req),
        "{\"cmd\":\"SET_MOTOR\",\"motor_state\":%u,\"auto_mode\":%u,\"source\":\"HMI\"}\n",
        state ? 1U : 0U, is_auto ? 1U : 0U);

    if (unix_stream_rpc(CE224_CTRL_SOCK, req, resp, sizeof(resp)) != 0) {
        fprintf(stderr, "[IPC] Không nhận được ACK SET_MOTOR từ %s\n", CE224_CTRL_SOCK);
        return -1;
    }
    /* Chỉ xem là thành công khi phản hồi JSON xác nhận đúng trạng thái "ok" */
    return (strstr(resp, "\"status\":\"ok\"") != NULL) ? 0 : -1;
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ipc_send_mode_cmd
 * Mục đích: Gửi lệnh chuyển chế độ vận hành AUTO / MANUAL trực tiếp tới
 *           ce224_tcp_server qua /run/ce224/ctrl.sock.
 * @param is_auto  true = chế độ AUTO (ESP32 tự tưới theo ngưỡng), false = MANUAL.
 * @return         0 nếu nhận được ACK "\"status\":\"ok\""; -1 nếu thất bại.
 * ----------------------------------------------------------------------------
 */
int32_t ipc_send_mode_cmd(bool is_auto)
{
    char req[160];
    char resp[192];

    /* Đóng gói chuỗi JSON lệnh SET_MODE gửi thẳng tới máy chủ TCP */
    (void)snprintf(
        req, sizeof(req),
        "{\"cmd\":\"SET_MODE\",\"auto_mode\":%u,\"source\":\"HMI\"}\n",
        is_auto ? 1U : 0U);

    if (unix_stream_rpc(CE224_CTRL_SOCK, req, resp, sizeof(resp)) != 0) {
        fprintf(stderr, "[IPC] Không nhận được ACK SET_MODE từ %s\n", CE224_CTRL_SOCK);
        return -1;
    }
    return (strstr(resp, "\"status\":\"ok\"") != NULL) ? 0 : -1;
}

/*
 * ----------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ipc_poll_events
 * Mục đích: Thăm dò không chặn (non-blocking) 1 gói thông báo văn bản ngắn từ
 *           socket /run/ce224/hmi.sock (SOCK_DGRAM) và giải mã sang ipc_event_t.
 * Các bản tin hỗ trợ:
 *   - "SENSOR_UPD"     -> Báo vừa có dữ liệu cảm biến mới trong SHM.
 *   - "CHART_READY <n>"-> Báo /run/ce224/chart.bin đã sẵn sàng (arg0 = seq/mã).
 *   - "CHART_ERR <msg>"-> Báo lỗi truy vấn biểu đồ kèm mô tả ngắn (tối đa 63 ký tự).
 *   - "BTN UP/DOWN/OK/ESC" -> Giả lập nhấn nút từ xa / script kiểm thử tự động.
 *   - "PING"           -> Gói kiểm tra kết nối sống (health-check).
 * @param ev  Con trỏ nhận sự kiện IPC đã phân tích.
 * @return    true nếu nhận và giải mã được 1 sự kiện hợp lệ; false nếu không có gói.
 * ----------------------------------------------------------------------------
 */
bool ipc_poll_events(ipc_event_t *ev)
{
    char    buf[128];  /* Bộ đệm nhận gói Datagram (chừa 1 byte cho '\0') */
    ssize_t n;

    if (g_sock_fd < 0 || !ev) {
        return false;
    }

    /* Đọc không chặn 1 gói tin (vì g_sock_fd đã bật O_NONBLOCK -> trả về -1/EAGAIN ngay nếu rỗng) */
    n = recvfrom(g_sock_fd, buf, sizeof(buf) - 1U, 0, NULL, NULL);
    if (n <= 0) {
        return false;
    }
    buf[n] = '\0';             /* Đảm bảo kết thúc chuỗi an toàn trước khi dùng strncmp/strtoul */
    memset(ev, 0, sizeof(*ev));  /* Xóa sạch struct đầu ra trước khi điền trường mới */

    /* Phân tích tiền tố lệnh của gói thông báo */
    if (strncmp(buf, "SENSOR_UPD", 10U) == 0) {
        ev->type = IPC_EV_SENSOR_UPD;
        return true;
    }
    if (strncmp(buf, "CHART_READY", 11U) == 0) {
        ev->type = IPC_EV_CHART_READY;
        ev->arg0 = (uint32_t)strtoul(buf + 11U, NULL, 10);  /* Đọc số thứ tự/loại biểu đồ sau tiền tố */
        return true;
    }
    if (strncmp(buf, "CHART_ERR", 9U) == 0) {
        ev->type = IPC_EV_CHART_ERR;
        /* Cắt gọn tối đa 63 ký tự để vừa khít ev->text[64] và không bao giờ tràn bộ đệm */
        (void)snprintf(ev->text, sizeof(ev->text), "%.63s", buf + 9U);
        return true;
    }
    if (strncmp(buf, "BTN ", 4U) == 0) {
        const char *k = buf + 4U;  /* Trỏ tới tên nút ngay sau chuỗi "BTN " */
        ev->type = IPC_EV_BTN_INJECT;
        if (strncmp(k, "UP", 2U) == 0)        { ev->arg0 = (uint32_t)BTN_UP; }
        else if (strncmp(k, "DOWN", 4U) == 0) { ev->arg0 = (uint32_t)BTN_DOWN; }
        else if (strncmp(k, "OK", 2U) == 0)   { ev->arg0 = (uint32_t)BTN_OK; }
        else if (strncmp(k, "ESC", 3U) == 0)  { ev->arg0 = (uint32_t)BTN_ESC; }
        else                                  { ev->arg0 = (uint32_t)BTN_NONE; }
        return (ev->arg0 != (uint32_t)BTN_NONE);  /* Chỉ báo sự kiện hợp lệ nếu nhận diện được nút */
    }
    if (strncmp(buf, "PING", 4U) == 0) {
        ev->type = IPC_EV_PING;
        return true;
    }
    return false;  /* Bỏ qua các gói tin lạ không đúng định dạng giao thức */
}
