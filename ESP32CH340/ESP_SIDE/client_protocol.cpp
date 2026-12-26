/**
 * ============================================================================
 * @file    client_protocol.cpp
 * @brief   Triển khai giao thức tìm kiếm Server tự động (UDP Broadcast dùng
 *          FreeRTOS đa luồng) và truyền nhận dữ liệu TCP không chặn (Non-blocking)
 *          cho nút cảm biến ESP32 trong hệ thống CE224.
 *
 * @details
 *  - Vai trò trong hệ thống CE224:
 *      Loại bỏ việc phải gán cứng (hardcode) địa chỉ IP của Server (OrangePi)
 *      trong firmware ESP32: mỗi khi khởi động, ESP32 tự phát tin `"HELLO_RX"`
 *      ra toàn mạng LAN qua UDP port 5000 và chờ Server trả lời `"HELLO_ACK"`.
 *      Khi lấy được IP Server, ESP32 mở kết nối TCP port 5007 ở chế độ
 *      Non-blocking để trao đổi bản tin JSON hai chiều mà không làm treo vòng
 *      lặp đọc cảm biến và điều khiển bơm nước.
 *  - Đầu vào (Input):
 *      + Gói tin phản hồi UDP `"HELLO_ACK"` từ Server.
 *      + Chuỗi JSON dữ liệu cảm biến truyền từ `ESP_SIDE.ino` qua `tcp_send()`.
 *      + Gói tin JSON lệnh điều khiển nhận từ Server qua `tcp_recv()`.
 *  - Đầu ra (Output):
 *      + Chuỗi địa chỉ IPv4 của Server lưu vào `server_ip`.
 *      + File descriptor socket TCP trả về cho `ESP_SIDE.ino`.
 *      + Log trạng thái mạng in ra cổng Serial phục vụ gỡ lỗi (debug).
 *  - Liên kết với các file khác:
 *      + Triển khai các khai báo trong `client_protocol.h`.
 *      + Được gọi trong `setup()` (`find_server`, `tcp_client_setup`) và
 *        `loop()` (`tcp_send`, `tcp_recv`) của `ESP_SIDE.ino`.
 * ============================================================================
 */

// Nạp file header giao thức mạng tương ứng.
#include "client_protocol.h"

/* ============================================================================
 *               PHẦN 1: CƠ CHẾ TỰ ĐỘNG TÌM SERVER QUA UDP BROADCAST
 * ============================================================================
 */

/**
 * @brief Tác vụ FreeRTOS chuyên lắng nghe gói tin phản hồi `"HELLO_ACK"` từ Server.
 *
 * @details
 *  Hoạt động song song với tác vụ `send_udp` trên cùng một UDP socket:
 *   1. Liên tục gọi `recvfrom()` (chế độ blocking) chờ bất kỳ gói UDP nào gửi về.
 *   2. Nếu nội dung nhận được khớp chính xác chuỗi `"HELLO_ACK"`, trích xuất địa
 *      chỉ IP nguồn (`source_addr.sin_addr`) của máy chủ gửi gói tin đó.
 *   3. Chuyển IP từ dạng nhị phân sang chuỗi văn bản (VD: `"192.168.1.105"`),
 *      đẩy vào hàng đợi `ipQueue` bằng `xQueueOverwrite()` để đánh thức hàm
 *      `find_server()`, rồi thoát vòng lặp và tự hủy task bằng `vTaskDelete(NULL)`.
 *
 * @param pvParameters Con trỏ `void*` trỏ tới struct `udp_recv_params_t` chứa `sock` và `ipQueue`.
 */
