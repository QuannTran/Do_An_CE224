/**
 * ============================================================================
 * @file    ESP_SIDE.ino
 * @brief   Chương trình chính (Entry Point) của nút cảm biến & chấp hành ESP32
 *          (mã thiết bị `"E25"`) trong hệ thống nông nghiệp thông minh CE224.
 *
 * @details
 *  - Vai trò trong hệ thống CE224:
 *      Đóng vai trò bộ điều khiển trung tâm tại nút biên (Edge Node ESP32):
 *       1. Khởi tạo ngoại vi: cảm biến nhiệt độ/độ ẩm không khí DHT22 (GPIO 33),
 *          cảm biến độ ẩm đất LM393 (GPIO 32), và ngõ ra điều khiển bơm nước (GPIO 4).
 *       2. Kết nối mạng Wi-Fi, tự động dò tìm IP Server (OrangePi) qua UDP
 *          Broadcast, rồi thiết lập kênh TCP Non-blocking.
 *       3. Định kỳ mỗi 2 giây: đọc toàn bộ cảm biến -> chạy logic điều khiển bơm
 *          theo chế độ `AUTO` (có độ trễ ngưỡng Hysteresis 40% - 70% tránh bật/tắt
 *          liên tục) hoặc `MANUAL` -> đóng gói JSON gửi telemetry lên Server ->
 *          nhận và giải mã lệnh JSON điều khiển mới từ Server.
 *  - Đầu vào (Input):
 *      + Tín hiệu số 1 dây từ DHT22 (nhiệt độ °C, độ ẩm không khí %RH).
 *      + Tín hiệu tương tự ADC từ LM393 (độ ẩm đất 0% - 100%).
 *      + Chuỗi JSON điều khiển từ Server qua TCP, định dạng:
 *        `{"mode":"AUTO"|"MANUAL", "pump":true|false|0|1}`.
 *  - Đầu ra (Output):
 *      + Tín hiệu số HIGH/LOW trên `PUMP_PIN` (GPIO 4) để bật/tắt rơ-le máy bơm.
 *      + Chuỗi JSON dữ liệu cảm biến gửi lên Server qua TCP, định dạng:
 *        `{"device":"E25","temperature":...,"humidity":...,"soil_moisture":...,"timestamp":...}`.
 *  - Liên kết với các file khác:
 *      + `secrets.h`: lấy thông tin đăng nhập Wi-Fi (`WIFI_SSID`, `WIFI_PASS`).
 *      + `client_protocol.h` / `.cpp`: dò IP Server (UDP) và truyền nhận TCP Non-blocking.
 *      + `dht22_sensor.h` / `.cpp`: thư viện đọc cảm biến nhiệt độ & độ ẩm DHT22.
 *      + `lm393_soil_sensor.h` / `.cpp`: thư viện đọc & lọc nhiễu cảm biến độ ẩm đất LM393.
 * ============================================================================
 */

/* ============================================================================
 * NHÓM KHAI BÁO THƯ VIỆN HỆ THỐNG VÀ MODULE DỰ ÁN
 * ============================================================================
 */

// Thư viện Wi-Fi tích hợp sẵn của ESP32 Arduino Core: cung cấp đối tượng `WiFi`, `WL_CONNECTED`.
#include <WiFi.h>
// Thư viện ArduinoJson (v7): cung cấp `JsonDocument`, `serializeJson()`, `deserializeJson()`.
#include <ArduinoJson.h>
// Thư viện chuẩn C++ xử lý chuỗi kiểu C: cung cấp `strcmp()`.
#include <cstring>

// Các module nội bộ của đồ án CE224 nằm trong cùng thư mục dự án:
#include "client_protocol.h"   // Giao thức mạng UDP Broadcast + TCP Client Non-blocking
#include "dht22_sensor.h"      // Driver đọc cảm biến nhiệt độ & độ ẩm không khí DHT22
#include "lm393_soil_sensor.h" // Driver đọc cảm biến độ ẩm đất LM393 qua ADC
#include "secrets.h"           // Khai báo tên Wi-Fi (`WIFI_SSID`) và mật khẩu (`WIFI_PASS`)

/* ============================================================================
 * NHÓM HẰNG SỐ ĐỊNH DANH THIẾT BỊ VÀ SƠ ĐỒ CHÂN PHẦN CỨNG (PINOUT)
 * ============================================================================
 */

