#include <WiFi.h>
#include <ArduinoJson.h>
#include <cstring>   

#include "client_protocol.h"
#include "dht22_sensor.h"
#include "lm393_soil_sensor.h"
#include "wifi_provisioning.h"

#define DEVICE_NAME "E25"

#define SOIL_ANALOG_PIN 32
#define DHT22_PIN 33
#define PUMP_PIN 4

/*
    DONE:   -HOẠT ĐỘNG VỀ CƠ BẢN LÀ ĐÚNG FUNCTION
    
            -KẾT NỐI VÀO SERVER ĐÃ ỔN

            -CÁC PERIPHERALS HOẠT ĐỘNG ĐÚNG
*/

/*
            -WIFI PROVISIONING QUA SOFT AP, LƯU WIFI VÀO FLASH (wifi_provisioning.cpp)

            -TỰ KẾT NỐI LẠI KHI RỚT WIFI HOẶC SERVER SẬP
*/

/*
    TODO:   -THÊM TÍNH NĂNG AUTO LIGHT SLEEP, 
            CẦN CHUYỂN TỪ FRAMEWORK ARDUINO SANG PLATFORM IO 
            (GPT NÓI MUỐN NGỦ PHẢI CÓ PLATFORM IO ĐỂ MỞ MENU CONFIG)
*/

// LM393SoilSensor::readPercentage() returns a value from 0 to 100.
const float SOIL_DRY_THRESHOLD = 40.0f;
const float SOIL_OK_THRESHOLD = 70.0f;

const unsigned long sendInterval = 1000;
const unsigned long reconnectInterval = 5000;
const unsigned long serverDiscoveryTimeout = 2000;

// Server trả lời mỗi gói gửi lên; im lặng quá lâu = server chết/treo/mất mạng -> nối lại
const unsigned long serverReplyTimeout = 10000;

char serverIP[INET_ADDRSTRLEN] = "";
char send_buffer[256];
char recv_buffer[TCP_RX_BUFFER_SIZE];
char controlJsonBuffer[TCP_RX_BUFFER_SIZE];
size_t controlJsonLength = 0;
int sock = -1;
unsigned long lastSendTime = 0;
unsigned long lastReconnectAttempt = 0;
unsigned long lastServerReply = 0;  
bool pumpOn = false;

LM393SoilSensor SoilSens(SOIL_ANALOG_PIN);
DHT22Sensor DHT22(DHT22_PIN);

enum Mode {
    MANUAL = 0,
    AUTO = 1
};

typedef struct {
    float temperature;
    float humidity;
    float soil_moisture;
} SensorData_t;

typedef struct {
    Mode mode;
    bool is_pump;
} ActuatorData_t;

SensorData_t DATA = {0.0f, 0.0f, 0.0f};
ActuatorData_t ACT = {AUTO, false};

size_t build_json(char *buf, size_t buf_size, const SensorData_t &sens)
{
    JsonDocument doc;

    doc["device"] = DEVICE_NAME;
    doc["temperature"] = sens.temperature;
    doc["humidity"] = sens.humidity;
    doc["soil_moisture"] = sens.soil_moisture;
    doc["timestamp"] = millis();

    return serializeJson(doc, buf, buf_size);
}


bool parse_json(const char *signal, ActuatorData_t &act)
{
    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, signal);
    if (error) {
        Serial.printf("Control JSON parse failed: %s\n", error.c_str());
        return false;
    }

    // Validate types
    if (!doc["mode"].is<const char *>() ||
        (!doc["pump"].is<bool>() && !doc["pump"].is<int>())) {
        Serial.println("Control JSON must contain string mode and boolean/integer pump");
        return false;
    }

    const char *modeStr = doc["mode"];

    Mode mode;
    if      (strcmp(modeStr, "MANUAL") == 0) mode = MANUAL;
    else if (strcmp(modeStr, "AUTO")   == 0) mode = AUTO;
    else {
        Serial.printf("Invalid control mode: %s\n", modeStr);
        return false;
    }

    act.mode    = mode;
    act.is_pump = doc["pump"].as<bool>();
    return true;
}

void closeTcpConnection(const char *reason)
{
    if (sock != -1) {
        Serial.printf("Closing TCP connection: %s\n", reason);
        tcp_close(sock);
        sock = -1;
    }
    controlJsonLength = 0;
    controlJsonBuffer[0] = '\0';
}

