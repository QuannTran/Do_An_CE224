/**
 * ============================================================================
 * @file    dht22_sensor.h
 * @brief   Khai báo thư viện đọc cảm biến nhiệt độ & độ ẩm không khí DHT22
 *          (AM2302) cho vi điều khiển ESP32 / Arduino trong hệ thống CE224.
 * @author  Antigravity
 * @date    2026-10-24
 *
 * @details
 *  - Vai trò trong hệ thống CE224:
 *      Cung cấp giao diện phần mềm (cả dạng hướng đối tượng C++ `DHT22Sensor`
 *      lẫn dạng hàm thuần C `dht22_c_*`) để giao tiếp 1 dây (1-Wire tùy biến)
 *      với cảm biến DHT22, lấy nhiệt độ không khí (°C) và độ ẩm tương đối (%RH)
 *      phục vụ gửi telemetry lên Server.
 *  - Đầu vào (Input):
 *      + Số chân GPIO nối với chân Data (Out) của cảm biến DHT22 (trong đồ án
 *        CE224 là GPIO 33 - `DHT22_PIN`).
 *      + Tín hiệu xung số 40 bit truyền từ cảm biến DHT22 về ESP32.
 *  - Đầu ra (Output):
 *      + Mã trạng thái đọc cảm biến (`dht_status_t`).
 *      + Giá trị nhiệt độ (°C) và độ ẩm không khí (%RH) kiểu `float`.
 *  - Liên kết với các file khác:
 *      + Triển khai chi tiết tại: `dht22_sensor.cpp`.
 *      + Được `#include "dht22_sensor.h"` và khởi tạo đối tượng toàn cục
 *        `DHT22Sensor DHT22(DHT22_PIN)` trong `ESP_SIDE.ino`.
 * ============================================================================
 */

/*
 * Header Guard truyền thống (`#ifndef` / `#define` / `#endif`):
 * Nếu macro `DHT22_SENSOR_H` chưa được định nghĩa thì mới biên dịch phần nội
 * dung bên trong, giúp tránh lỗi khai báo trùng lặp enum/class/struct khi
 * nhiều file `.cpp` cùng `#include "dht22_sensor.h"`.
 */
#ifndef DHT22_SENSOR_H
#define DHT22_SENSOR_H

// Nạp thư viện lõi Arduino: cung cấp kiểu `uint8_t`, `uint32_t`, hằng `NAN`,
// và các hàm phần cứng như `pinMode`, `digitalWrite`, `digitalRead`, `millis`, `micros`.
#include <Arduino.h>

/* ============================================================================
 * ĐỊNH NGHĨA KIỂU LIỆT KÊ (ENUM) MÃ TRẠNG THÁI ĐỌC CẢM BIẾN
 * ----------------------------------------------------------------------------
 * `typedef enum { ... } dht_status_t;` tạo ra kiểu dữ liệu mới `dht_status_t`
 * gồm tập hợp các hằng số nguyên có tên gọi dễ hiểu, giúp hàm `read()` báo
 * chính xác kết quả thành công hay nguyên nhân lỗi cụ thể.
 * ============================================================================
 */

/**
 * @brief Mã trạng thái trả về khi đọc cảm biến DHT22.
 */
typedef enum {
    DHT_OK = 0,             /*!< Giá trị 0: Đọc dữ liệu thành công và mã kiểm tra Checksum hợp lệ */
    DHT_ERR_TIMEOUT,        /*!< Giá trị 1: Lỗi hết thời gian chờ cảm biến phản hồi (đứt dây/mất nguồn/sai chân) */
    DHT_ERR_CHECKSUM,       /*!< Giá trị 2: Lỗi sai mã kiểm tra Checksum (tín hiệu bị nhiễu trên đường dây) */
    DHT_ERR_TOO_FAST        /*!< Giá trị 3: Cảnh báo gọi đọc quá nhanh (< 2 giây/lần), giữ nguyên dữ liệu cũ */
} dht_status_t;

/*
 * Kiểm tra xem trình biên dịch hiện tại có đang biên dịch theo chuẩn C++ hay không.
 * Macro `__cplusplus` được trình biên dịch C++ tự động định nghĩa.
 * Lớp (`class`) chỉ tồn tại trong C++, nên cần bọc trong `#ifdef __cplusplus`
 * để file header này vẫn có thể dùng an toàn trong các file thuần C (`.c`).
 */
