/**
 * ============================================================================
 * @file    lm393_soil_sensor.h
 * @brief   Khai báo thư viện đọc cảm biến độ ẩm đất dùng mạch so sánh LM393
 *          (ngõ ra Analog AO) cho ESP32 / Arduino trong hệ thống CE224.
 * @author  Antigravity
 * @date    2026-10-24
 *
 * @details
 *  - Vai trò trong hệ thống CE224:
 *      Cung cấp giao diện C++ (`LM393SoilSensor`) và thuần C (`lm393_soil_c_*`)
 *      để đọc tín hiệu điện áp tương tự (ADC) từ chân AO của cảm biến độ ẩm đất,
 *      lọc nhiễu bằng cách lấy trung bình nhiều mẫu, rồi quy đổi tuyến tính về
 *      phần trăm độ ẩm đất (0.0% - 100.0%) phục vụ điều khiển bơm tự động và
 *      gửi dữ liệu telemetry lên Server.
 *  - Đầu vào (Input):
 *      + Chân Analog (ADC) nối với chân AO của cảm biến (trong CE224 là GPIO 32
 *        - thuộc bộ ADC1 của ESP32, hoạt động ổn định song song với Wi-Fi).
 *      + Hai mốc hiệu chuẩn thực tế: `dryValue` (đất khô 0%) và `wetValue` (ngập nước 100%).
 *  - Đầu ra (Output):
 *      + Giá trị ADC thô trung bình (`readRaw()`, phạm vi 0..4095 trên ESP32 12-bit).
 *      + Độ ẩm đất theo phần trăm (`readPercentage()`, phạm vi 0.0f..100.0f).
 *  - Liên kết với các file khác:
 *      + Triển khai chi tiết tại: `lm393_soil_sensor.cpp`.
 *      + Được `#include "lm393_soil_sensor.h"` và khởi tạo `LM393SoilSensor SoilSens(SOIL_ANALOG_PIN)`
 *        trong `ESP_SIDE.ino`.
 * ============================================================================
 */

/*
 * Header Guard truyền thống (`#ifndef` / `#define` / `#endif`):
 * Đảm bảo nội dung khai báo trong file này chỉ được trình biên dịch xử lý 1 lần,
 * tránh lỗi định nghĩa trùng lặp lớp/struct khi include nhiều nơi.
 */
#ifndef LM393_SOIL_SENSOR_H
#define LM393_SOIL_SENSOR_H

// Nạp thư viện lõi Arduino: cung cấp kiểu `uint8_t` và các hàm `pinMode`, `analogRead`, `delay`.
#include <Arduino.h>

// Chỉ khai báo `class` khi đang biên dịch ở chế độ C++ (vì ngôn ngữ C thuần không có class).
#ifdef __cplusplus

/* ============================================================================
 * GIAO DIỆN HƯỚNG ĐỐI TƯỢNG C++ (C++ CLASS INTERFACE)
 * ----------------------------------------------------------------------------
 * Quản lý chân ADC, ngưỡng hiệu chuẩn khô/ướt và bộ lọc trung bình cộng cho
 * một cảm biến độ ẩm đất LM393.
 * ============================================================================
 */

/**
 * @brief Class quản lý cảm biến độ ẩm đất LM393 (C++ Interface).
 */
class LM393SoilSensor {
public:
    /**
     * @brief Hàm tạo (Constructor): khởi tạo đối tượng cảm biến độ ẩm đất LM393.
     *
     * @details
     *  Trên ESP32, bộ ADC mặc định có độ phân giải 12-bit (giá trị 0..4095).
     *  Các giá trị mặc định `dryValue = 3200`, `wetValue = 1200` phù hợp cho
     *  dải ADC 12-bit của ESP32 khi dùng cảm biến LM393 (khô -> ADC cao, ướt -> ADC thấp).
     *
     * @param analogPin   Chân ADC nối với chân AO của cảm biến (VD: GPIO 32, 34, 35 trên ESP32; A0 trên Uno).
     * @param dryValue    Giá trị ADC thô khi que đo khô hoàn toàn ngoài không khí (ứng với 0% độ ẩm).
     * @param wetValue    Giá trị ADC thô khi que đo nhúng ngập trong nước (ứng với 100% độ ẩm).
     * @param sampleCount Số lần lấy mẫu liên tiếp để tính trung bình cộng khử nhiễu (mặc định: 15).
     */
    LM393SoilSensor(uint8_t analogPin, int dryValue = 3200, int wetValue = 1200, uint8_t sampleCount = 15);

    /**
     * @brief Thiết lập chế độ chân GPIO ở dạng ngõ vào (INPUT).
     * @note  Cần gọi một lần trong hàm `setup()` của Arduino trước khi đọc cảm biến.
     */
    void begin();

    /**
     * @brief Đọc giá trị Analog thô (Raw ADC) trung bình sau khi lọc nhiễu.
     * @return int Giá trị ADC trung bình (0..1023 trên Arduino 10-bit; 0..4095 trên ESP32 12-bit).
     */
    int readRaw();

    /**
     * @brief Đọc và quy đổi độ ẩm đất sang đơn vị phần trăm (0.0% - 100.0%).
     *
     * @details
     *  Tự động xử lý đặc tính điện trở nghịch đảo của mạch cảm biến LM393:
     *   - Đất khô  -> Điện trở giữa 2 que đo lớn -> Điện áp AO cao  -> Giá trị Raw cao  -> 0%
     *   - Đất ướt  -> Điện trở giữa 2 que đo nhỏ -> Điện áp AO thấp -> Giá trị Raw thấp -> 100%
     *  (Đồng thời cũng tự thích ứng nếu dùng loại cảm biến có chiều ngược lại).
     *
     * @return float Giá trị phần trăm độ ẩm đất đã được kẹp an toàn trong [0.0, 100.0].
     */
    float readPercentage();

