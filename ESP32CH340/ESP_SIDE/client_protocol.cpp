
#include "client_protocol.h"

void recv_udp(void *pvParameters)
{
    udp_recv_params_t *params =
        (udp_recv_params_t *)pvParameters;

    struct sockaddr_in source_addr;
    socklen_t socklen = sizeof(source_addr);

    char rx_buffer[128];
    char server_ip[INET_ADDRSTRLEN];

    const char ACK_msg[] = "HELLO_ACK";

    while (1) {
        socklen = sizeof(source_addr);

        int len = recvfrom(
            params->sock,
            rx_buffer,
            sizeof(rx_buffer) - 1,
            0,
            (struct sockaddr *)&source_addr,
            &socklen
        );

        if (len < 0) {
            Serial.printf("UDP recv error: %d\n", errno);
            continue;
        }

        rx_buffer[len] = '\0';

        if (strcmp(rx_buffer, ACK_msg) == 0) {

            inet_ntop(
                AF_INET,
                &source_addr.sin_addr,
                server_ip,
                sizeof(server_ip)
            );

            Serial.printf("Server found: %s\n", server_ip);

            xQueueOverwrite(
                params->ipQueue,
                server_ip
            );

            break;
        }
    }

    vTaskDelete(NULL);
}


void send_udp(void *pvParameters)
{
    udp_task_params_t *params =
        (udp_task_params_t *)pvParameters;

    while (1) {
        int err = sendto(
            params->sock,
            params->payload,
            strlen(params->payload),
            0,
            (struct sockaddr *)&params->dest_addr,
            sizeof(params->dest_addr)
        );

        if (err < 0) {
            Serial.printf("UDP send error: %d\n", errno);
        } else {
            Serial.printf("UDP sent %d bytes\n", err);
        }

        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}


int find_server(char *server_ip, unsigned long timeout_ms)
{
    char msg[] = "HELLO_RX";

    struct sockaddr_in dest_addr = {0};

    dest_addr.sin_family = AF_INET;
    dest_addr.sin_addr.s_addr = inet_addr(BROADCAST_ADDR);
    dest_addr.sin_port = htons(UDP_PORT);

    int addr_family = AF_INET;
    int ip_protocol = IPPROTO_IP;

    int sock = socket(addr_family, SOCK_DGRAM, ip_protocol);

    if (sock < 0) {
        Serial.printf("Socket creation failed: %d\n", errno);
        return -1;
    }

    int broadcast = 1;

    if (setsockopt(
            sock,
            SOL_SOCKET,
            SO_BROADCAST,
            &broadcast,
            sizeof(broadcast)) < 0) {

        Serial.printf("SO_BROADCAST failed: %d\n", errno);
        close(sock);
        return -1;
    }

    QueueHandle_t ipQueue = xQueueCreate(
        1,
        INET_ADDRSTRLEN
    );

    if (ipQueue == NULL) {
        Serial.println("Queue creation failed");
        close(sock);
        return -1;
    }

    udp_recv_params_t recv_param = {
        .sock = sock,
        .ipQueue = ipQueue
    };

    udp_task_params_t send_param = {
        .sock = sock,
        .dest_addr = dest_addr,
        .payload = msg
    };

    TaskHandle_t recvHandle = NULL;
    TaskHandle_t sendHandle = NULL;

    if (xTaskCreate(
            recv_udp,
            "UDP_RECV",
            3072,
            &recv_param,
            5,
            &recvHandle
        ) != pdPASS) {

        Serial.println("Cannot create receive task");

        vQueueDelete(ipQueue);
        close(sock);
        return -1;
    }

    if (xTaskCreate(
            send_udp,
            "UDP_SEND",
            3072,
            &send_param,
            5,
            &sendHandle
        ) != pdPASS) {

        Serial.println("Cannot create send task");

        vTaskDelete(recvHandle);
        vQueueDelete(ipQueue);
        close(sock);
        return -1;
    }

    Serial.println("Searching for server...");

    BaseType_t result = xQueueReceive(
        ipQueue,
        server_ip,
        pdMS_TO_TICKS(timeout_ms)
    );

    vTaskDelete(sendHandle);

    if (result == pdPASS) {

        Serial.printf("Found server IP: %s\n", server_ip);

    } else {

        Serial.println("Server discovery timeout");

        vTaskDelete(recvHandle);
    }

    vQueueDelete(ipQueue);
    close(sock);

    return (result == pdPASS) ? 0 : -1;
}

int tcp_client_setup(char *host_ip)
{
    int addr_family = 0;
    int ip_protocol = 0;

    struct sockaddr_in dest_addr = {};

    inet_pton(AF_INET, host_ip, &dest_addr.sin_addr);

    dest_addr.sin_family = AF_INET;
    dest_addr.sin_port = htons(TCP_PORT);

    addr_family = AF_INET;
    ip_protocol = IPPROTO_IP;

    int client_sock = socket(addr_family, SOCK_STREAM, ip_protocol);

    if (client_sock < 0) {
        Serial.printf("Unable to create socket: errno %d\n", errno);
        return -1;
    }

    Serial.printf("Socket created, connecting to %s:%d\n", host_ip, TCP_PORT);

    int err = connect(
        client_sock,
        (struct sockaddr *)&dest_addr,
        sizeof(dest_addr)
    );

    if (err != 0) {
        Serial.printf("Socket unable to connect: errno %d\n", errno);
        close(client_sock);
        return -1;
    }

    // ==== CHUYỂN SANG NON-BLOCKING ====
    int flags = fcntl(client_sock, F_GETFL, 0);
    if (flags < 0 || fcntl(client_sock, F_SETFL, flags | O_NONBLOCK) < 0) {
        Serial.printf("fcntl O_NONBLOCK failed: errno %d\n", errno);
        close(client_sock);
        return -1;
    }

    Serial.println("Successfully connected (non-blocking)");

    return client_sock;
}


bool tcp_send(int sock, const char *payload)
{
    int err = send(sock, payload, strlen(payload), 0);

    if (err < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            // Buffer TCP đầy, chưa gửi được — bỏ qua lần này
            Serial.println("TCP send: would block, skipped");
            return true;
        } else {
            Serial.printf("Error occurred during sending: errno %d\n", errno);
            return false;
        }
    }

    return err > 0;
}


bool tcp_recv(int sock, char rx_buffer[TCP_RX_BUFFER_SIZE])
{
    int len = recv(sock, rx_buffer, TCP_RX_BUFFER_SIZE - 1, 0);

    if (len > 0) {
        rx_buffer[len] = '\0';
        Serial.printf("Received %d bytes:\n", len);
        Serial.println(rx_buffer);
        return true;
    }
    else if (len == 0) {
        Serial.println("Server disconnected");
        return false;
    }
    else {
        // len < 0
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            // Không có dữ liệu — im lặng, không in lỗi
            return true;
        } else {
            Serial.printf("recv failed: errno %d\n", errno);
            return false;
        }
    }
}

void tcp_close(int sock)
{
    if (sock != -1) {
        Serial.println("Shutting down socket...");

        shutdown(sock, 0);
        close(sock);
    }
}