void recv_udp(void *pvParameters)
{
    // Ép kiểu con trỏ tổng quát `void *` về đúng kiểu con trỏ `udp_recv_params_t *`
    // để truy cập được socket và hàng đợi FreeRTOS.
    udp_recv_params_t *params =
        (udp_recv_params_t *)pvParameters;

    // Struct lưu địa chỉ IP + cổng của thiết bị vừa gửi gói tin UDP tới ESP32.
    struct sockaddr_in source_addr;
    // Biến chứa kích thước cấu trúc địa chỉ (bắt buộc khởi tạo trước khi truyền vào `recvfrom`).
    socklen_t socklen = sizeof(source_addr);

    // Bộ đệm tạm 128 byte chứa nội dung văn bản gói tin UDP nhận được.
    char rx_buffer[128];
    // Bộ đệm chứa địa chỉ IPv4 dạng chuỗi (INET_ADDRSTRLEN = 16 byte, đủ cho "255.255.255.255\0").
    char server_ip[INET_ADDRSTRLEN];

    // Chuỗi xác nhận (Acknowledgement) chuẩn mà Server sẽ trả về khi nhận được "HELLO_RX".
    const char ACK_msg[] = "HELLO_ACK";

    // Vòng lặp chính của Task: chạy mãi cho tới khi bắt được đúng gói "HELLO_ACK" từ Server.
    while (1) {
        // Phải đặt lại `socklen` trước MỖI lần gọi `recvfrom()`, vì lời gọi trước đó
        // có thể đã ghi đè giá trị `socklen` bằng độ dài địa chỉ thực tế.
        socklen = sizeof(source_addr);

        // Chờ nhận một gói tin UDP (blocking cho tới khi có gói đến hoặc socket lỗi/đóng):
        //  - `params->sock`: UDP socket đang lắng nghe.
        //  - `rx_buffer`: nơi lưu dữ liệu nhận được.
        //  - `sizeof(rx_buffer) - 1`: chừa lại đúng 1 byte cuối để gán ký tự kết thúc chuỗi `'\0'`.
        //  - `0`: không dùng cờ đặc biệt.
        //  - `&source_addr`, `&socklen`: hàm sẽ điền IP và Port của người gửi (Server) vào đây.
        int len = recvfrom(
            params->sock,
            rx_buffer,
            sizeof(rx_buffer) - 1,
            0,
            (struct sockaddr *)&source_addr,
            &socklen
        );

        // Nếu `len < 0` nghĩa là xảy ra lỗi socket -> in mã lỗi `errno` và quay lại vòng lặp chờ tiếp.
        if (len < 0) {
            Serial.printf("UDP recv error: %d\n", errno);
            continue;
        }

        // Gắn ký tự null terminator `'\0'` ngay sau byte cuối cùng vừa nhận để biến
        // `rx_buffer` thành chuỗi C hợp lệ trước khi đem so sánh bằng `strcmp()`.
        rx_buffer[len] = '\0';

        // Kiểm tra nội dung gói tin nhận được có trùng khớp hoàn toàn với `"HELLO_ACK"` không
        // (`strcmp` trả về `0` khi hai chuỗi giống nhau từng ký tự).
        if (strcmp(rx_buffer, ACK_msg) == 0) {

            // Chuyển đổi địa chỉ IPv4 nguồn từ dạng nhị phân 32-bit (Network Byte Order)
            // sang chuỗi ký tự dễ đọc dạng "a.b.c.d" (Presentation format) để dùng cho TCP.
            inet_ntop(
                AF_INET,
                &source_addr.sin_addr,
                server_ip,
                sizeof(server_ip)
            );

            // In địa chỉ IP Server vừa phát hiện được ra cổng Serial.
            Serial.printf("Server found: %s\n", server_ip);

            // Ghi chuỗi `server_ip` vào hàng đợi 1 phần tử `ipQueue`.
            // `xQueueOverwrite` luôn ghi thành công (nếu hàng đợi đã đầy 1 phần tử thì ghi đè),
            // đồng thời lập tức đánh thức hàm `find_server()` đang ngủ chờ ở `xQueueReceive()`.
            xQueueOverwrite(
                params->ipQueue,
                server_ip
            );

            // Đã tìm thấy Server -> thoát vòng lặp `while (1)`.
            break;
        }
    }

    // QUY TẮC BẮT BUỘC CỦA FREERTOS: Một hàm Task tuyệt đối KHÔNG được phép `return`
    // ra khỏi cuối hàm (sẽ gây Panic/Reset ESP32). Khi hoàn thành công việc, Task
    // phải tự xóa chính mình bằng `vTaskDelete(NULL)`.
    vTaskDelete(NULL);
}


/**
 * @brief Tác vụ FreeRTOS liên tục phát quảng bá (UDP Broadcast) bản tin tìm Server mỗi 1 giây.
 *
 * @details
 *  Chạy song song với `recv_udp`. Cứ mỗi 1000ms lại gửi chuỗi `"HELLO_RX"` tới
 *  địa chỉ `255.255.255.255:5000` để Server trong mạng LAN nghe thấy và phản hồi
 *  `"HELLO_ACK"`. Task này sẽ bị hàm `find_server()` xóa đi bằng `vTaskDelete(sendHandle)`
 *  ngay khi tìm thấy Server hoặc hết timeout 15 giây.
 *
 * @param pvParameters Con trỏ `void*` trỏ tới struct `udp_task_params_t`.
 */