void receiveControlJson()
{
    if (sock == -1 || !wifi_prov_connected()) {
        return;
    }

    if (!tcp_recv(sock, recv_buffer)) {
        closeTcpConnection("receive failed");
        return;
    }

    for (size_t i = 0; recv_buffer[i] != '\0'; ++i) {
        const char ch = recv_buffer[i];
        if (ch == '\n') {
            if (controlJsonLength > 0 &&
                controlJsonBuffer[controlJsonLength - 1] == '\r') {
                --controlJsonLength;
            }
            controlJsonBuffer[controlJsonLength] = '\0';
            if (controlJsonLength > 0) {
                Serial.printf("Received JSON (%u bytes): %s\n",
                              (unsigned)controlJsonLength, controlJsonBuffer);
                lastServerReply = millis();
                parse_json(controlJsonBuffer, ACT);
            }
            controlJsonLength = 0;
            continue;
        }

        if (controlJsonLength >= sizeof(controlJsonBuffer) - 1) {
            Serial.println("Control JSON exceeds receive buffer");
            closeTcpConnection("oversized control response");
            return;
        }
        controlJsonBuffer[controlJsonLength++] = ch;
    }
}

void maintainConnection()
{
    // Việc nối lại WiFi do wifi_prov_loop() lo, ở đây chỉ cần đóng TCP và chờ
    if (!wifi_prov_connected()) {
        closeTcpConnection("Wi-Fi disconnected");
        ACT.mode = AUTO;
        return;
    }

    // Server tắt hẳn thì recv() báo lỗi ngay, nhưng nếu máy server mất điện/mất mạng
    // thì TCP không hề biết -> phải tự canh: lâu quá không thấy server trả lời thì đóng
    if (sock != -1 && millis() - lastServerReply >= serverReplyTimeout) {
        closeTcpConnection("server not responding");
        ACT.mode = AUTO;
    }

    if (sock != -1 || millis() - lastReconnectAttempt < reconnectInterval) {
        return;
    }

    lastReconnectAttempt = millis();
    Serial.println("TCP disconnected; searching for server...");

    if (find_server(serverIP, serverDiscoveryTimeout) == -1) {
        Serial.println("Server discovery failed; will retry");
        return;
    }

    sock = tcp_client_setup(serverIP);
    if (sock == -1) {
        Serial.println("TCP reconnect failed; will retry");
        return;
    }
    lastServerReply = millis();
}

void setup()
{
    Serial.begin(115200);   // khớp monitor_speed trong platformio.ini

    pinMode(PUMP_PIN, OUTPUT);
    digitalWrite(PUMP_PIN, LOW);
    SoilSens.begin();
    DHT22.begin();

    // Không chờ WiFi/server ở đây nữa: chưa có mạng thì bơm vẫn chạy AUTO,
    // còn WiFi và server sẽ được nối dần trong loop()
    wifi_prov_begin(DEVICE_NAME);
    lastReconnectAttempt = millis() - reconnectInterval;
    WiFi.setSleep(true);
}

void loop()
{
    wifi_prov_loop();
    maintainConnection();
    receiveControlJson();

    if (millis() - lastSendTime < sendInterval) {
        return;
    }
    lastSendTime = millis();

    dht_status_t status = DHT22.read();
    if (status == DHT_OK) {
        DATA.temperature = DHT22.getTemperature();
        DATA.humidity = DHT22.getHumidity();
    } else if (status != DHT_ERR_TOO_FAST) {
        Serial.printf("DHT22 read failed: %s\n", DHT22Sensor::getStatusString(status));
    }
    DATA.soil_moisture = SoilSens.readPercentage();

    if (ACT.mode == AUTO) {
        if (!pumpOn && DATA.soil_moisture < SOIL_DRY_THRESHOLD) {
            pumpOn = true;
        } else if (pumpOn && DATA.soil_moisture >= SOIL_OK_THRESHOLD) {
            pumpOn = false;
        }
    } else {
        pumpOn = ACT.is_pump;
    }
    digitalWrite(PUMP_PIN, pumpOn ? HIGH : LOW);

    if (sock == -1 || !wifi_prov_connected()) {
        return;
    }

    size_t len = build_json(send_buffer, sizeof(send_buffer), DATA);
    if (len == 0) {
        Serial.println("JSON serialize failed!");
        return;
    }

    Serial.printf("Sending JSON (%u bytes): %s\n", (unsigned)len, send_buffer);
    if (!tcp_send(sock, send_buffer)) {
        closeTcpConnection("send failed");
    }
}
