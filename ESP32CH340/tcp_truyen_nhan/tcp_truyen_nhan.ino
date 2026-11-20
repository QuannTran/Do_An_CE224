#include <WiFi.h>
#include <ArduinoJson.h>
#include "client_protocol.h"

const char* ssid = "quanne";
const char* password = "12345678";

char serverIP[INET_ADDRSTRLEN] = "";

int sock = -1;

unsigned long lastSendTime = 0;
const unsigned long sendInterval = 2000;

// Buffer chứa JSON đã serialize — cấp phát tĩnh để tránh phân mảnh heap
char json_buffer[256];

// Tạo JSON từ dữ liệu, trả về độ dài chuỗi (0 nếu lỗi)
size_t build_json(char *buf, size_t buf_size)
{
    JsonDocument doc;

    // TODO: thay bằng dữ liệu thật lấy từ các thư viện khác
    doc["device"]      = "esp32-01";
    doc["temperature"] = 25.5;
    doc["humidity"]    = 60.0;
    doc["soil_moisture"] = 45.0;
    doc["timestamp"]   = millis();

    return serializeJson(doc, buf, buf_size);
}

void setup() {
    Serial.begin(9600);

    WiFi.begin(ssid, password);

    while (WiFi.status() != WL_CONNECTED) {
        delay(500);
        Serial.print(".");
    }

    Serial.println("\nWiFi connected!");

    while (find_server(serverIP) == -1) {
        Serial.println("Retrying server discovery...");
    }

    sock = tcp_client_setup(serverIP);

    if (sock == -1) {
        Serial.println("TCP connection failed!");
    }
}

void loop() {
    if (sock != -1 && millis() - lastSendTime >= sendInterval) {

        lastSendTime = millis();

        size_t len = build_json(json_buffer, sizeof(json_buffer));

        if (len == 0) {
            Serial.println("JSON serialize failed!");
        } else {
            Serial.printf("Sending JSON (%u bytes): %s\n",
                          (unsigned)len, json_buffer);
            tcp_send(sock, json_buffer);
        }

        tcp_recv(sock);
    }
}