void send_udp(void *pvParameters)
{
    // Ép kiểu tham số `void *` về con trỏ struct `udp_task_params_t *`.
    udp_task_params_t *params =
        (udp_task_params_t *)pvParameters;

    // Lặp vô hạn gửi gói quảng bá định kỳ cho tới khi bị `find_server()` dừng lại.
    while (1) {
        // Gửi gói tin UDP không kết nối (`sendto`) tới địa chỉ Broadcast lưu trong `dest_addr`:
        //  - `params->sock`: socket UDP đã bật quyền `SO_BROADCAST`.
        //  - `params->payload`: chuỗi `"HELLO_RX"`.
        //  - `strlen(params->payload)`: độ dài chuỗi (không tính byte `'\0'`).
        //  - `0`: không dùng cờ đặc biệt.
        //  - `&params->dest_addr`: địa chỉ đích (255.255.255.255, cổng 5000).
        int err = sendto(
            params->sock,
            params->payload,
            strlen(params->payload),
            0,
            (struct sockaddr *)&params->dest_addr,
            sizeof(params->dest_addr)
        );

        // Kiểm tra kết quả gửi: âm là lỗi mạng, >= 0 là số byte đã truyền thành công.
        if (err < 0) {
            Serial.printf("UDP send error: %d\n", errno);
        } else {
            Serial.printf("UDP sent %d bytes\n", err);
        }

        // Nhường CPU cho các tác vụ khác và ngủ 1000 mili-giây (1 giây) trước lần phát kế tiếp.
        // Macro `pdMS_TO_TICKS(1000)` tự quy đổi 1000ms sang số nhịp tick của FreeRTOS.
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}


<<<<<<< HEAD
int find_server(char *server_ip, unsigned long timeout_ms)
=======
/**
 * @brief Điều phối quá trình tự động tìm kiếm địa chỉ IP Server trong mạng LAN (timeout 15 giây).
 *
 * @details
 *  Quy trình thực hiện:
 *   1. Tạo socket UDP (`SOCK_DGRAM`) và bật tùy chọn `SO_BROADCAST` cho phép phát quảng bá.
 *   2. Tạo hàng đợi FreeRTOS `ipQueue` (1 ô, mỗi ô rộng `INET_ADDRSTRLEN` = 16 byte).
 *   3. Khởi chạy đồng thời 2 FreeRTOS Task: `UDP_RECV` (lắng nghe ACK) và `UDP_SEND` (gửi HELLO mỗi 1s).
 *   4. Chặn chờ kết quả từ `ipQueue` tối đa 15 giây bằng `xQueueReceive()`.
 *   5. Dọn dẹp triệt để các Task còn chạy, xóa hàng đợi và đóng socket UDP để không rò rỉ bộ nhớ.
 *
 * @param server_ip Con trỏ tới mảng ký tự đầu ra (tối thiểu 16 byte) để nhận chuỗi IPv4 của Server.
 * @return int      `0` nếu tìm thấy Server thành công; `-1` nếu lỗi khởi tạo hoặc hết 15 giây không thấy.
 */
int find_server(char *server_ip)
>>>>>>> fe84a8abb658bb221f2526f0af4e4d6878dc64de
{
    // Chuỗi tín hiệu "chào hỏi" phát ra toàn mạng LAN để Server nhận diện nút ESP32.
    char msg[] = "HELLO_RX";

    // Khai báo và khởi tạo sạch toàn bộ struct địa chỉ đích bằng 0.
    struct sockaddr_in dest_addr = {0};

    // Cấu hình họ địa chỉ IPv4 (`AF_INET`).
    dest_addr.sin_family = AF_INET;
    // Chuyển chuỗi `"255.255.255.255"` thành số nguyên địa chỉ IPv4 32-bit dạng mạng.
    dest_addr.sin_addr.s_addr = inet_addr(BROADCAST_ADDR);
    // Chuyển số cổng `UDP_PORT` (5000) từ thứ tự byte của CPU (Little-Endian trên ESP32)
    // sang thứ tự byte chuẩn mạng Internet (Big-Endian) bằng hàm `htons()` (Host-To-Network Short).
    dest_addr.sin_port = htons(UDP_PORT);

    // Chọn họ giao thức IPv4 và giao thức tầng IP mặc định cho UDP.
    int addr_family = AF_INET;
    int ip_protocol = IPPROTO_IP;

    // Tạo socket UDP (`SOCK_DGRAM` = Datagram, truyền theo từng gói tin rời rạc không cần bắt tay).
    int sock = socket(addr_family, SOCK_DGRAM, ip_protocol);

    // Kiểm tra tạo socket thất bại (trả về số âm).
    if (sock < 0) {
        Serial.printf("Socket creation failed: %d\n", errno);
        return -1;
    }

    // Biến cờ giá trị `1` (bật) để cấp phép gửi gói tin quảng bá (Broadcast) cho socket.
    // Mặc định hệ điều hành/lwIP khóa quyền broadcast để tránh vô tình làm ngập mạng.
    int broadcast = 1;

    // Áp dụng tùy chọn `SO_BROADCAST` ở tầng socket (`SOL_SOCKET`).
    if (setsockopt(
            sock,
            SOL_SOCKET,
            SO_BROADCAST,
            &broadcast,
            sizeof(broadcast)) < 0) {

        Serial.printf("SO_BROADCAST failed: %d\n", errno);
        // Giải phóng socket vừa tạo trước khi trả về lỗi để tránh rò rỉ tài nguyên (resource leak).
        close(sock);
        return -1;
    }

    // Tạo hàng đợi FreeRTOS gồm 1 phần tử, mỗi phần tử dài `INET_ADDRSTRLEN` (16 byte)
    // để tác vụ `recv_udp` truyền an toàn chuỗi IP Server về lại hàm `find_server()`.
    QueueHandle_t ipQueue = xQueueCreate(
        1,
        INET_ADDRSTRLEN
    );

    // Nếu hết RAM heap không cấp phát được hàng đợi -> đóng socket và báo lỗi.
    if (ipQueue == NULL) {
        Serial.println("Queue creation failed");
        close(sock);
        return -1;
    }

    // Đóng gói tham số cho Task nhận (`UDP_RECV`) bằng cú pháp khởi tạo chỉ định trường (C99 designated initializer).
    // Lưu ý vòng đời biến: `recv_param` và `send_param` nằm trên stack của `find_server()`,
    // điều này an toàn vì `find_server()` chỉ kết thúc SAU KHI cả 2 Task đều đã dừng hẳn.
    udp_recv_params_t recv_param = {
        .sock = sock,
        .ipQueue = ipQueue
    };

    // Đóng gói tham số cho Task gửi (`UDP_SEND`).
    udp_task_params_t send_param = {
        .sock = sock,
        .dest_addr = dest_addr,
        .payload = msg
    };

    // Hai tay cầm (Handle) để lưu định danh của 2 Task phục vụ việc dừng/xóa Task sau này.
    TaskHandle_t recvHandle = NULL;
    TaskHandle_t sendHandle = NULL;

    // Tạo tác vụ nhận phản hồi UDP TRƯỚC khi phát gói hỏi để không bao giờ bỏ lỡ gói trả lời sớm:
    //  - Hàm thực thi: `recv_udp`
    //  - Tên debug: `"UDP_RECV"`
    //  - Kích thước Stack: `3072` byte (đủ cho lwIP socket + `Serial.printf` + bộ đệm cục bộ)
    //  - Tham số truyền vào: `&recv_param`
    //  - Độ ưu tiên (Priority): `5`
    //  - Lưu handle vào: `&recvHandle`
    if (xTaskCreate(
            recv_udp,
            "UDP_RECV",
            3072,
            &recv_param,
            5,
            &recvHandle
        ) != pdPASS) {

        Serial.println("Cannot create receive task");

        // Dọn dẹp toàn bộ tài nguyên đã cấp phát trước khi thoát lỗi.
        vQueueDelete(ipQueue);
        close(sock);
        return -1;
    }

    // Tạo tác vụ gửi quảng bá `"HELLO_RX"` định kỳ mỗi 1 giây:
    // Stack 3072 byte, độ ưu tiên 5, lưu handle vào `&sendHandle`.
    if (xTaskCreate(
            send_udp,
            "UDP_SEND",
            3072,
            &send_param,
            5,
            &sendHandle
        ) != pdPASS) {

        Serial.println("Cannot create send task");

        // Vì Task nhận đã tạo thành công ở bước trước nên phải xóa nó đi cùng hàng đợi và socket.
        vTaskDelete(recvHandle);
        vQueueDelete(ipQueue);
        close(sock);
        return -1;
    }

    Serial.println("Searching for server...");

    // Tạm dừng tác vụ hiện tại (`setup()` / `loopTask`) để chờ nhận chuỗi IP từ hàng đợi `ipQueue`,
    // thời gian chờ tối đa là 15000ms (15 giây):
    //  - Nếu `recv_udp` nhận được `"HELLO_ACK"`, hàm trả về `pdPASS` ngay lập tức và chép IP vào `server_ip`.
    //  - Nếu hết 15 giây không có phản hồi, hàm trả về `errQUEUE_EMPTY` (khác `pdPASS`).
    BaseType_t result = xQueueReceive(
        ipQueue,
        server_ip,
        pdMS_TO_TICKS(timeout_ms)
    );

    // Dù tìm thấy hay hết giờ, Task phát quảng bá `send_udp` (vòng lặp vô hạn) đều phải bị dừng lại.
    vTaskDelete(sendHandle);

    if (result == pdPASS) {
        // Trường hợp thành công: `recv_udp` đã tự thoát vòng lặp và tự gọi `vTaskDelete(NULL)` rồi,
        // nên tuyệt đối KHÔNG gọi `vTaskDelete(recvHandle)` lần nữa (tránh lỗi xóa Task đã chết).
        Serial.printf("Found server IP: %s\n", server_ip);

    } else {
        // Trường hợp hết giờ (Timeout 15s): Task `recv_udp` vẫn đang kẹt chờ trong `recvfrom()`,
        // nên cần cưỡng chế xóa `recvHandle` để tránh rò rỉ Task và truy cập stack đã giải phóng.
        Serial.println("Server discovery timeout");

        vTaskDelete(recvHandle);
    }

    // Giải phóng hàng đợi FreeRTOS và đóng socket UDP dùng cho khâu tìm kiếm.
    vQueueDelete(ipQueue);
    close(sock);

    // Trả về `0` nếu tìm thấy Server, ngược lại trả về `-1` để `ESP_SIDE.ino` biết mà thử lại.
    return (result == pdPASS) ? 0 : -1;
}

/* ============================================================================
 *        PHẦN 2: KẾT NỐI VÀ TRUYỀN NHẬN TCP CLIENT KHÔNG CHẶN (NON-BLOCKING)
 * ============================================================================
 */

/**
 * @brief Tạo TCP socket, kết nối tới Server và chuyển sang chế độ Non-blocking.
 *
 * @details
 *  Chiến lược kết nối hai bước rất phổ biến trong hệ thống nhúng:
 *   - Bước 1: Giữ socket ở chế độ mặc định (Blocking) khi gọi `connect()` để
 *     quá trình bắt tay 3 bước TCP (SYN -> SYN-ACK -> ACK) hoàn tất gọn gàng
 *     và báo kết quả thành công/thất bại ngay lập tức.
 *   - Bước 2: Sau khi đã kết nối xong, dùng `fcntl()` bật cờ `O_NONBLOCK`.
 *     Từ lúc này, mọi lệnh `send()` và `recv()` trong `loop()` sẽ trả về ngay
 *     lập tức thay vì chờ mạng, giúp vòng lặp đọc cảm biến & bơm nước không bao giờ bị treo.
 *
 * @param host_ip Chuỗi địa chỉ IPv4 của Server tìm được từ `find_server()`.
 * @return int    File descriptor của TCP socket (>= 0) nếu thành công; `-1` nếu thất bại.
 */
int tcp_client_setup(char *host_ip)
{
    // Khởi tạo tạm biến họ địa chỉ và mã giao thức.
    int addr_family = 0;
    int ip_protocol = 0;

    // Khai báo và xóa trắng về 0 cấu trúc lưu địa chỉ IP + Port của TCP Server.
    struct sockaddr_in dest_addr = {};

    // Chuyển đổi chuỗi IP dạng văn bản (VD: `"192.168.1.10"`) sang dạng nhị phân IPv4
    // và ghi trực tiếp vào trường `dest_addr.sin_addr` (`pton` = Presentation to Network).
    inet_pton(AF_INET, host_ip, &dest_addr.sin_addr);

    // Gán họ địa chỉ IPv4 và chuyển cổng TCP (5007) sang thứ tự byte mạng (Big-Endian).
    dest_addr.sin_family = AF_INET;
    dest_addr.sin_port = htons(TCP_PORT);

    addr_family = AF_INET;
    ip_protocol = IPPROTO_IP;

    // Tạo socket TCP (`SOCK_STREAM` = dòng byte tin cậy, có thứ tự, có kiểm soát lỗi truyền).
    int client_sock = socket(addr_family, SOCK_STREAM, ip_protocol);

    // Nếu tạo socket thất bại (trả về số âm) -> in `errno` và trả về `-1`.
    if (client_sock < 0) {
        Serial.printf("Unable to create socket: errno %d\n", errno);
        return -1;
    }

    Serial.printf("Socket created, connecting to %s:%d\n", host_ip, TCP_PORT);

    // Thực hiện kết nối TCP (bắt tay 3 bước) tới Server ở địa chỉ `dest_addr`.
    // Trả về `0` khi kết nối thành công, trả về `-1` nếu Server chưa mở cổng hoặc từ chối.
    int err = connect(
        client_sock,
        (struct sockaddr *)&dest_addr,
        sizeof(dest_addr)
    );

    // Nếu không kết nối được -> đóng socket để không rò rỉ file descriptor rồi báo `-1`.
    if (err != 0) {
        Serial.printf("Socket unable to connect: errno %d\n", errno);
        close(client_sock);
        return -1;
    }

    // ==== CHUYỂN SANG NON-BLOCKING ====
    // Bước A: Đọc tập cờ trạng thái hiện tại của socket bằng lệnh `F_GETFL` (Get File Flags).
    int flags = fcntl(client_sock, F_GETFL, 0);
    // Bước B: Dùng phép OR bit (`flags | O_NONBLOCK`) để bật thêm cờ không chặn mà vẫn giữ
    // nguyên các cờ cũ, rồi ghi lại bằng lệnh `F_SETFL` (Set File Flags).
    // Nếu bước đọc hoặc bước ghi cờ thất bại -> đóng socket và báo lỗi `-1`.
    if (flags < 0 || fcntl(client_sock, F_SETFL, flags | O_NONBLOCK) < 0) {
        Serial.printf("fcntl O_NONBLOCK failed: errno %d\n", errno);
        close(client_sock);
        return -1;
    }

    Serial.println("Successfully connected (non-blocking)");

    // Trả về mã định danh socket TCP đã kết nối sẵn sàng cho `ESP_SIDE.ino` lưu vào biến `sock`.
    return client_sock;
}


<<<<<<< HEAD
bool tcp_send(int sock, const char *payload)
=======
/**
 * @brief Gửi một chuỗi dữ liệu (JSON cảm biến) lên Server qua TCP socket Non-blocking.
 *
 * @details
 *  Vì socket đang ở chế độ `O_NONBLOCK`, nếu mạng chậm làm bộ đệm gửi TCP bị đầy,
 *  `send()` sẽ không dừng chương trình để chờ mà lập tức trả về `-1` kèm mã lỗi
 *  `EAGAIN` hoặc `EWOULDBLOCK`. Hàm xử lý trường hợp này một cách êm ái (bỏ qua
 *  gói hiện tại, chờ chu kỳ 2 giây sau gửi bản đo mới nhất).
 *
 * @param sock    Số định danh TCP socket đã kết nối.
 * @param payload Chuỗi kết thúc bằng `'\0'` cần gửi lên Server.
 */
void tcp_send(int sock, char *payload)
>>>>>>> fe84a8abb658bb221f2526f0af4e4d6878dc64de
{
    // Gửi toàn bộ nội dung chuỗi `payload` (không gửi kèm ký tự kết thúc `'\0'`).
    int err = send(sock, payload, strlen(payload), 0);

    // Kiểm tra nếu lời gọi `send()` báo lỗi (`err < 0`):
    if (err < 0) {
        // Phân biệt 2 nhóm nguyên nhân:
        // 1. `EAGAIN` / `EWOULDBLOCK`: Không phải lỗi đứt mạng, chỉ là bộ đệm gửi TCP tạm đầy.
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            // Buffer TCP đầy, chưa gửi được — bỏ qua lần này
            Serial.println("TCP send: would block, skipped");
            return true;
        } else {
            // 2. Các mã lỗi khác (VD: ECONNRESET, EPIPE, ENOTCONN): kết nối thực sự gặp sự cố.
            Serial.printf("Error occurred during sending: errno %d\n", errno);
            return false;
        }
    }

    return err > 0;
}


