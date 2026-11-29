/**
 * @file lm393_soil_sensor.h
 * @brief Thư viện đọc cảm biến độ ẩm đất LM393 cho Arduino IDE (hỗ trợ ESP32, ESP8266, Arduino Uno/Nano, STM32...)
 * @author Antigravity
 * @date 2026-10-24
 */

#ifndef LM393_SOIL_SENSOR_H
#define LM393_SOIL_SENSOR_H

#include <Arduino.h>

#ifdef __cplusplus
/**
 * @brief Class quản lý cảm biến độ ẩm đất LM393 (C++ Interface)
 */
class LM393SoilSensor {
public:
    /**
     * @brief Khởi tạo đối tượng cảm biến LM393
     * 
     * @param analogPin Chân Analog nối với chân AO của cảm biến (VD: A0 trên Arduino, hoặc GPIO 32, 34, 35 trên ESP32)
     * @param dryValue Giá trị Raw đọc được khi que đo khô hoàn toàn ngoài không khí (0% độ ẩm)
     * @param wetValue Giá trị Raw đọc được khi que đo nhúng ngập trong cốc nước (100% độ ẩm)
     * @param sampleCount Số lần lấy mẫu trung bình để khử nhiễu (mặc định: 15)
     */
    LM393SoilSensor(uint8_t analogPin, int dryValue = 3200, int wetValue = 1200, uint8_t sampleCount = 15);

    /**
     * @brief Thiết lập chân pin (gọi trong hàm setup() của Arduino)
     */
    void begin();

    /**
     * @brief Đọc giá trị Analog Raw trung bình sau khi lọc nhiễu
     * @return int Giá trị Raw trung bình (VD: 0 - 1023 trên Uno, 0 - 4095 trên ESP32)
     */
    int readRaw();

    /**
     * @brief Đọc độ ẩm đất đã được chuyển đổi thành phần trăm (0.0% - 100.0%)
     * 
     * Tự động xử lý cơ chế của LM393: 
     * Khô (R cao -> Raw cao) -> 0%
     * Ướt (R thấp -> Raw thấp) -> 100%
     * 
     * @return float Giá trị phần trăm độ ẩm từ 0.0 đến 100.0%
     */
    float readPercentage();

    /**
     * @brief Cập nhật lại ngưỡng hiệu chuẩn Khô (0%) và Ướt (100%)
     * 
     * @param dryValue Giá trị Raw khi khô
     * @param wetValue Giá trị Raw khi ướt
     */
    void setCalibration(int dryValue, int wetValue);

    /**
     * @brief Thay đổi số lần lấy mẫu trung bình
     * @param sampleCount Số lần lấy mẫu (khuyến nghị 5 - 30)
     */
    void setSampleCount(uint8_t sampleCount);

    int getDryValue() const { return _dryValue; }
    int getWetValue() const { return _wetValue; }
    uint8_t getPin() const { return _pin; }

private:
    uint8_t _pin;
    int _dryValue;
    int _wetValue;
    uint8_t _sampleCount;
};

extern "C" {
#endif /* __cplusplus */

/* ==================================================================== */
/*                    C INTERFACE (Dành cho code thuần C)              */
/* ==================================================================== */

typedef struct {
    uint8_t pin;
    int dry_value;
    int wet_value;
    uint8_t sample_count;
} lm393_soil_c_t;

/**
 * @brief Khởi tạo cảm biến theo kiểu C
 */
void lm393_soil_c_init(lm393_soil_c_t *sensor, uint8_t analog_pin, int dry_val, int wet_val, uint8_t samples);

/**
 * @brief Đọc giá trị Raw trung bình theo kiểu C
 */
int lm393_soil_c_read_raw(lm393_soil_c_t *sensor);

/**
 * @brief Đọc độ ẩm theo phần trăm (0.0% - 100.0%) theo kiểu C
 */
float lm393_soil_c_read_percentage(lm393_soil_c_t *sensor);

/**
 * @brief Cập nhật giá trị hiệu chuẩn theo kiểu C
 */
void lm393_soil_c_set_calibration(lm393_soil_c_t *sensor, int dry_val, int wet_val);

#ifdef __cplusplus
}
#endif /* __cplusplus */

#endif /* LM393_SOIL_SENSOR_H */
