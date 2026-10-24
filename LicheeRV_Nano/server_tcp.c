// Server TCP cho Lichee RV Nano nhận dữ liệu cảm biến từ ESP32 qua JSON
// và trả về quyết định điều khiển máy bơm tưới cây.

#include <unistd.h> 
#include <stdio.h> 
#include <sys/socket.h> 
#include <stdlib.h> 
#include <netinet/in.h> 
#include <arpa/inet.h>
#include <string.h> 
#include <errno.h>

#include "cJSON.h"
#include "irrigation_control.h"

#define PORT 8080 
#define RX_BUFFER_SIZE 2048

int main(int argc, char const *argv[]) 
{ 
    int server_fd, new_socket; 
    struct sockaddr_in address; 
    int opt = 1; 

    // Khởi tạo module điều khiển tưới
    irrigation_init();

    // 1. Tạo socket TCP
    if ((server_fd = socket(AF_INET, SOCK_STREAM, 0)) == -1) 
    { 
        perror("Socket creation failed"); 
        exit(EXIT_FAILURE); 
    } 
       
    // 2. Cấu hình Socket options (cho phép tái sử dụng port ngay sau khi restart server)
    if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) 
    { 
        perror("setsockopt SO_REUSEADDR failed"); 
        close(server_fd);
        exit(EXIT_FAILURE); 
    } 
#ifdef SO_REUSEPORT
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEPORT, &opt, sizeof(opt));
#endif

    address.sin_family = AF_INET; 
    address.sin_addr.s_addr = INADDR_ANY; 
    address.sin_port = htons(PORT); 
       
    // 3. Bind socket vào Port
    if (bind(server_fd, (struct sockaddr *)&address, sizeof(address)) < 0) 
    { 
        perror("Bind failed"); 
        close(server_fd);
        exit(EXIT_FAILURE); 
    } 

    // 4. Lắng nghe kết nối (hàng đợi chờ tối đa 5 kết nối)
    if (listen(server_fd, 5) < 0) 
    { 
        perror("Listen failed"); 
        close(server_fd);
        exit(EXIT_FAILURE); 
    } 

    printf("====================================================\n");
    printf("   IRRIGATION TCP SERVER RUNNING ON PORT %d        \n", PORT);
    printf("   Waiting for ESP32 connection...                  \n");
    printf("====================================================\n\n");

    // VÒNG LẶP CHÍNH: Phục vụ liên tục từng chu kỳ gửi của ESP32
    while (1) 
    { 
        struct sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);

        printf("\n>>> Waiting for client to connect...\n");
        if ((new_socket = accept(server_fd, (struct sockaddr *)&client_addr, &client_len)) < 0) 
        { 
            perror("Accept failed"); 
            continue; 
        } 

        char client_ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &client_addr.sin_addr, client_ip, sizeof(client_ip));
        printf("[+] ESP32 connected from %s:%d\n", client_ip, ntohs(client_addr.sin_port));

        char rx_buffer[RX_BUFFER_SIZE] = {0};
        int total_bytes = 0;

        // Vòng lặp nhận dữ liệu tích lũy vào buffer cho đến khi nhận đủ bản tin JSON
        while (total_bytes < RX_BUFFER_SIZE - 1) 
        {
            char chunk[256] = {0};
            int valread = read(new_socket, chunk, sizeof(chunk) - 1);

            if (valread <= 0) 
            {
                // Client đóng kết nối hoặc có lỗi mạng
                if (valread == 0) {
                    printf("[i] Client disconnected/finished sending.\n");
                } else {
                    perror("[-] Read error");
                }
                break;
            }

            // Nối dữ liệu vừa đọc vào buffer tích lũy
            memcpy(rx_buffer + total_bytes, chunk, valread);
            total_bytes += valread;
            rx_buffer[total_bytes] = '\0';

            // Kiểm tra xem đã nhận được ký tự kết thúc '\n' hoặc chuỗi có dấu đóng '}' chưa
            if (strchr(chunk, '\n') != NULL || strchr(chunk, '}') != NULL) {
                break;
            }
        }

        if (total_bytes > 0) 
        {
            printf("[RAW RECEIVED (%d bytes)]: %s\n", total_bytes, rx_buffer);

            // 5. RÃ (PARSE) FILE JSON BẰNG cJSON
            cJSON *root = cJSON_Parse(rx_buffer);
            if (root == NULL) 
            {
                const char *error_ptr = cJSON_GetErrorPtr();
                printf("[-] Error parsing JSON: %s\n", error_ptr ? error_ptr : "Unknown error");
            } 
            else 
            {
                SensorData_t sensor_data = {0};

                // Lấy trường nhiệt độ (hỗ trợ cả "temp" lẫn "temperature")
                cJSON *item_temp = cJSON_GetObjectItem(root, "temp");
                if (!item_temp) item_temp = cJSON_GetObjectItem(root, "temperature");
                if (item_temp && cJSON_IsNumber(item_temp)) {
                    sensor_data.temperature = (float)item_temp->valuedouble;
                }

                // Lấy trường độ ẩm không khí (hỗ trợ "hum" hoặc "humidity")
                cJSON *item_hum = cJSON_GetObjectItem(root, "hum");
                if (!item_hum) item_hum = cJSON_GetObjectItem(root, "humidity");
                if (item_hum && cJSON_IsNumber(item_hum)) {
                    sensor_data.humidity = (float)item_hum->valuedouble;
                }

                // Lấy trường độ ẩm đất (hỗ trợ "soil" hoặc "soil_moisture")
                cJSON *item_soil = cJSON_GetObjectItem(root, "soil");
                if (!item_soil) item_soil = cJSON_GetObjectItem(root, "soil_moisture");
                if (item_soil && cJSON_IsNumber(item_soil)) {
                    sensor_data.soil_moisture = item_soil->valueint;
                }

                // 6. GỌI MODULE XỬ LÝ QUYẾT ĐỊNH TƯỚI Ở FILE C RIÊNG
                IrrigationDecision_t decision = evaluate_irrigation(&sensor_data);
/*
                // 7. TẠO GÓI TIN JSON PHẢN HỒI GỬI LẠI CHO ESP32
                cJSON *resp_root = cJSON_CreateObject();
                cJSON_AddNumberToObject(resp_root, "pump", decision.pump_state);
                cJSON_AddNumberToObject(resp_root, "duration", decision.duration_sec);
                cJSON_AddStringToObject(resp_root, "msg", decision.message);

                char *resp_str = cJSON_PrintUnformatted(resp_root);
                if (resp_str != NULL) 
                {
*/                    // Gửi chuỗi JSON kèm ký tự xuống dòng '\n'

				

                    char send_buffer[1];
                    snprintf(send_buffer, sizeof(send_buffer), "%s\n", resp_str
				);
                    
                    int sent_bytes = send(new_socket, send_buffer, strlen(send_buffer), 0);
                    printf("[-> SENT TO ESP32 (%d bytes)]: %s", sent_bytes, send_buffer);

                    free(resp_str);
                }

                cJSON_Delete(resp_root);
                cJSON_Delete(root);
            }
        }

        // 8. ĐÓNG KẾT NỐI CLIENT ĐỂ ESP32 VÀO DEEP SLEEP / DELAY 1 PHÚT
        close(new_socket);
        printf("[-] Connection closed. ESP32 can now sleep.\n");
        printf("----------------------------------------------------\n");
    }

    close(server_fd);
    return 0; 
}
