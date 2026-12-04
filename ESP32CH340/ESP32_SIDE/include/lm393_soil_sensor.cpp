/**
 * @file lm393_soil_sensor.cpp
 * @brief Triển khai thư viện đọc cảm biến độ ẩm đất LM393 cho Arduino IDE
 */

#include "lm393_soil_sensor.h"

/* ==================================================================== */
/*                       C++ CLASS IMPLEMENTATION                       */
/* ==================================================================== */

LM393SoilSensor::LM393SoilSensor(uint8_t analogPin, int dryValue, int wetValue, uint8_t sampleCount)
    : _pin(analogPin), _dryValue(dryValue), _wetValue(wetValue), _sampleCount(sampleCount)
{
    if (_sampleCount == 0) {
        _sampleCount = 1;
    }
}

void LM393SoilSensor::begin()
{
    pinMode(_pin, INPUT);
}

int LM393SoilSensor::readRaw()
{
    if (_sampleCount <= 1) {
        return analogRead(_pin);
    }

    long sum = 0;
    for (uint8_t i = 0; i < _sampleCount; i++) {
        sum += analogRead(_pin);
        delay(2); // Dừng ngắn 2ms giữa các lần lấy mẫu để ổn định điện áp ADC
    }

    return (int)(sum / _sampleCount);
}

float LM393SoilSensor::readPercentage()
{
    if (_dryValue == _wetValue) {
        return 0.0f; // Tránh chia cho 0
    }

    int currentRaw = readRaw();
    float percentage = 0.0f;

    /*
     * Đối với module LM393 đo độ ẩm đất:
     * - Khi khô (trong không khí): Điện trở lớn -> Điện áp cao -> Giá trị Raw cao (_dryValue > _wetValue)
     * - Khi ướt (nhúng nước): Điện trở nhỏ -> Điện áp thấp -> Giá trị Raw thấp
     * 
     * Nếu dùng cảm biến đảo chiều (khi ướt Raw lại cao hơn), code vẫn tự động tính đúng:
     */
    if (_dryValue > _wetValue) {
        percentage = ((float)(_dryValue - currentRaw) / (float)(_dryValue - _wetValue)) * 100.0f;
    } else {
        percentage = ((float)(currentRaw - _dryValue) / (float)(_wetValue - _dryValue)) * 100.0f;
    }

    // Giới hạn trong khoảng 0.0% đến 100.0%
    if (percentage < 0.0f) {
        percentage = 0.0f;
    } else if (percentage > 100.0f) {
        percentage = 100.0f;
    }

    return percentage;
}

void LM393SoilSensor::setCalibration(int dryValue, int wetValue)
{
    _dryValue = dryValue;
    _wetValue = wetValue;
}

void LM393SoilSensor::setSampleCount(uint8_t sampleCount)
{
    _sampleCount = (sampleCount > 0) ? sampleCount : 1;
}

/* ==================================================================== */
/*                       C INTERFACE IMPLEMENTATION                     */
/* ==================================================================== */

extern "C" {

void lm393_soil_c_init(lm393_soil_c_t *sensor, uint8_t analog_pin, int dry_val, int wet_val, uint8_t samples)
{
    if (sensor == NULL) return;
    sensor->pin = analog_pin;
    sensor->dry_value = dry_val;
    sensor->wet_value = wet_val;
    sensor->sample_count = (samples > 0) ? samples : 10;
    pinMode(analog_pin, INPUT);
}

int lm393_soil_c_read_raw(lm393_soil_c_t *sensor)
{
    if (sensor == NULL) return 0;
    
    long sum = 0;
    for (uint8_t i = 0; i < sensor->sample_count; i++) {
        sum += analogRead(sensor->pin);
        delay(2);
    }
    return (int)(sum / sensor->sample_count);
}

float lm393_soil_c_read_percentage(lm393_soil_c_t *sensor)
{
    if (sensor == NULL || sensor->dry_value == sensor->wet_value) return 0.0f;

    int current = lm393_soil_c_read_raw(sensor);
    float pct = 0.0f;

    if (sensor->dry_value > sensor->wet_value) {
        pct = ((float)(sensor->dry_value - current) / (float)(sensor->dry_value - sensor->wet_value)) * 100.0f;
    } else {
        pct = ((float)(current - sensor->dry_value) / (float)(sensor->wet_value - sensor->dry_value)) * 100.0f;
    }

    if (pct < 0.0f) pct = 0.0f;
    if (pct > 100.0f) pct = 100.0f;

    return pct;
}

void lm393_soil_c_set_calibration(lm393_soil_c_t *sensor, int dry_val, int wet_val)
{
    if (sensor == NULL) return;
    sensor->dry_value = dry_val;
    sensor->wet_value = wet_val;
}

}
