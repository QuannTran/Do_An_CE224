/**
 * @file dht22_sensor.cpp
 * @brief Triển khai thư viện đọc cảm biến DHT22 cho Arduino IDE
 */

#include "dht22_sensor.h"

/* ==================================================================== */
/*                       C++ CLASS IMPLEMENTATION                       */
/* ==================================================================== */

DHT22Sensor::DHT22Sensor(uint8_t pin)
    : _pin(pin), _temperature(NAN), _humidity(NAN), _lastReadTime(0), _lastStatus(DHT_ERR_TIMEOUT)
{
}

void DHT22Sensor::begin()
{
    pinMode(_pin, INPUT_PULLUP);
    _lastReadTime = millis() - 3000; // Cho phép đọc ngay lần đầu tiên
}

uint32_t DHT22Sensor::waitForPulse(uint8_t level, uint32_t timeoutMicros)
{
    uint32_t start = micros();
    while (digitalRead(_pin) == level) {
        if ((micros() - start) > timeoutMicros) {
            return 0xFFFFFFFF; // Hết thời gian chờ (Timeout)
        }
    }
    return micros() - start;
}

dht_status_t DHT22Sensor::read(bool forceRead)
{
    uint32_t now = millis();

    // Cảm biến DHT22 chỉ có thể lấy mẫu tối đa 1 lần mỗi 2 giây (0.5 Hz)
    if (!forceRead && (now - _lastReadTime < 2000)) {
        return DHT_ERR_TOO_FAST;
    }
    _lastReadTime = now;

    uint8_t data[5] = {0, 0, 0, 0, 0};

    // 1. Gửi tín hiệu Start tới cảm biến
    pinMode(_pin, OUTPUT);
    digitalWrite(_pin, LOW);
    delay(5); // Kéo xuống LOW ít nhất 1-10ms (chuẩn 5ms rất ổn định trên mọi MCU)

    digitalWrite(_pin, HIGH);
    delayMicroseconds(30);

    pinMode(_pin, INPUT_PULLUP);

    // Bắt đầu phần đo thời gian chính xác cao: Khóa ngắt tạm thời để tránh nhiễu xung
    noInterrupts();

    // 2. Chờ cảm biến phản hồi (DHT kéo LOW 80us rồi kéo HIGH 80us)
    // Chờ chân hạ xuống LOW (DHT bắt đầu phản hồi)
    if (waitForPulse(HIGH, 100) == 0xFFFFFFFF) {
        interrupts();
        _lastStatus = DHT_ERR_TIMEOUT;
        return DHT_ERR_TIMEOUT;
    }
    // Đo xung LOW 80us của DHT
    if (waitForPulse(LOW, 120) == 0xFFFFFFFF) {
        interrupts();
        _lastStatus = DHT_ERR_TIMEOUT;
        return DHT_ERR_TIMEOUT;
    }
    // Đo xung HIGH 80us của DHT
    if (waitForPulse(HIGH, 120) == 0xFFFFFFFF) {
        interrupts();
        _lastStatus = DHT_ERR_TIMEOUT;
        return DHT_ERR_TIMEOUT;
    }

    // 3. Đọc 40 bits dữ liệu (5 bytes)
    for (int i = 0; i < 40; i++) {
        // Mỗi bit bắt đầu bằng xung LOW kéo dài ~50us
        if (waitForPulse(LOW, 80) == 0xFFFFFFFF) {
            interrupts();
            _lastStatus = DHT_ERR_TIMEOUT;
            return DHT_ERR_TIMEOUT;
        }

        // Đo độ rộng xung HIGH:
        // - Xung HIGH ~26-28us -> Bit 0
        // - Xung HIGH ~70us    -> Bit 1
        uint32_t highDuration = waitForPulse(HIGH, 120);
        if (highDuration == 0xFFFFFFFF) {
            interrupts();
            _lastStatus = DHT_ERR_TIMEOUT;
            return DHT_ERR_TIMEOUT;
        }

        // Ngưỡng phân biệt bit 0 và 1 là khoảng 40us
        if (highDuration > 40) {
            data[i / 8] |= (1 << (7 - (i % 8)));
        }
    }

    // Mở lại ngắt sau khi hoàn tất đọc 40 bit
    interrupts();

    // 4. Kiểm tra mã Checksum
    uint8_t checksum = (data[0] + data[1] + data[2] + data[3]) & 0xFF;
    if (data[4] != checksum) {
        _lastStatus = DHT_ERR_CHECKSUM;
        return DHT_ERR_CHECKSUM;
    }

    // 5. Giải mã độ ẩm (16-bit: data[0] và data[1])
    uint16_t rawHumidity = ((uint16_t)data[0] << 8) | data[1];
    _humidity = (float)rawHumidity * 0.1f;

    // 6. Giải mã nhiệt độ (16-bit: data[2] và data[3], bit cao nhất là bit dấu âm)
    uint16_t rawTemp = (((uint16_t)data[2] & 0x7F) << 8) | data[3];
    float temp = (float)rawTemp * 0.1f;
    if (data[2] & 0x80) {
        temp = -temp; // Nhiệt độ âm dưới 0°C
    }
    _temperature = temp;

    _lastStatus = DHT_OK;
    return DHT_OK;
}

float DHT22Sensor::getTemperature()
{
    return _temperature;
}

float DHT22Sensor::getHumidity()
{
    return _humidity;
}

const char* DHT22Sensor::getStatusString(dht_status_t status)
{
    switch (status) {
        case DHT_OK:
            return "OK (Thành công)";
        case DHT_ERR_TIMEOUT:
            return "Lỗi Timeout (Không nhận được phản hồi, kiểm tra dây Data/Nguồn)";
        case DHT_ERR_CHECKSUM:
            return "Lỗi Checksum (Nhiễu tín hiệu truyền)";
        case DHT_ERR_TOO_FAST:
            return "Cảnh báo: Đọc quá nhanh (< 2s giữa 2 lần đọc)";
        default:
            return "Lỗi không xác định";
    }
}

/* ==================================================================== */
/*                       C INTERFACE IMPLEMENTATION                     */
/* ==================================================================== */

extern "C" {

void dht22_c_init(dht22_c_t *sensor, uint8_t pin)
{
    if (sensor == NULL) return;
    sensor->pin = pin;
    sensor->temperature = NAN;
    sensor->humidity = NAN;
    sensor->last_read_time = millis() - 3000;
    sensor->last_status = DHT_ERR_TIMEOUT;
    pinMode(pin, INPUT_PULLUP);
}

dht_status_t dht22_c_read(dht22_c_t *sensor, bool force_read)
{
    if (sensor == NULL) return DHT_ERR_TIMEOUT;

    DHT22Sensor cppSensor(sensor->pin);
    dht_status_t status = cppSensor.read(force_read);
    
    sensor->last_status = status;
    if (status == DHT_OK) {
        sensor->temperature = cppSensor.getTemperature();
        sensor->humidity = cppSensor.getHumidity();
    }
    return status;
}

float dht22_c_get_temperature(dht22_c_t *sensor)
{
    return (sensor != NULL) ? sensor->temperature : NAN;
}

float dht22_c_get_humidity(dht22_c_t *sensor)
{
    return (sensor != NULL) ? sensor->humidity : NAN;
}

const char* dht22_c_get_status_string(dht_status_t status)
{
    return DHT22Sensor::getStatusString(status);
}

}
