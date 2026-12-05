#include <Arduino.h>
#include <WiFi.h>
#include <ArduinoJson.h>
#include <cstring>
#include <sys/select.h>
#include <sys/time.h>

#include "esp_idf_version.h"
#include "esp_pm.h"
#include "esp_wifi.h"

#include "client_protocol.h"
#include "dht22_sensor.h"
#include "lm393_soil_sensor.h"
#include "wifi_provisioning.h"

#define DEVICE_NAME "E25"

#define SOIL_ANALOG_PIN 32
#define DHT22_PIN 33
#define PUMP_PIN 4

// Đổi thành 1 để in bảng thống kê PM lock & % thời gian Light Sleep mỗi 30 giây
#define ENABLE_PM_DEBUG_DUMP 0

/*
    DONE:   -HOẠT ĐỘNG VỀ CƠ BẢN LÀ ĐÚNG FUNCTION
            -KẾT NỐI VÀO SERVER ĐÃ ỔN
            -CÁC PERIPHERALS HOẠT ĐỘNG ĐÚNG
            -WIFI PROVISIONING QUA SOFT AP, LƯU WIFI VÀO FLASH (wifi_provisioning.cpp)
            -TỰ KẾT NỐI LẠI KHI RỚT WIFI HOẶC SERVER SẬP (serverReplyTimeout)
            -AUTO LIGHT SLEEP (HYBRID ARDUINO + ESP-IDF, TICKLESS IDLE + WIFI_PS_MIN_MODEM)
*/

// LM393SoilSensor::readPercentage() returns a value from 0 to 100.
const float SOIL_DRY_THRESHOLD = 40.0f;
const float SOIL_OK_THRESHOLD = 70.0f;

// Chu kỳ 5s khớp với "interval": 5 từ server_tcp.c và > 2s (chu kỳ tối thiểu của DHT22)
// giúp chip có nhiều thời gian ở chế độ Auto Light Sleep.
const unsigned long sendInterval = 5000;
const unsigned long reconnectInterval = 5000;
const unsigned long serverDiscoveryTimeout = 2000;

// Server trả lời mỗi gói gửi lên; im lặng quá 3 chu kỳ gửi = server chết/treo/mất mạng -> nối lại
const unsigned long serverReplyTimeout = 15000;

// Lát ngủ tối đa để wifi_prov_loop() vẫn bắt được nút BOOT 3s và timer nối lại Wi-Fi
const unsigned long sleepSliceMs = 250;
const unsigned long buttonHoldPollMs = 50;
const unsigned long portalPollMs = 10;

#if ENABLE_PM_DEBUG_DUMP && CONFIG_PM_PROFILING
const unsigned long pmDumpInterval = 30000;
unsigned long lastPmDumpTime = 0;
#endif

char serverIP[INET_ADDRSTRLEN] = "";
char send_buffer[256];
char recv_buffer[TCP_RX_BUFFER_SIZE];
int sock = -1;
unsigned long lastSendTime = 0;
unsigned long lastReconnectAttempt = 0;
unsigned long lastServerReply = 0;
bool pumpOn = false;
bool wifiPsApplied = false;

#if CONFIG_PM_ENABLE
static esp_pm_lock_handle_t sensorCpuLock = nullptr;
static esp_pm_lock_handle_t pumpNoSleepLock = nullptr;
static esp_pm_lock_handle_t portalNoSleepLock = nullptr;
static bool pumpLockHeld = false;
static bool portalLockHeld = false;
#endif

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

void initAutoLightSleep()
{
#if CONFIG_PM_ENABLE
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
    esp_pm_config_t pm_config = {};
#else
    esp_pm_config_esp32_t pm_config = {};
#endif
    pm_config.max_freq_mhz = 160;
    pm_config.min_freq_mhz = 40;
    pm_config.light_sleep_enable = true;

    esp_err_t err = esp_pm_configure(&pm_config);
    if (err != ESP_OK) {
        Serial.printf("esp_pm_configure failed: %s\n", esp_err_to_name(err));
    } else {
        Serial.println("Auto Light Sleep enabled (max=160MHz, min=40MHz)");
    }

    if (esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "sensor_io", &sensorCpuLock) != ESP_OK) {
        Serial.println("Failed to create sensor_io PM lock");
    }
    if (esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "pump_active", &pumpNoSleepLock) != ESP_OK) {
        Serial.println("Failed to create pump_active PM lock");
    }
    if (esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "wifi_portal", &portalNoSleepLock) != ESP_OK) {
        Serial.println("Failed to create wifi_portal PM lock");
    }