// Mã định danh duy nhất của nút ESP32 này gửi kèm trong mọi gói tin JSON lên Server
// để Server phân biệt dữ liệu đến từ khu vực/thiết bị nào.
#define DEVICE_NAME "E25"

// Chân ADC nối ngõ ra Analog (AO) của cảm biến độ ẩm đất LM393:
// GPIO 32 thuộc bộ ADC1 (ADC1_CH4) của ESP32 — RẤT QUAN TRỌNG vì bộ ADC2 bị
// chia sẻ với phần cứng Wi-Fi và sẽ không đọc được khi Wi-Fi đang bật!
#define SOIL_ANALOG_PIN 32

// Chân GPIO Digital nối với dây Data (Out) của cảm biến nhiệt độ & độ ẩm DHT22.
#define DHT22_PIN 33

// Chân GPIO Digital điều khiển mạch công suất (Relay / MOSFET) bật tắt máy bơm nước.
#define PUMP_PIN 4

/*
    DONE:   -HOẠT ĐỘNG VỀ CƠ BẢN LÀ ĐÚNG FUNCTION
    
            -KẾT NỐI VÀO SERVER ĐÃ ỔN

            -CÁC PERIPHERALS HOẠT ĐỘNG ĐÚNG
*/

/*
    TODO:   -THÊM CHỨC NĂNG WIFI PROVISIONING THÔNG QUA SOFT AP

            -THÊM TÍNH NĂNG AUTO LIGHT SLEEP, 
            CẦN CHUYỂN TỪ FRAMEWORK ARDUINO SANG PLATFORM IO 
            (GPT NÓI MUỐN NGỦ PHẢI CÓ PLATFORM IO ĐỂ MỞ MENU CONFIG)
*/

/* ============================================================================
 * NHÓM HẰNG SỐ ĐIỀU KHIỂN TƯỚI TỰ ĐỘNG (HYSTERESIS) VÀ CHU KỲ LẤY MẪU
 * ----------------------------------------------------------------------------
 * Dùng 2 ngưỡng tách biệt (40% và 70% - gọi là dải trễ Hysteresis) thay vì 1
 * ngưỡng duy nhất để tránh hiện tượng bơm nước/rơ-le đóng ngắt liên tục (chattering)
 * khi độ ẩm đất dao động quanh điểm ngưỡng.
 * ============================================================================
 */

// LM393SoilSensor::readPercentage() returns a value from 0 to 100.
// Ngưỡng đất khô: khi ở chế độ AUTO và bơm đang TẮT, nếu độ ẩm đất < 40.0% -> BẬT bơm.
const float SOIL_DRY_THRESHOLD = 40.0f;
// Ngưỡng đất đủ ẩm: khi ở chế độ AUTO và bơm đang BẬT, nếu độ ẩm đất >= 70.0% -> TẮT bơm.
const float SOIL_OK_THRESHOLD = 70.0f;

<<<<<<< HEAD
const unsigned long sendInterval = 1000;
const unsigned long reconnectInterval = 5000;
const unsigned long serverDiscoveryTimeout = 2000;
=======
// Chu kỳ thực hiện 1 vòng đọc cảm biến, điều khiển bơm và gửi/nhận TCP (2000ms = 2 giây).
// Mốc 2000ms cũng vừa khít với giới hạn lấy mẫu tối đa 0.5 Hz (2 giây/lần) của DHT22.
const unsigned long sendInterval = 2000;
>>>>>>> fe84a8abb658bb221f2526f0af4e4d6878dc64de

/* ============================================================================
 * NHÓM BIẾN TOÀN CỤC (TRẠNG THÁI MẠNG, BỘ ĐỆM, BỘ ĐỊNH THỜI VÀ NGOẠI VI)
 * ============================================================================
 */

