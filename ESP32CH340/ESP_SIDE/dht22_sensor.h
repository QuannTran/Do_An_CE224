/**
 * @file dht22_sensor.h
 * @brief Thư viện đọc cảm biến nhiệt độ & độ ẩm không khí DHT22 (AM2302) cho Arduino IDE
 * @author Antigravity
 * @date 2026-10-24
 */

#ifndef DHT22_SENSOR_H
#define DHT22_SENSOR_H

#include <Arduino.h>

/**
 * @brief Mã trạng thái trả về khi đọc cảm biến DHT22
 */
typedef enum {
    DHT_OK = 0,             /*!< Đọc dữ liệu thành công */
    DHT_ERR_TIMEOUT,        /*!< Lỗi: Quá thời gian chờ cảm biến phản hồi (kiểm tra dây nối/nguồn) */
    DHT_ERR_CHECKSUM,       /*!< Lỗi: Sai mã kiểm tra Checksum (nhiễu đường truyền) */
    DHT_ERR_TOO_FAST        /*!< Cảnh báo: Đọc quá nhanh (< 2 giây), trả về dữ liệu lần đọc trước */
} dht_status_t;

#ifdef __cplusplus
/**
 * @brief Class quản lý cảm biến DHT22 (C++ Interface)
 */
class DHT22Sensor {
public:
    /**
     * @brief Khởi tạo đối tượng cảm biến DHT22
     * @param pin Chân Digital nối với chân Data (Out) của DHT22
     */
    DHT22Sensor(uint8_t pin);

    /**
     * @brief Thiết lập chân pin (gọi trong hàm setup() của Arduino)
     */
    void begin();

    /**
     * @brief Đọc dữ liệu mới từ cảm biến DHT22
     * @param forceRead Bỏ qua giới hạn 2 giây để ép buộc đọc ngay lập tức (mặc định false)
     * @return dht_status_t Mã trạng thái (DHT_OK, DHT_ERR_TIMEOUT, DHT_ERR_CHECKSUM...)
     */
    dht_status_t read(bool forceRead = false);

    /**
     * @brief Lấy nhiệt độ môi trường (°C)
     * @return float Nhiệt độ (°C), hoặc NAN nếu chưa đọc được
     */
    float getTemperature();

    /**
     * @brief Lấy độ ẩm không khí (%RH)
     * @return float Độ ẩm (%RH), hoặc NAN nếu chưa đọc được
     */
    float getHumidity();

    /**
     * @brief Chuyển đổi mã trạng thái sang chuỗi thông báo dễ đọc
     */
    static const char* getStatusString(dht_status_t status);

    uint8_t getPin() const { return _pin; }

private:
    uint8_t _pin;
    float _temperature;
    float _humidity;
    uint32_t _lastReadTime;
    dht_status_t _lastStatus;

    uint32_t waitForPulse(uint8_t level, uint32_t timeoutMicros);
};

extern "C" {
#endif /* __cplusplus */

/* ==================================================================== */
/*                    C INTERFACE (Dành cho code thuần C)              */
/* ==================================================================== */

typedef struct {
    uint8_t pin;
    float temperature;
    float humidity;
    uint32_t last_read_time;
    dht_status_t last_status;
} dht22_c_t;

void dht22_c_init(dht22_c_t *sensor, uint8_t pin);
dht_status_t dht22_c_read(dht22_c_t *sensor, bool force_read);
float dht22_c_get_temperature(dht22_c_t *sensor);
float dht22_c_get_humidity(dht22_c_t *sensor);
const char* dht22_c_get_status_string(dht_status_t status);

#ifdef __cplusplus
}
#endif /* __cplusplus */

#endif /* DHT22_SENSOR_H */