#else
    Serial.println("WARNING: CONFIG_PM_ENABLE is disabled; Auto Light Sleep is inactive");
#endif
}

void enableWifiPowerSave()
{
    WiFi.setSleep(WIFI_PS_MIN_MODEM);
    esp_err_t err = esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    if (err != ESP_OK) {
        Serial.printf("esp_wifi_set_ps failed: %s\n", esp_err_to_name(err));
    } else {
        Serial.println("Wi-Fi Power Save enabled (WIFI_PS_MIN_MODEM)");
        wifiPsApplied = true;
    }
}

void syncPowerManagementWithWifi()
{
    bool portalActive = wifi_prov_portal_active();

#if CONFIG_PM_ENABLE
    if (portalNoSleepLock != nullptr) {
        if (portalActive && !portalLockHeld) {
            esp_pm_lock_acquire(portalNoSleepLock);
            portalLockHeld = true;
            Serial.println("[PM] Portal active -> hold no-light-sleep lock");
        } else if (!portalActive && portalLockHeld) {
            esp_pm_lock_release(portalNoSleepLock);
            portalLockHeld = false;
            Serial.println("[PM] Portal closed -> release no-light-sleep lock");
        }
    }
#endif

    // Chỉ bật WIFI_PS_MIN_MODEM khi đã kết nối STA và trang cấu hình SoftAP đã đóng hẳn
    if (!wifi_prov_connected() || portalActive) {
        wifiPsApplied = false;
        return;
    }

    if (!wifiPsApplied) {
        enableWifiPowerSave();
    }
}

void readSensorsWithPmLock()
{
#if CONFIG_PM_ENABLE
    if (sensorCpuLock != nullptr) {
        esp_pm_lock_acquire(sensorCpuLock);
    }
#endif

    dht_status_t status = DHT22.read();
    if (status == DHT_OK) {
        DATA.temperature = DHT22.getTemperature();
        DATA.humidity = DHT22.getHumidity();
    } else if (status != DHT_ERR_TOO_FAST) {
        Serial.printf("DHT22 read failed: %s\n", DHT22Sensor::getStatusString(status));
    }

    DATA.soil_moisture = SoilSens.readPercentage();

#if CONFIG_PM_ENABLE
    if (sensorCpuLock != nullptr) {
        esp_pm_lock_release(sensorCpuLock);
    }
#endif
}

void applyPumpControl()
{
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

#if CONFIG_PM_ENABLE
    if (pumpNoSleepLock != nullptr) {
        if (pumpOn && !pumpLockHeld) {
            esp_pm_lock_acquire(pumpNoSleepLock);
            pumpLockHeld = true;
        } else if (!pumpOn && pumpLockHeld) {
            esp_pm_lock_release(pumpNoSleepLock);
            pumpLockHeld = false;
        }
    }
#endif
}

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
    if (strcmp(modeStr, "MANUAL") == 0) {
        mode = MANUAL;
    } else if (strcmp(modeStr, "AUTO") == 0) {
        mode = AUTO;
    } else {
        Serial.printf("Invalid control mode: %s\n", modeStr);
        return false;
    }

    act.mode = mode;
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
}

void handleIncomingTcp()
{
    if (sock == -1) {
        return;
    }

    recv_buffer[0] = '\0';
    if (!tcp_recv(sock, recv_buffer)) {
        closeTcpConnection("receive failed");
        return;
    }

    if (recv_buffer[0] == '\0') {
        return;
    }

    lastServerReply = millis();

    // Server kết thúc mỗi gói JSON bằng '\n'; tách từng dòng phòng trường hợp nhiều lệnh đến cùng lúc
    char *line = recv_buffer;
    while (line != nullptr && *line != '\0') {
        char *newline = strchr(line, '\n');
        if (newline != nullptr) {
            *newline = '\0';
        }

        while (*line == ' ' || *line == '\r' || *line == '\t') {
            line++;
        }

        if (*line != '\0' && parse_json(line, ACT)) {
            applyPumpControl();
        }

        line = (newline != nullptr) ? (newline + 1) : nullptr;
    }
}