// Mảng lưu chuỗi địa chỉ IPv4 của Server tìm được qua UDP Broadcast (khởi tạo chuỗi rỗng).
char serverIP[INET_ADDRSTRLEN] = "";
// Bộ đệm tĩnh 256 byte chứa chuỗi JSON dữ liệu cảm biến sau khi serialize để gửi qua TCP.
char send_buffer[256];
// Bộ đệm tĩnh 256 byte chứa chuỗi JSON lệnh điều khiển nhận về từ Server qua TCP.
char recv_buffer[TCP_RX_BUFFER_SIZE];
// File descriptor của kết nối TCP tới Server; `-1` biểu thị chưa có kết nối hợp lệ.
int sock = -1;
// Mốc thời gian (`millis()`) của chu kỳ xử lý gần nhất, dùng cho bộ lập lịch không dùng `delay()`.
unsigned long lastSendTime = 0;
<<<<<<< HEAD
unsigned long lastReconnectAttempt = 0;
=======
// Trạng thái vật lý hiện tại của máy bơm nước (`true` = đang chạy, `false` = đang dừng).
>>>>>>> fe84a8abb658bb221f2526f0af4e4d6878dc64de
bool pumpOn = false;

// Khởi tạo đối tượng cảm biến độ ẩm đất LM393 gắn chân GPIO 32 (dùng ngưỡng hiệu chuẩn mặc định 3200/1200, 15 mẫu).
LM393SoilSensor SoilSens(SOIL_ANALOG_PIN);
// Khởi tạo đối tượng cảm biến nhiệt độ & độ ẩm không khí DHT22 gắn chân GPIO 33.
DHT22Sensor DHT22(DHT22_PIN);

/* ============================================================================
 * NHÓM KIỂU DỮ LIỆU NGƯỜI DÙNG (ENUM & STRUCT CHO CẢM BIẾN VÀ CHẤP HÀNH)
 * ============================================================================
 */

/**
 * @brief Chế độ vận hành của hệ thống điều khiển máy bơm nước.
 */
enum Mode {
    MANUAL = 0, // Chế độ thủ công: bơm bật/tắt hoàn toàn theo lệnh `ACT.is_pump` từ Server
    AUTO = 1    // Chế độ tự động: ESP32 tự bật/tắt bơm theo ngưỡng độ ẩm đất 40% - 70%
};

/**
 * @brief Cấu trúc gom toàn bộ dữ liệu đo được từ các cảm biến tại 1 thời điểm.
 */
typedef struct {
    float temperature;      // Nhiệt độ không khí từ DHT22 (°C)
    float humidity;         // Độ ẩm không khí tương đối từ DHT22 (%RH)
    float soil_moisture;    // Độ ẩm đất quy đổi phần trăm từ LM393 (0.0% - 100.0%)
} SensorData_t;

/**
 * @brief Cấu trúc lưu trạng thái cấu hình điều khiển cơ cấu chấp hành (máy bơm) nhận từ Server.
 */
typedef struct {
    Mode mode;      // Chế độ điều khiển hiện hành (`AUTO` hoặc `MANUAL`)
    bool is_pump;   // Trạng thái bơm mong muốn khi chạy chế độ `MANUAL` (`true` = BẬT, `false` = TẮT)
} ActuatorData_t;

// Biến toàn cục lưu số đo cảm biến mới nhất (khởi tạo ban đầu toàn 0.0).
SensorData_t DATA = {0.0f, 0.0f, 0.0f};
// Biến toàn cục lưu lệnh điều khiển hiện hành: mặc định khi mới cấp nguồn là chế độ `AUTO`, bơm TẮT.
ActuatorData_t ACT = {AUTO, false};

/* ============================================================================
 * NHÓM HÀM XỬ LÝ BẢN TIN JSON (ĐÓNG GÓI TELEMETRY & GIẢI MÃ LỆNH ĐIỀU KHIỂN)
 * ============================================================================
 */

/**
 * @brief Đóng gói dữ liệu cảm biến `SensorData_t` thành chuỗi JSON để gửi lên Server.
 *
 * @details
 *  Sử dụng `JsonDocument` của thư viện ArduinoJson v7 để tạo đối tượng JSON gồm
 *  5 trường: `device`, `temperature`, `humidity`, `soil_moisture` và `timestamp`,
 *  sau đó tuần tự hóa (serialize) ra mảng ký tự `buf`.
 *
 * @param buf      Con trỏ tới bộ đệm chuỗi đầu ra (VD: `send_buffer`).
 * @param buf_size Dung lượng tối đa của bộ đệm `buf` (tính bằng byte) để chống tràn bộ đệm.
 * @param sens     Tham chiếu hằng (`const &`) tới struct dữ liệu cảm biến cần đóng gói
 *                 (truyền tham chiếu giúp không phải sao chép struct, `const` đảm bảo không sửa dữ liệu).
 * @return size_t  Số byte thực tế đã ghi vào `buf` (không tính `'\0'`), hoặc `0` nếu serialize lỗi.
 */