#ifdef __cplusplus

/* ============================================================================
 * GIAO DIỆN HƯỚNG ĐỐI TƯỢNG C++ (C++ CLASS INTERFACE)
 * ----------------------------------------------------------------------------
 * Đóng gói chân GPIO, dữ liệu nhiệt độ/độ ẩm mới nhất, mốc thời gian đọc gần
 * nhất và toàn bộ logic giao tiếp 1 dây vào một đối tượng `DHT22Sensor`.
 * ============================================================================
 */

/**
 * @brief Class quản lý cảm biến DHT22 (C++ Interface).
 */
class DHT22Sensor {
public:
    /**
     * @brief Hàm tạo (Constructor): khởi tạo đối tượng cảm biến DHT22.
     * @param pin Chân GPIO Digital nối với chân Data (Out) của cảm biến DHT22.
     */
    DHT22Sensor(uint8_t pin);

    /**
     * @brief Thiết lập chế độ chân GPIO ban đầu cho cảm biến.
     * @note  Cần gọi một lần duy nhất trong hàm `setup()` của Arduino.
     */
    void begin();

    /**
     * @brief Thực hiện một chu trình giao tiếp để đọc dữ liệu mới từ DHT22.
     * @param forceRead Nếu `true`: bỏ qua giới hạn 2 giây giữa 2 lần đọc và ép
     *                  đọc ngay; mặc định là `false` để bảo vệ chuẩn lấy mẫu 0.5 Hz.
     * @return dht_status_t Mã trạng thái kết quả (`DHT_OK`, `DHT_ERR_TIMEOUT`,
     *         `DHT_ERR_CHECKSUM` hoặc `DHT_ERR_TOO_FAST`).
     */
    dht_status_t read(bool forceRead = false);

    /**
     * @brief Lấy giá trị nhiệt độ môi trường lần đọc thành công gần nhất (°C).
     * @return float Nhiệt độ theo độ C, hoặc `NAN` (Not-a-Number) nếu chưa đọc thành công lần nào.
     */
    float getTemperature();

    /**
     * @brief Lấy giá trị độ ẩm không khí lần đọc thành công gần nhất (%RH).
     * @return float Độ ẩm tương đối từ 0.0 đến 100.0%, hoặc `NAN` nếu chưa đọc thành công.
     */
    float getHumidity();

    /**
     * @brief Chuyển đổi mã lỗi `dht_status_t` sang chuỗi văn bản tiếng Việt để in log Serial.
     * @note  Từ khóa `static` cho phép gọi trực tiếp qua tên lớp `DHT22Sensor::getStatusString(...)`
     *        mà không cần thông qua một đối tượng cụ thể.
     * @param status Mã trạng thái cần chuyển đổi.
     * @return const char* Con trỏ tới chuỗi hằng mô tả trạng thái.
     */
    static const char* getStatusString(dht_status_t status);

    /**
     * @brief Trả về số thứ tự chân GPIO đang gắn với cảm biến (hàm inline).
     * @note  Từ khóa `const` ở cuối cam kết hàm này chỉ đọc dữ liệu, không sửa thuộc tính của đối tượng.
     * @return uint8_t Số chân GPIO (`_pin`).
     */
    uint8_t getPin() const { return _pin; }

private:
    // Các biến thành viên nội bộ (private) - chỉ các hàm bên trong lớp DHT22Sensor mới truy cập được:
    uint8_t _pin;               // Số chân GPIO kết nối với chân Data của DHT22
    float _temperature;         // Bộ đệm lưu nhiệt độ (°C) của lần đọc thành công gần nhất
    float _humidity;            // Bộ đệm lưu độ ẩm (%RH) của lần đọc thành công gần nhất
    uint32_t _lastReadTime;     // Mốc thời gian (`millis()`) của lần đọc gần nhất để kiểm tra chu kỳ 2 giây
    dht_status_t _lastStatus;   // Lưu lại mã trạng thái của lần gọi `read()` gần nhất

