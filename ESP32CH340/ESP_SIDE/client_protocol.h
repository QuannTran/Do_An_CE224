/**
 * ============================================================================
 * @file    client_protocol.h
 * @brief   Khai báo giao thức mạng phía Client (ESP32) dùng BSD Socket (lwIP)
 *          và FreeRTOS cho hệ thống giám sát & điều khiển CE224.
 *
 * @details
 *  - Vai trò trong hệ thống CE224:
 *      Định nghĩa toàn bộ hằng số mạng, cấu trúc truyền tham số cho các tác vụ
 *      (Task) FreeRTOS, và giao diện hàm cho hai giai đoạn kết nối mạng:
 *       1. Tự động tìm kiếm địa chỉ IP của Server (OrangePi / PC) trong mạng LAN
 *          bằng cơ chế phát quảng bá UDP Broadcast (`find_server`).
 *       2. Thiết lập kênh TCP Client chế độ không chặn (Non-blocking) để gửi
 *          gói tin JSON cảm biến và nhận lệnh JSON điều khiển bơm từ Server
 *          (`tcp_client_setup`, `tcp_send`, `tcp_recv`, `tcp_close`).
 *  - Đầu vào (Input):
 *      + Kết nối Wi-Fi đã sẵn sàng (ESP32 đã có IP từ Router qua DHCP).
 *      + Chuỗi payload JSON cần gửi đi, hoặc bộ đệm nhận lệnh điều khiển.
 *  - Đầu ra (Output):
 *      + Địa chỉ IPv4 của Server tìm được qua UDP Broadcast.
 *      + Số định danh socket TCP (`int sock`, >= 0 nếu thành công, -1 nếu lỗi).
 *      + Dữ liệu lệnh điều khiển nhận từ Server ghi vào `rx_buffer`.
 *  - Liên kết với các file khác:
 *      + Triển khai chi tiết tại: `client_protocol.cpp`.
 *      + Được `#include "client_protocol.h"` và sử dụng trực tiếp trong
 *        `setup()` và `loop()` của `ESP_SIDE.ino`.
 * ============================================================================
 */

/*
 * Header Guard truyền thống (`#ifndef` / `#define` / `#endif`):
 * Ngăn trình biên dịch chèn trùng nội dung file này nếu được include từ nhiều nơi.
 */
#ifndef CLIENT_PROTOCOL_H
#define CLIENT_PROTOCOL_H

/* ============================================================================
 * NHÓM THƯ VIỆN NỀN TẢNG (ARDUINO, POSIX/LWIP SOCKET, ESP-IDF, FREERTOS)
 * ============================================================================
 */

// LƯU Ý QUAN TRỌNG: Thư viện `<Arduino.h>` PHẢI được `#include` TRƯỚC các
// header BSD socket (lwIP) để tránh xung đột macro/kiểu dữ liệu trên ESP32 Arduino Core.
// Cung cấp đối tượng `Serial` (in log debug) và các định nghĩa lõi Arduino.
#include <Arduino.h>

// Thư viện chuẩn C xử lý chuỗi/bộ nhớ: cung cấp `strlen()`, `strcmp()`.
#include <string.h>
// Thư viện chuẩn POSIX hệ điều hành: cung cấp hàm `close()` để đóng socket.
#include <unistd.h>
// Thư viện BSD Socket (lwIP trên ESP32): cung cấp `socket()`, `connect()`, `send()`,
// `recv()`, `sendto()`, `recvfrom()`, `setsockopt()`, `shutdown()`, `SOCK_STREAM`, `SOCK_DGRAM`.
#include <sys/socket.h>
// Thư viện mã lỗi hệ thống: cung cấp biến toàn cục `errno` và các mã lỗi `EAGAIN`, `EWOULDBLOCK`.
#include <errno.h>
// Thư viện định nghĩa cấu trúc địa chỉ mạng & tên miền (DNS/host).
#include <netdb.h>
// Thư viện chuyển đổi định dạng địa chỉ IP & thứ tự byte mạng:
// cung cấp `inet_addr()`, `inet_pton()`, `inet_ntop()`, `htons()`, `INET_ADDRSTRLEN`.
#include <arpa/inet.h>
// Thư viện điều khiển cờ file descriptor: cung cấp `fcntl()`, `F_GETFL`, `F_SETFL`, `O_NONBLOCK`
// dùng để chuyển TCP socket sang chế độ không chặn (Non-blocking).
#include <fcntl.h>

// Header giao diện mạng (Network Interface) của ESP-IDF nền tảng bên dưới Arduino-ESP32.
#include "esp_netif.h"

// Nhóm thư viện hệ điều hành thời gian thực FreeRTOS tích hợp sẵn trên ESP32:
#include "freertos/FreeRTOS.h" // Kiểu cơ bản (`BaseType_t`), macro `pdPASS`, `pdMS_TO_TICKS()`.
#include "freertos/task.h"     // Quản lý luồng/tác vụ: `xTaskCreate()`, `vTaskDelay()`, `vTaskDelete()`, `TaskHandle_t`.
#include "freertos/queue.h"    // Hàng đợi liên tác vụ: `xQueueCreate()`, `xQueueOverwrite()`, `xQueueReceive()`, `vQueueDelete()`, `QueueHandle_t`.

/* ============================================================================
 * NHÓM HẰNG SỐ CẤU HÌNH GIAO THỨC MẠNG (MACROS)
 * ----------------------------------------------------------------------------
 * Các cổng (Port) và địa chỉ dưới đây PHẢI khớp đồng bộ với chương trình Server
 * chạy trên OrangePi / máy tính để hai bên bắt tay và trao đổi dữ liệu được.
 * ============================================================================
 */