size_t build_json(char *buf, size_t buf_size, const SensorData_t &sens)
{
    // Khai báo tài liệu JSON cục bộ để chứa cặp khóa-giá trị (key-value).
    JsonDocument doc;

    // Gán từng trường dữ liệu vào đối tượng JSON:
    doc["device"] = DEVICE_NAME;             // Tên thiết bị định danh ("E25")
    doc["temperature"] = sens.temperature;   // Nhiệt độ môi trường (°C)
    doc["humidity"] = sens.humidity;         // Độ ẩm không khí (%RH)
    doc["soil_moisture"] = sens.soil_moisture; // Độ ẩm đất (%)
    doc["timestamp"] = millis();             // Mốc thời gian hệ thống tính từ lúc ESP32 khởi động (ms)

    // Chuyển đổi đối tượng `doc` thành chuỗi JSON gọn nhẹ ghi vào `buf` (giới hạn tối đa `buf_size` byte)
    // và trả về độ dài chuỗi tạo thành.
    return serializeJson(doc, buf, buf_size);
}


/**
 * @brief Giải mã và kiểm tra tính hợp lệ của chuỗi JSON lệnh điều khiển nhận từ Server.
 *
 * @details
 *  Hàm kiểm tra chặt chẽ cấu trúc bản tin (schema validation) trước khi cập nhật
 *  vào `act`, đảm bảo một gói tin hỏng/lạ không bao giờ làm sai lệch chế độ vận hành:
 *   - Phải là JSON hợp lệ.
 *   - Phải có trường `"mode"` kiểu chuỗi (`"MANUAL"` hoặc `"AUTO"`).
 *   - Phải có trường `"pump"` kiểu boolean (`true`/`false`) hoặc số nguyên (`1`/`0`).
 *
 * @param signal Chuỗi JSON thô nhận được từ Server (thường là `recv_buffer`).
 * @param act    Tham chiếu tới struct `ActuatorData_t` (`ACT`) sẽ được cập nhật nếu parse thành công.
 * @return bool  `true` nếu JSON hợp lệ và đã cập nhật `act`; `false` nếu lỗi định dạng/giá trị.
 */
bool parse_json(const char *signal, ActuatorData_t &act)
{
    // Tạo đối tượng JSON cục bộ để chứa cây dữ liệu sau khi phân tích cú pháp.
    JsonDocument doc;
    // Phân tích chuỗi JSON `signal` thành cấu trúc `doc` và hứng mã lỗi (nếu có).
    DeserializationError error = deserializeJson(doc, signal);
    // Trong ArduinoJson, `if (error)` đúng khi có lỗi cú pháp (JSON cụt, thiếu ngoặc, ký tự rác...).
    if (error) {
        Serial.printf("Control JSON parse failed: %s\n", error.c_str());
        return false;
    }

    // Kiểm tra kiểu dữ liệu (Validate types) của các trường bắt buộc trước khi đọc:
    //  - `doc["mode"]` bắt buộc phải tồn tại và là chuỗi ký tự (`const char *`).
    //  - `doc["pump"]` bắt buộc phải là kiểu logic (`bool`) HOẶC số nguyên (`int`, VD: 0/1).
    if (!doc["mode"].is<const char *>() ||
        (!doc["pump"].is<bool>() && !doc["pump"].is<int>())) {
        Serial.println("Control JSON must contain string mode and boolean/integer pump");
        return false;
    }

    // Lấy con trỏ chuỗi giá trị của khóa `"mode"` từ tài liệu JSON.
    const char *modeStr = doc["mode"];

    // Ánh xạ chuỗi `"MANUAL"` / `"AUTO"` sang giá trị enum `Mode` tương ứng.
    Mode mode;
    if      (strcmp(modeStr, "MANUAL") == 0) mode = MANUAL;
    else if (strcmp(modeStr, "AUTO")   == 0) mode = AUTO;
    else {
        // Nếu Server gửi giá trị chế độ lạ (khác "MANUAL" và "AUTO") -> từ chối cập nhật.
        Serial.printf("Invalid control mode: %s\n", modeStr);
        return false;
    }

    // Toàn bộ kiểm tra đã đạt -> cập nhật nguyên tử cả chế độ và lệnh bơm vào struct `act`.
    act.mode    = mode;
    // `.as<bool>()` tự động chuyển đổi sạch sẽ cả kiểu `bool` lẫn `int` (0 -> false, khác 0 -> true).
    act.is_pump = doc["pump"].as<bool>();
    return true;
}

