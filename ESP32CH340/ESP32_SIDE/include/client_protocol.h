
#ifndef CLIENT_PROTOCOL_H
#define CLIENT_PROTOCOL_H

// Arduino phải được include trước các thư viện socket
#include <Arduino.h>

#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <errno.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <fcntl.h>

#include "esp_netif.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#define BROADCAST_ADDR "255.255.255.255"
#define TCP_PORT 5007
#define UDP_PORT 5000
#define TCP_RX_BUFFER_SIZE 256

typedef struct {
    int sock;
    QueueHandle_t ipQueue;
} udp_recv_params_t;

typedef struct {
    int sock;
    struct sockaddr_in dest_addr;
    char *payload;
} udp_task_params_t;

void recv_udp(void *pvParameters);
void send_udp(void *pvParameters);

int find_server(char *server_ip, unsigned long timeout_ms);

int tcp_client_setup(char *host_ip);

bool tcp_send(int sock, const char *payload);
bool tcp_recv(int sock, char rx_buffer[TCP_RX_BUFFER_SIZE]);
void tcp_close(int sock);

#endif