    /**
     * @brief Hàm nội bộ: chờ và đo độ rộng xung ở một mức logic nhất định (HIGH hoặc LOW).
     * @param level         Mức logic cần chờ cho tới khi đổi trạng thái (`HIGH` hoặc `LOW`).
     * @param timeoutMicros Thời gian chờ tối đa tính bằng micro-giây (us) trước khi báo timeout.
     * @return uint32_t     Thời gian xung kéo dài (us), hoặc `0xFFFFFFFF` nếu quá thời gian chờ.
     */
    uint32_t waitForPulse(uint8_t level, uint32_t timeoutMicros);
};

/*
 * `extern "C" {`:
 * Báo cho trình biên dịch C++ giữ nguyên tên hàm kiểu C (không mã hóa tên -
 * không Name Mangling) cho các hàm C Interface bên dưới, giúp code thuần C
 * có thể gọi liên kết (link) chính xác tới các hàm cài đặt trong file `.cpp`.
 */
extern "C" {
#endif /* __cplusplus */

/* ============================================================================
 * GIAO DIỆN THUẦN C (C INTERFACE - DÀNH CHO DỰ ÁN HOẶC MODULE CODE THUẦN C)
 * ----------------------------------------------------------------------------
 * Cho phép các file `.c` sử dụng cùng chức năng đọc DHT22 thông qua struct
 * `dht22_c_t` và các hàm nhận con trỏ struct (mô phỏng hướng đối tượng trong C).
 * ============================================================================
 */

/**
 * @brief Cấu trúc lưu trữ trạng thái của một cảm biến DHT22 theo chuẩn thuần C.
 */
typedef struct {
    uint8_t pin;                // Số chân GPIO nối với chân Data của DHT22
    float temperature;          // Giá trị nhiệt độ (°C) đọc được gần nhất
    float humidity;             // Giá trị độ ẩm (%RH) đọc được gần nhất
    uint32_t last_read_time;    // Thời điểm đọc gần nhất theo `millis()` (ms)
    dht_status_t last_status;   // Mã trạng thái kết quả của lần đọc gần nhất
} dht22_c_t;

/**
 * @brief Khởi tạo cấu trúc cảm biến DHT22 và cấu hình chân GPIO (giao diện C).
 * @param sensor Con trỏ tới struct `dht22_c_t` cần khởi tạo.
 * @param pin    Số chân GPIO nối tới cảm biến DHT22.
 */
void dht22_c_init(dht22_c_t *sensor, uint8_t pin);

/**
 * @brief Đọc dữ liệu nhiệt độ & độ ẩm mới từ cảm biến DHT22 (giao diện C).
 * @param sensor     Con trỏ tới struct `dht22_c_t` đã khởi tạo.
 * @param force_read `true` để ép đọc bỏ qua chu kỳ 2 giây, `false` để đọc bình thường.
 * @return dht_status_t Mã trạng thái đọc cảm biến.
 */
dht_status_t dht22_c_read(dht22_c_t *sensor, bool force_read);

/**
 * @brief Lấy giá trị nhiệt độ (°C) đang lưu trong struct cảm biến (giao diện C).
 * @param sensor Con trỏ tới struct `dht22_c_t`.
 * @return float Nhiệt độ (°C), hoặc `NAN` nếu `sensor` là `NULL` hoặc chưa có dữ liệu.
 */
float dht22_c_get_temperature(dht22_c_t *sensor);

/**
 * @brief Lấy giá trị độ ẩm (%RH) đang lưu trong struct cảm biến (giao diện C).
 * @param sensor Con trỏ tới struct `dht22_c_t`.
 * @return float Độ ẩm (%RH), hoặc `NAN` nếu `sensor` là `NULL` hoặc chưa có dữ liệu.
 */
float dht22_c_get_humidity(dht22_c_t *sensor);

/**
 * @brief Chuyển mã trạng thái `dht_status_t` thành chuỗi thông báo (giao diện C).
 * @param status Mã trạng thái cần giải thích.
 * @return const char* Chuỗi mô tả trạng thái bằng tiếng Việt.
 */
const char* dht22_c_get_status_string(dht_status_t status);

// Đóng khối `extern "C"` nếu đang biên dịch bằng trình biên dịch C++.
#ifdef __cplusplus
}
#endif /* __cplusplus */

// Kết thúc phạm vi bảo vệ của Header Guard `DHT22_SENSOR_H`.
#endif /* DHT22_SENSOR_H */