<<<<<<< HEAD
void closeTcpConnection(const char *reason)
{
    if (sock != -1) {
        Serial.printf("Closing TCP connection: %s\n", reason);
        tcp_close(sock);
        sock = -1;
    }
}

void maintainConnection()
{
    if (WiFi.status() != WL_CONNECTED) {
        closeTcpConnection("Wi-Fi disconnected");

        if (millis() - lastReconnectAttempt >= reconnectInterval) {
            lastReconnectAttempt = millis();
            Serial.println("Wi-Fi disconnected; attempting reconnect...");
            if (!WiFi.reconnect()) {
                Serial.println("Wi-Fi reconnect request failed");
            }
        }
        return;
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
    }
}

=======
/* ============================================================================
 *                     VÒNG ĐỜI CHƯƠNG TRÌNH ARDUINO (SETUP & LOOP)
 * ============================================================================
 */

/**
 * @brief Hàm khởi tạo chạy DUY NHẤT 1 LẦN khi ESP32 vừa cấp nguồn hoặc nhấn Reset.
 *
 * @details
 *  Trình tự khởi động tuần tự 5 bước:
 *   1. Mở cổng UART Serial tốc độ 9600 baud để xuất thông tin giám sát.
 *   2. Cấu hình chân bơm `PUMP_PIN` ở mức LOW (tắt bơm an toàn lúc khởi động) và
 *      khởi tạo 2 cảm biến LM393, DHT22.
 *   3. Kết nối vào mạng Wi-Fi cấu hình trong `secrets.h` (chờ đến khi có IP).
 *   4. Lặp dò tìm IP của Server qua UDP Broadcast (`find_server`) cho đến khi thấy.
 *   5. Mở kết nối TCP Non-blocking tới Server (`tcp_client_setup`).
 */