// Địa chỉ quảng bá hạn chế IPv4: gói tin UDP gửi tới "255.255.255.255" sẽ được
// phát tới TẤT CẢ thiết bị đang cùng mạng LAN Wi-Fi với ESP32 để dò tìm Server.
#define BROADCAST_ADDR "255.255.255.255"

// Cổng TCP mà Server đang mở lắng nghe kết nối dữ liệu cảm biến & gửi lệnh điều khiển.
#define TCP_PORT 5007

// Cổng UDP mà Server đang lắng nghe gói tin tìm kiếm ("HELLO_RX") từ các ESP32.
#define UDP_PORT 5000

// Kích thước bộ đệm nhận dữ liệu TCP (tính bằng byte, bao gồm 1 byte kết thúc chuỗi `'\0'`).
#define TCP_RX_BUFFER_SIZE 256

/* ============================================================================
 * NHÓM CẤU TRÚC TRUYỀN THAM SỐ CHO CÁC TASK FREERTOS
 * ----------------------------------------------------------------------------
 * Hàm tạo tác vụ `xTaskCreate()` của FreeRTOS chỉ cho phép truyền DUY NHẤT một
 * con trỏ `void *pvParameters`. Do đó, khi một Task cần nhiều hơn 1 dữ liệu đầu
 * vào (ví dụ vừa cần socket vừa cần queue hoặc địa chỉ đích), ta gom tất cả
 * vào một `struct` rồi truyền địa chỉ của struct đó vào Task.
 * ============================================================================
 */

/**
 * @brief Gói tham số truyền vào tác vụ lắng nghe phản hồi UDP (`recv_udp`).
 */
typedef struct {
    int sock;               // Mã định danh (file descriptor) của UDP socket đang dùng chung
    QueueHandle_t ipQueue;  // Hàng đợi FreeRTOS (1 phần tử) để gửi IP Server tìm được về cho `find_server()`
} udp_recv_params_t;

/**
 * @brief Gói tham số truyền vào tác vụ phát quảng bá UDP định kỳ (`send_udp`).
 */
typedef struct {
    int sock;                       // Mã định danh của UDP socket đã bật cờ `SO_BROADCAST`
    struct sockaddr_in dest_addr;   // Cấu trúc chứa địa chỉ đích (IP `255.255.255.255` + cổng `UDP_PORT`)
    char *payload;                  // Con trỏ tới chuỗi tin nhắn cần phát đi (ví dụ `"HELLO_RX"`)
} udp_task_params_t;

/* ============================================================================
 * KHAI BÁO NGUYÊN MẪU HÀM (FUNCTION PROTOTYPES)
 * ============================================================================
 */

/**
 * @brief Tác vụ FreeRTOS lắng nghe phản hồi `"HELLO_ACK"` từ Server qua UDP.
 * @param pvParameters Con trỏ kiểu `udp_recv_params_t *` ép về `void *`.
 */
void recv_udp(void *pvParameters);

/**
 * @brief Tác vụ FreeRTOS gửi quảng bá chuỗi `"HELLO_RX"` qua UDP mỗi 1 giây.
 * @param pvParameters Con trỏ kiểu `udp_task_params_t *` ép về `void *`.
 */
void send_udp(void *pvParameters);

<<<<<<< HEAD
int find_server(char *server_ip, unsigned long timeout_ms);
=======
/**
 * @brief Tự động dò tìm địa chỉ IP của Server trong mạng LAN qua UDP Broadcast.
 * @param server_ip Bộ đệm đầu ra (tối thiểu `INET_ADDRSTRLEN` = 16 byte) để ghi chuỗi IP tìm được.
 * @return int `0` nếu tìm thấy Server trong vòng 15 giây; `-1` nếu lỗi hoặc hết thời gian chờ.
 */
int find_server(char *server_ip);
>>>>>>> fe84a8abb658bb221f2526f0af4e4d6878dc64de

/**
 * @brief Khởi tạo TCP Client socket, kết nối tới Server và chuyển socket sang chế độ Non-blocking.
 * @param host_ip Chuỗi địa chỉ IPv4 của Server (VD: `"192.168.1.10"`).
 * @return int    Số định danh socket TCP (>= 0) nếu thành công; `-1` nếu kết nối thất bại.
 */
int tcp_client_setup(char *host_ip);

<<<<<<< HEAD
bool tcp_send(int sock, const char *payload);
bool tcp_recv(int sock, char rx_buffer[TCP_RX_BUFFER_SIZE]);
=======
/**
 * @brief Gửi một chuỗi văn bản (JSON telemetry) qua TCP socket ở chế độ Non-blocking.
 * @param sock    Số định danh socket TCP đã kết nối.
 * @param payload Chuỗi kết thúc bằng `'\0'` cần truyền lên Server.
 */
void tcp_send(int sock, char *payload);

/**
 * @brief Kiểm tra và đọc dữ liệu lệnh từ Server qua TCP socket ở chế độ Non-blocking.
 * @param sock      Số định danh socket TCP đã kết nối.
 * @param rx_buffer Mảng bộ đệm kích thước `TCP_RX_BUFFER_SIZE` để chứa chuỗi nhận được.
 */
void tcp_recv(int sock, char rx_buffer[TCP_RX_BUFFER_SIZE]);

/**
 * @brief Ngắt kết nối và giải phóng tài nguyên của TCP socket một cách an toàn.
 * @param sock Số định danh socket TCP cần đóng (bỏ qua nếu `sock == -1`).
 */
>>>>>>> fe84a8abb658bb221f2526f0af4e4d6878dc64de
void tcp_close(int sock);

// Kết thúc Header Guard `CLIENT_PROTOCOL_H`.
#endif