void maintainConnection()
{
    // Việc nối lại Wi-Fi và mở SoftAP do wifi_prov_loop() đảm nhận
    if (!wifi_prov_connected()) {
        closeTcpConnection("Wi-Fi disconnected");
        return;
    }

    // Trong 5s chờ đóng Captive Portal sau khi vừa cấu hình Wi-Fi xong, chưa chạy find_server()
    // để tránh block 2s làm điện thoại không tải được trang xác nhận "Da ket noi".
    if (wifi_prov_portal_active()) {
        return;
    }

    // Server mất điện/mất mạng đột ngột thì TCP không tự báo -> tự canh theo serverReplyTimeout
    if (sock != -1 && millis() - lastServerReply >= serverReplyTimeout) {
        closeTcpConnection("server not responding");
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

void waitUntilNextCycle()
{
    unsigned long elapsed = millis() - lastSendTime;
    if (elapsed >= sendInterval) {
        return;
    }

    unsigned long remainingMs = sendInterval - elapsed;

    // Đang mở Captive Portal (SoftAP): quay lại wifi_prov_loop() mỗi 10ms để DNS/WebServer mượt
    if (wifi_prov_portal_active()) {
        unsigned long waitMs = (remainingMs < portalPollMs) ? remainingMs : portalPollMs;
        if (waitMs > 0) {
            vTaskDelay(pdMS_TO_TICKS(waitMs));
        }
        return;
    }

    // Chia lát ngủ (250ms bình thường, 50ms khi đang giữ nút BOOT) để wifi_prov_loop()
    // bắt chuẩn thao tác giữ nút BOOT 3s và timer nối lại Wi-Fi mà vẫn giữ ~95-97% Light Sleep.
    unsigned long maxSlice = (digitalRead(PROV_RESET_PIN) == LOW) ? buttonHoldPollMs : sleepSliceMs;
    unsigned long waitMs = (remainingMs < maxSlice) ? remainingMs : maxSlice;

    Serial.flush();

    if (sock != -1 && wifi_prov_connected()) {
        fd_set readfds;
        FD_ZERO(&readfds);
        FD_SET(sock, &readfds);

        struct timeval tv;
        tv.tv_sec = (time_t)(waitMs / 1000UL);
        tv.tv_usec = (suseconds_t)((waitMs % 1000UL) * 1000UL);

        // Block trên TCP socket: FreeRTOS tự động đưa chip vào Auto Light Sleep khi rảnh
        // và đánh thức ngay lập tức nếu server push lệnh điều khiển.
        int ret = select(sock + 1, &readfds, nullptr, nullptr, &tv);
        if (ret > 0 && FD_ISSET(sock, &readfds)) {
            handleIncomingTcp();
        } else if (ret < 0 && errno != EINTR) {
            Serial.printf("TCP select failed: errno %d\n", errno);
            closeTcpConnection("select failed");
        }
        return;
    }

    if (waitMs > 0) {
        vTaskDelay(pdMS_TO_TICKS(waitMs));
    }
}

void setup()
{
    Serial.begin(115200);
    vTaskDelay(pdMS_TO_TICKS(200));

    initAutoLightSleep();

    pinMode(PUMP_PIN, OUTPUT);
    digitalWrite(PUMP_PIN, LOW);
    SoilSens.begin();
    DHT22.begin();

    // Không chờ Wi-Fi/server ở đây: chưa có mạng thì bơm vẫn chạy AUTO,
    // còn Wi-Fi (kể cả SoftAP provisioning) và server được nối dần trong loop().
    wifi_prov_begin(DEVICE_NAME);
    lastReconnectAttempt = millis() - reconnectInterval;
    lastSendTime = millis() - sendInterval;
}

void loop()
{
    wifi_prov_loop();
    syncPowerManagementWithWifi();
    maintainConnection();

    if (millis() - lastSendTime < sendInterval) {
        waitUntilNextCycle();
        return;
    }
    lastSendTime = millis();

    readSensorsWithPmLock();
    applyPumpControl();

#if ENABLE_PM_DEBUG_DUMP && CONFIG_PM_PROFILING
    if (millis() - lastPmDumpTime >= pmDumpInterval) {
        lastPmDumpTime = millis();
        esp_pm_dump_locks(stdout);
    }
#endif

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
        return;
    }

    // Phản hồi từ server sẽ được nhận ngay lập tức khi vòng kế tiếp block trong select()
}