<<<<<<< HEAD
bool tcp_recv(int sock, char rx_buffer[TCP_RX_BUFFER_SIZE])
{
=======
/**
 * @brief Thăm dò và đọc dữ liệu lệnh điều khiển từ Server qua TCP socket Non-blocking.
 *
 * @details
 *  Kiểm tra xem Server có gửi bản tin JSON điều khiển nào về hay không mà không
 *  làm dừng vòng lặp `loop()`:
 *   - `len > 0`: Nhận được `len` byte dữ liệu -> kết thúc chuỗi bằng `'\0'` và in ra Serial.
 *   - `len == 0`: Phía Server đã chủ động đóng kết nối TCP một cách bình thường (gửi gói FIN).
 *   - `len < 0` với `EAGAIN` / `EWOULDBLOCK`: Hiện tại không có dữ liệu mới -> hoàn toàn bình thường, thoát im lặng.
 *   - `len < 0` với `errno` khác: Xảy ra lỗi đường truyền TCP thực sự -> in mã lỗi ra Serial.
 *
 * @param sock      Số định danh TCP socket đã kết nối.
 * @param rx_buffer Mảng bộ đệm kích thước `TCP_RX_BUFFER_SIZE` (256 byte) để chứa dữ liệu nhận được.
 */
void tcp_recv(int sock, char rx_buffer[TCP_RX_BUFFER_SIZE])
{

    // Đọc tối đa `TCP_RX_BUFFER_SIZE - 1` byte (255 byte), chừa lại 1 byte cuối cho ký tự `'\0'`.
    // Do socket là Non-blocking, hàm trả về ngay lập tức nếu chưa có dữ liệu đến.
>>>>>>> fe84a8abb658bb221f2526f0af4e4d6878dc64de
    int len = recv(sock, rx_buffer, TCP_RX_BUFFER_SIZE - 1, 0);

    if (len > 0) {
        // Đã nhận được dữ liệu thực tế -> đặt ký tự kết thúc chuỗi `'\0'` ngay sau byte cuối cùng.
        rx_buffer[len] = '\0';
        Serial.printf("Received %d bytes:\n", len);
        Serial.println(rx_buffer);
        return true;
    }
    else if (len == 0) {
        // Trong chuẩn BSD Socket TCP, `recv()` trả về đúng `0` có nghĩa là đầu bên kia (Server)
        // đã đóng kết nối một cách hợp lệ (EOF / TCP FIN).
        Serial.println("Server disconnected");
        return false;
    }
    else {
        // Nhánh `len < 0`: kiểm tra xem là trạng thái "chưa có dữ liệu" hay là lỗi thật.
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
<<<<<<< HEAD
            // Không có dữ liệu — im lặng, không in lỗi
            return true;
=======
            // Không có dữ liệu — im lặng, không in lỗi (trạng thái bình thường của Non-blocking polling)
>>>>>>> fe84a8abb658bb221f2526f0af4e4d6878dc64de
        } else {
            // Lỗi socket thực sự (mất mạng, reset kết nối...) -> in mã `errno` để chẩn đoán.
            Serial.printf("recv failed: errno %d\n", errno);
            return false;
        }
    }
}

/**
 * @brief Đóng kết nối TCP và giải phóng tài nguyên socket một cách gọn gàng.
 *
 * @param sock Số định danh TCP socket cần đóng (nếu là `-1` tức chưa mở thì không làm gì).
 */
void tcp_close(int sock)
{
    // Chỉ thực hiện đóng khi `sock` là một socket hợp lệ (khác `-1`).
    if (sock != -1) {
        Serial.println("Shutting down socket...");

        // `shutdown(sock, 0)` (tương đương `SHUT_RD`): vô hiệu hóa chiều nhận dữ liệu trên socket
        // trước khi giải phóng hoàn toàn kết nối.
        shutdown(sock, 0);
        // Trả lại file descriptor socket và bộ đệm liên quan cho ngăn xếp mạng lwIP.
        close(sock);
    }
}