    /**
     * @brief Cập nhật lại hai mốc hiệu chuẩn Khô (0%) và Ướt (100%) trong lúc chạy.
     * @param dryValue Giá trị Raw ADC đo thực tế khi khô hoàn toàn.
     * @param wetValue Giá trị Raw ADC đo thực tế khi nhúng nước.
     */
    void setCalibration(int dryValue, int wetValue);

    /**
     * @brief Thay đổi số lần lấy mẫu trung bình để điều chỉnh độ mượt / tốc độ đọc.
     * @param sampleCount Số lần lấy mẫu (khuyến nghị từ 5 đến 30; nếu truyền 0 sẽ tự ép về 1).
     */
    void setSampleCount(uint8_t sampleCount);

    /**
     * @brief Lấy mốc hiệu chuẩn khô hiện tại (hàm getter inline, không thay đổi đối tượng).
     * @return int Giá trị `_dryValue`.
     */
    int getDryValue() const { return _dryValue; }

    /**
     * @brief Lấy mốc hiệu chuẩn ướt hiện tại (hàm getter inline, không thay đổi đối tượng).
     * @return int Giá trị `_wetValue`.
     */
    int getWetValue() const { return _wetValue; }

    /**
     * @brief Lấy số chân ADC đang kết nối với cảm biến (hàm getter inline).
     * @return uint8_t Số chân GPIO (`_pin`).
     */
    uint8_t getPin() const { return _pin; }

private:
    // Các biến thành viên nội bộ lưu cấu hình của cảm biến:
    uint8_t _pin;           // Số chân ADC nối với ngõ ra Analog (AO) của module LM393
    int _dryValue;          // Giá trị ADC mốc khô hoàn toàn (0% độ ẩm)
    int _wetValue;          // Giá trị ADC mốc ướt hoàn toàn (100% độ ẩm)
    uint8_t _sampleCount;   // Số mẫu ADC đọc liên tiếp để tính trung bình cộng lọc nhiễu
};

// Mở khối `extern "C"` để các hàm giao diện C bên dưới không bị trình biên dịch C++ đổi tên.
extern "C" {
#endif /* __cplusplus */

/* ============================================================================
 * GIAO DIỆN THUẦN C (C INTERFACE - DÀNH CHO CODE THUẦN C)
 * ----------------------------------------------------------------------------
 * Cung cấp struct `lm393_soil_c_t` và các hàm C tương đương với lớp C++ ở trên.
 * ============================================================================
 */

/**
 * @brief Cấu trúc lưu thông số cấu hình của một cảm biến LM393 theo chuẩn thuần C.
 */
typedef struct {
    uint8_t pin;            // Số chân Analog (ADC) nối với chân AO của cảm biến
    int dry_value;          // Giá trị ADC mốc khô (0%)
    int wet_value;          // Giá trị ADC mốc ướt (100%)
    uint8_t sample_count;   // Số lần lấy mẫu trung bình lọc nhiễu
} lm393_soil_c_t;

/**
 * @brief Khởi tạo cảm biến độ ẩm đất theo giao diện thuần C.
 * @param sensor     Con trỏ tới struct `lm393_soil_c_t` cần khởi tạo.
 * @param analog_pin Số chân ADC nối với chân AO.
 * @param dry_val    Giá trị ADC mốc khô (0%).
 * @param wet_val    Giá trị ADC mốc ướt (100%).
 * @param samples    Số lần lấy mẫu trung bình (nếu truyền 0 sẽ tự gán mặc định 10).
 */
void lm393_soil_c_init(lm393_soil_c_t *sensor, uint8_t analog_pin, int dry_val, int wet_val, uint8_t samples);

/**
 * @brief Đọc giá trị ADC thô trung bình theo giao diện thuần C.
 * @param sensor Con trỏ tới struct cảm biến đã khởi tạo.
 * @return int   Giá trị ADC trung bình, hoặc 0 nếu `sensor` là `NULL`.
 */
int lm393_soil_c_read_raw(lm393_soil_c_t *sensor);

/**
 * @brief Đọc độ ẩm đất theo phần trăm (0.0% - 100.0%) theo giao diện thuần C.
 * @param sensor Con trỏ tới struct cảm biến đã khởi tạo.
 * @return float Độ ẩm đất (%) trong đoạn [0.0, 100.0], hoặc 0.0f nếu tham số không hợp lệ.
 */
float lm393_soil_c_read_percentage(lm393_soil_c_t *sensor);

/**
 * @brief Cập nhật lại ngưỡng hiệu chuẩn khô/ướt theo giao diện thuần C.
 * @param sensor  Con trỏ tới struct cảm biến.
 * @param dry_val Giá trị ADC mốc khô mới (0%).
 * @param wet_val Giá trị ADC mốc ướt mới (100%).
 */
void lm393_soil_c_set_calibration(lm393_soil_c_t *sensor, int dry_val, int wet_val);

// Kết thúc khối `extern "C"` khi biên dịch ở chế độ C++.
#ifdef __cplusplus
}
#endif /* __cplusplus */

// Kết thúc Header Guard `LM393_SOIL_SENSOR_H`.
#endif /* LM393_SOIL_SENSOR_H */