>>>>>>> fe84a8abb658bb221f2526f0af4e4d6878dc64de
void setup()
{
    // Khởi tạo giao tiếp Serial (USB-UART CH340) tốc độ 9600 bps để in log gỡ lỗi lên Serial Monitor.
    Serial.begin(9600);

    // Cấu hình chân điều khiển máy bơm là ngõ ra số (OUTPUT) và kéo ngay xuống mức LOW (TẮT)
    // để đảm bảo an toàn, không để bơm tự chạy ngoài ý muốn lúc vi điều khiển vừa bật nguồn.
    pinMode(PUMP_PIN, OUTPUT);
    digitalWrite(PUMP_PIN, LOW);

    // Khởi tạo chế độ chân phần cứng cho cảm biến độ ẩm đất (GPIO 32) và cảm biến DHT22 (GPIO 33).
    SoilSens.begin();
    DHT22.begin();

    // Bắt đầu kết nối vào mạng Wi-Fi sử dụng tên mạng và mật khẩu khai báo trong `secrets.h`.
    WiFi.begin(WIFI_SSID, WIFI_PASS);
<<<<<<< HEAD
    WiFi.setAutoReconnect(true);
=======
    // Chờ đợi cho tới khi trạng thái Wi-Fi chuyển sang `WL_CONNECTED` (đã kết nối và nhận IP thành công).
>>>>>>> fe84a8abb658bb221f2526f0af4e4d6878dc64de
    while (WiFi.status() != WL_CONNECTED) {
        delay(500);        // Kiểm tra lại sau mỗi 0.5 giây
        Serial.print("."); // In dấu chấm biểu thị đang chờ kết nối
    }
    Serial.println("\nWiFi connected!");

<<<<<<< HEAD
    while (find_server(serverIP, 15000) == -1) {
=======
    // Gọi cơ chế tự động dò tìm Server qua UDP Broadcast (mỗi lần thử kéo dài tối đa 15 giây).
    // Nếu chưa tìm thấy (`== -1`), đợi 1 giây rồi tiếp tục quét lại cho đến khi bắt được IP Server.
    while (find_server(serverIP) == -1) {
>>>>>>> fe84a8abb658bb221f2526f0af4e4d6878dc64de
        Serial.println("Retrying server discovery...");
        delay(1000);
    }

    // Sau khi đã có `serverIP`, thiết lập kết nối TCP Non-blocking tới cổng `TCP_PORT` (5007) của Server.
    sock = tcp_client_setup(serverIP);
    if (sock == -1) {
        // Lưu ý: Dù kết nối TCP thất bại, chương trình vẫn đi tiếp vào `loop()` để bơm tự động
        // tại chỗ (AUTO mode) vẫn tiếp tục bảo vệ cây trồng được.
        Serial.println("TCP connection failed!");
    }
}

/**
 * @brief Vòng lặp chính chạy liên tục trên ESP32 sau khi `setup()` hoàn tất.
 *
 * @details
 *  Vòng lặp dùng bộ định thời không chặn (Non-blocking timer với `millis()`) để
 *  thực hiện một chu kỳ trọn vẹn cứ mỗi `sendInterval` (2000ms):
 *   - Bước 1: Đọc DHT22 (nhiệt độ & độ ẩm không khí) và LM393 (độ ẩm đất %).
 *   - Bước 2: Tính toán trạng thái bơm (`AUTO` với Hysteresis 40% - 70%, hoặc `MANUAL`)
 *             và xuất tín hiệu trực tiếp ra chân `PUMP_PIN`.
 *   - Bước 3: Nếu socket TCP đang hợp lệ (`sock != -1`), đóng gói dữ liệu cảm biến
 *             thành JSON và gửi lên Server qua `tcp_send()`.
 *   - Bước 4: Thăm dò xem Server có gửi lệnh điều khiển JSON mới về không qua
 *             `tcp_recv()`, nếu có thì giải mã bằng `parse_json()` để áp dụng từ chu kỳ kế tiếp.
 */
void loop()
{
<<<<<<< HEAD
    maintainConnection();

=======
    // Kiểm tra bộ định thời chu kỳ 2 giây không chặn (Non-blocking):
    // Phép trừ hai số `unsigned long` (`millis() - lastSendTime`) an toàn ngay cả khi
    // bộ đếm `millis()` bị tràn vòng về 0 sau ~49.7 ngày chạy liên tục.
>>>>>>> fe84a8abb658bb221f2526f0af4e4d6878dc64de
    if (millis() - lastSendTime < sendInterval) {
        // Chưa đủ 2 giây kể từ lần thực thi trước -> thoát ngay để trả CPU cho nền ESP32 (Wi-Fi/RTOS).
        return;
    }
    // Đã đủ chu kỳ -> cập nhật mốc thời gian mới cho lần kế tiếp.
    lastSendTime = millis();

    // ------------------------------------------------------------------------
    // BƯỚC 1: THU THẬP DỮ LIỆU TỪ HAI CẢM BIẾN (DHT22 & LM393)
    // ------------------------------------------------------------------------
    // Gọi đọc cảm biến nhiệt độ & độ ẩm không khí DHT22 (tôn trọng chu kỳ tối thiểu 2 giây).
    dht_status_t status = DHT22.read();
    if (status == DHT_OK) {
        // Chỉ cập nhật vào struct `DATA` khi đọc thành công (Checksum khớp),
        // tránh ghi đè dữ liệu rác hoặc `NAN` khi có nhiễu thoáng qua.
        DATA.temperature = DHT22.getTemperature();
        DATA.humidity = DHT22.getHumidity();
    } else if (status != DHT_ERR_TOO_FAST) {
        // Nếu gặp lỗi thật (Timeout hoặc Checksum) thì in chuỗi mô tả lỗi ra Serial để theo dõi;
        // riêng cảnh báo `DHT_ERR_TOO_FAST` thì bỏ qua không cần spam log.
        Serial.printf("DHT22 read failed: %s\n", DHT22Sensor::getStatusString(status));
    }
    // Đọc độ ẩm đất trung bình (15 mẫu) và quy đổi sang phần trăm (0.0% - 100.0%).
    DATA.soil_moisture = SoilSens.readPercentage();

    // ------------------------------------------------------------------------
    // BƯỚC 2: LOGIC ĐIỀU KHIỂN MÁY BƠM NƯỚC (AUTO HYSTERESIS HOẶC MANUAL)
    // ------------------------------------------------------------------------
    if (ACT.mode == AUTO) {
        // Chế độ TỰ ĐỘNG sử dụng dải trễ Hysteresis [40%, 70%]:
        //  - Nếu bơm đang TẮT (`!pumpOn`) VÀ đất khô dưới 40% -> BẬT bơm tưới.
        //  - Nếu bơm đang BẬT (`pumpOn`) VÀ đất đã đủ ẩm >= 70% -> TẮT bơm.
        //  - Khi độ ẩm nằm trong vùng trung gian [40%, 70%), bơm giữ nguyên trạng thái trước đó!
        if (!pumpOn && DATA.soil_moisture < SOIL_DRY_THRESHOLD) {
            pumpOn = true;
        } else if (pumpOn && DATA.soil_moisture >= SOIL_OK_THRESHOLD) {
            pumpOn = false;
        }
    } else {
        // Chế độ THỦ CÔNG (`MANUAL`): tuân theo trực tiếp cờ bật/tắt `ACT.is_pump` do Server gửi xuống.
        pumpOn = ACT.is_pump;
    }
    // Xuất mức điện áp điều khiển ra chân vật lý `PUMP_PIN` (GPIO 4):
    // `pumpOn == true` -> xuất HIGH (3.3V kích bơm); `pumpOn == false` -> xuất LOW (0V tắt bơm).
    digitalWrite(PUMP_PIN, pumpOn ? HIGH : LOW);

<<<<<<< HEAD
    if (sock == -1 || WiFi.status() != WL_CONNECTED) {
=======
    // ------------------------------------------------------------------------
    // BƯỚC 3: ĐÓNG GÓI JSON VÀ GỬI DỮ LIỆU TELEMETRY LÊN SERVER QUA TCP
    // ------------------------------------------------------------------------
    // Nếu chưa có kết nối TCP hợp lệ (`sock == -1`), dừng tại đây (phần đọc cảm biến và
    // bơm tự động ở Bước 1-2 phía trên vẫn hoạt động bình thường khi ngoại tuyến).
    if (sock == -1) {
>>>>>>> fe84a8abb658bb221f2526f0af4e4d6878dc64de
        return;
    }

    // Tuần tự hóa toàn bộ số đo `DATA` thành chuỗi JSON đặt trong `send_buffer`.
    size_t len = build_json(send_buffer, sizeof(send_buffer), DATA);
    if (len == 0) {
        // Nếu độ dài trả về bằng 0 tức là bộ đệm quá nhỏ hoặc lỗi đóng gói JSON -> bỏ qua lượt gửi này.
        Serial.println("JSON serialize failed!");
        return;
    }

    // In chuỗi JSON vừa tạo ra Serial Monitor để dễ kiểm tra dữ liệu gửi đi.
    Serial.printf("Sending JSON (%u bytes): %s\n", (unsigned)len, send_buffer);
<<<<<<< HEAD
    if (!tcp_send(sock, send_buffer)) {
        closeTcpConnection("send failed");
        return;
    }
=======
    // Gửi chuỗi JSON lên Server qua TCP socket ở chế độ Non-blocking.
    tcp_send(sock, send_buffer);
>>>>>>> fe84a8abb658bb221f2526f0af4e4d6878dc64de

    // ------------------------------------------------------------------------
    // BƯỚC 4: NHẬN VÀ GIẢI MÃ LỆNH ĐIỀU KHIỂN TỪ SERVER (NẾU CÓ)
    // ------------------------------------------------------------------------
    // Đặt ký tự đầu tiên của bộ đệm nhận về `'\0'` (chuỗi rỗng) TRƯỚC khi gọi `tcp_recv()`
    // để phân biệt chắc chắn lượt này có nhận được gói tin mới hay không (tránh xử lý lại lệnh cũ).
    recv_buffer[0] = '\0';
<<<<<<< HEAD
    if (!tcp_recv(sock, recv_buffer)) {
        closeTcpConnection("receive failed");
        return;
    } 
=======
    // Thăm dò dữ liệu đến từ Server (Non-blocking: không có dữ liệu thì trả về ngay lập tức).
    tcp_recv(sock, recv_buffer);
    // Nếu ký tự đầu tiên khác `'\0'` tức là `tcp_recv()` đã ghi dữ liệu mới nhận được vào bộ đệm
    // -> giải mã JSON và cập nhật chế độ/trạng thái bơm vào biến toàn cục `ACT`.
>>>>>>> fe84a8abb658bb221f2526f0af4e4d6878dc64de
    if (recv_buffer[0] != '\0') {
        parse_json(recv_buffer, ACT);
    }
}
