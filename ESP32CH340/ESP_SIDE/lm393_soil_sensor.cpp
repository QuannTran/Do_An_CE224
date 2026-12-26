/**
 * ============================================================================
 * @file    lm393_soil_sensor.cpp
 * @brief   Triển khai thuật toán đọc, lọc nhiễu trung bình và quy đổi phần trăm
 *          độ ẩm đất cho cảm biến LM393 (ngõ ra Analog AO) trong hệ thống CE224.
 *
 * @details
 *  - Vai trò trong hệ thống CE224:
 *      Cài đặt các phương thức của lớp `LM393SoilSensor` và các hàm thuần C
 *      `lm393_soil_c_*` để đọc bộ chuyển đổi tương tự sang số (ADC) của ESP32,
 *      lọc nhiễu nguồn/điện cực bằng bộ lọc trung bình trượt đơn giản (nhiều
 *      mẫu liên tiếp cách nhau 2ms), rồi nội suy tuyến tính ra % độ ẩm đất.
 *  - Đầu vào (Input):
 *      + Điện áp Analog (0V - 3.3V) từ chân AO của module LM393 đưa vào chân
 *        GPIO ADC (`_pin`, mặc định GPIO 32 trên ESP32).
 *      + Ngưỡng hiệu chuẩn `_dryValue` (0%) và `_wetValue` (100%).
 *  - Đầu ra (Output):
 *      + Giá trị ADC thô trung bình kiểu `int`.
 *      + Giá trị độ ẩm đất phần trăm kiểu `float` trong khoảng `[0.0f, 100.0f]`.
 *  - Liên kết với các file khác:
 *      + Triển khai các khai báo trong `lm393_soil_sensor.h`.
 *      + Được gọi định kỳ mỗi 2 giây qua `SoilSens.readPercentage()` trong
 *        `ESP_SIDE.ino` để vừa gửi lên Server vừa làm đầu vào cho bộ điều khiển
 *        bơm nước chế độ AUTO.
 * ============================================================================
 */

// Nạp file header tương ứng để đảm bảo khớp khai báo lớp, struct và nguyên mẫu hàm.
#include "lm393_soil_sensor.h"

/* ============================================================================
 *                 PHẦN 1: TRIỂN KHAI LỚP C++ (LM393SoilSensor)
 * ============================================================================
 */

/**
 * @brief Hàm tạo (Constructor) của lớp `LM393SoilSensor`.
 *
 * @details
 *  Khởi tạo chân ADC, hai ngưỡng hiệu chuẩn khô/ướt và số lượng mẫu lấy trung
 *  bình thông qua Member Initializer List. Nếu người dùng vô tình truyền
 *  `sampleCount = 0`, hàm tự động nâng lên `1` để tránh lỗi chia cho 0 khi tính
 *  trung bình cộng.
 *
 * @param analogPin   Số chân GPIO hỗ trợ ADC nối với chân AO của cảm biến.
 * @param dryValue    Giá trị ADC khi que đo khô hoàn toàn (mốc 0%).
 * @param wetValue    Giá trị ADC khi que đo nhúng ngập nước (mốc 100%).
 * @param sampleCount Số mẫu đọc liên tiếp để lọc nhiễu (tối thiểu 1).
 */
LM393SoilSensor::LM393SoilSensor(uint8_t analogPin, int dryValue, int wetValue, uint8_t sampleCount)
    : _pin(analogPin), _dryValue(dryValue), _wetValue(wetValue), _sampleCount(sampleCount)
{
    // Chặn trường hợp `_sampleCount == 0` để đảm bảo phép chia `sum / _sampleCount` luôn an toàn.
    if (_sampleCount == 0) {
        _sampleCount = 1;
    }
}

/**
 * @brief Cấu hình chân GPIO làm ngõ vào tín hiệu tương tự (INPUT).
 * @note  Gọi trong hàm `setup()` của `ESP_SIDE.ino`.
 */
void LM393SoilSensor::begin()
{
    // Đặt chân ADC ở chế độ ngõ vào (trở kháng cao, không kéo lên/kéo xuống
    // để tránh làm sai lệch điện áp đo từ cầu phân áp của cảm biến LM393).
    pinMode(_pin, INPUT);
}

/**
 * @brief Đọc giá trị ADC thô (Raw) và lọc nhiễu bằng phương pháp lấy trung bình cộng.
 *
 * @details
 *  Tín hiệu ADC từ que đo độ ẩm đất thường bị dao động nhẹ do nhiễu nguồn Wi-Fi
 *  trên ESP32 hoặc nhiễu điện hóa trong đất. Đọc `_sampleCount` lần liên tiếp
 *  (mỗi lần cách nhau 2ms) rồi chia trung bình giúp số đo ổn định và mượt hơn nhiều.
 *
 * @return int Giá trị ADC thô trung bình (0..4095 trên ESP32 12-bit).
 */
int LM393SoilSensor::readRaw()
{
    // Nhánh tối ưu: nếu chỉ lấy 1 mẫu thì đọc trực tiếp và trả về ngay, không cần vòng lặp hay `delay`.
    if (_sampleCount <= 1) {
        return analogRead(_pin);
    }

    // Dùng kiểu `long` (số nguyên có dấu 32-bit) để cộng dồn nhằm tránh tràn số
    // (overflow) khi cộng nhiều giá trị ADC (ví dụ 30 * 4095 = 122850, vượt quá int 16-bit trên Arduino Uno).
    long sum = 0;

    // Lặp đọc ADC đúng `_sampleCount` lần (mặc định 15 lần -> tổng thời gian ~30ms).
    for (uint8_t i = 0; i < _sampleCount; i++) {
        // Đọc điện áp tức thời tại chân `_pin` và cộng dồn vào biến tổng `sum`.
        sum += analogRead(_pin);
        // Nghỉ 2ms giữa hai lần đọc liên tiếp để tụ lấy mẫu nội bộ của bộ ADC ổn định điện áp.
        delay(2); // Dừng ngắn 2ms giữa các lần lấy mẫu để ổn định điện áp ADC
    }

    // Chia tổng cho số lượng mẫu để ra giá trị trung bình cộng, sau đó ép kiểu về `int`.
    return (int)(sum / _sampleCount);
}

/**
 * @brief Đọc cảm biến và nội suy tuyến tính giá trị ADC sang phần trăm độ ẩm đất (0.0% - 100.0%).
 *
 * @details
 *  Công thức nội suy tuyến tính chuẩn:
 *   - Trường hợp thông thường của LM393 (`_dryValue > _wetValue`, khô -> Raw cao, ướt -> Raw thấp):
 *       percentage = ((_dryValue - currentRaw) / (_dryValue - _wetValue)) * 100
 *   - Trường hợp cảm biến đảo chiều (`_dryValue < _wetValue`, ướt -> Raw cao):
 *       percentage = ((currentRaw - _dryValue) / (_wetValue - _dryValue)) * 100
 *  Cuối cùng kẹp kết quả (clamping) về đoạn `[0.0f, 100.0f]` phòng khi đất khô hơn
 *  mốc hiệu chuẩn hoặc nước có độ dẫn điện cao hơn mốc ướt.
 *
 * @return float Độ ẩm đất tính theo phần trăm từ `0.0f` đến `100.0f`.
 */
float LM393SoilSensor::readPercentage()
{
    // Kiểm tra bảo vệ: nếu mốc khô bằng mốc ướt thì mẫu số bằng 0 -> trả về 0.0f để tránh lỗi chia cho 0.
    if (_dryValue == _wetValue) {
        return 0.0f; // Tránh chia cho 0
    }

    // Lấy giá trị ADC thô đã được lọc nhiễu trung bình.
    int currentRaw = readRaw();
    // Khởi tạo biến lưu kết quả phần trăm độ ẩm.
    float percentage = 0.0f;

    /*
     * Đối với module LM393 đo độ ẩm đất:
     * - Khi khô (trong không khí): Điện trở lớn -> Điện áp cao -> Giá trị Raw cao (_dryValue > _wetValue)
     * - Khi ướt (nhúng nước): Điện trở nhỏ -> Điện áp thấp -> Giá trị Raw thấp
     *
     * Nếu dùng cảm biến đảo chiều (khi ướt Raw lại cao hơn), code vẫn tự động tính đúng:
     */
    if (_dryValue > _wetValue) {
        // Bắt buộc ép kiểu tử số và mẫu số sang `(float)` TRƯỚC khi chia,
        // vì trong C/C++ hai số `int` chia nhau sẽ bị cắt bỏ phần thập phân (ra 0)!
        percentage = ((float)(_dryValue - currentRaw) / (float)(_dryValue - _wetValue)) * 100.0f;
    } else {
        // Nhánh cho cảm biến có đặc tính thuận chiều (độ ẩm tăng -> giá trị ADC tăng).
        percentage = ((float)(currentRaw - _dryValue) / (float)(_wetValue - _dryValue)) * 100.0f;
    }

    // Kẹp giới hạn (Clamping) kết quả trong khoảng hợp lệ 0.0% đến 100.0%:
    // - Nếu Raw vượt quá ngưỡng khô -> percentage có thể âm -> ép về 0.0f.
    // - Nếu Raw vượt quá ngưỡng ướt -> percentage có thể > 100 -> ép về 100.0f.
    if (percentage < 0.0f) {
        percentage = 0.0f;
    } else if (percentage > 100.0f) {
        percentage = 100.0f;
    }

    // Trả về độ ẩm đất cuối cùng (%).
    return percentage;
}

/**
 * @brief Cập nhật lại hai mốc hiệu chuẩn khô (0%) và ướt (100%).
 * @param dryValue Giá trị ADC mốc khô mới.
 * @param wetValue Giá trị ADC mốc ướt mới.
 */
void LM393SoilSensor::setCalibration(int dryValue, int wetValue)
{
    _dryValue = dryValue;
    _wetValue = wetValue;
}

/**
 * @brief Cập nhật số lần lấy mẫu trung bình để điều chỉnh mức độ lọc nhiễu.
 * @param sampleCount Số mẫu mới (nếu truyền `0` sẽ tự động gán về `1` để tránh chia cho 0).
 */
void LM393SoilSensor::setSampleCount(uint8_t sampleCount)
{
    // Dùng toán tử ba ngôi để đảm bảo `_sampleCount` luôn >= 1.
    _sampleCount = (sampleCount > 0) ? sampleCount : 1;
}

/* ============================================================================
 *                 PHẦN 2: TRIỂN KHAI GIAO DIỆN THUẦN C (C API)
 * ----------------------------------------------------------------------------
 * Triển khai độc lập bằng các hàm thuần C (bọc trong `extern "C"`) dành cho
 * những dự án C không sử dụng đối tượng C++.
 * ============================================================================
 */

extern "C" {

/**
 * @brief Khởi tạo struct cảm biến LM393 và cấu hình chân ADC ở chế độ ngõ vào (phiên bản C).
 * @param sensor     Con trỏ tới struct `lm393_soil_c_t`.
 * @param analog_pin Số chân ADC nối chân AO.
 * @param dry_val    Giá trị ADC mốc khô (0%).
 * @param wet_val    Giá trị ADC mốc ướt (100%).
 * @param samples    Số lần lấy mẫu trung bình (nếu truyền 0 sẽ mặc định lấy 10 mẫu).
 */
void lm393_soil_c_init(lm393_soil_c_t *sensor, uint8_t analog_pin, int dry_val, int wet_val, uint8_t samples)
{
    // Kiểm tra con trỏ NULL để tránh lỗi truy cập bộ nhớ bất hợp lệ.
    if (sensor == NULL) return;
    // Gán đầy đủ các thông số cấu hình vào struct.
    sensor->pin = analog_pin;
    sensor->dry_value = dry_val;
    sensor->wet_value = wet_val;
    // Nếu `samples > 0` thì dùng `samples`, ngược lại dùng giá trị mặc định an toàn là 10.
    sensor->sample_count = (samples > 0) ? samples : 10;
    // Cấu hình chân phần cứng ở chế độ ngõ vào tương tự.
    pinMode(analog_pin, INPUT);
}

/**
 * @brief Đọc giá trị ADC thô trung bình sau khi lọc nhiễu (phiên bản C).
 * @param sensor Con trỏ tới struct `lm393_soil_c_t`.
 * @return int   Giá trị ADC trung bình, hoặc 0 nếu `sensor` là `NULL`.
 */
int lm393_soil_c_read_raw(lm393_soil_c_t *sensor)
{
    // Chặn trường hợp con trỏ NULL.
    if (sensor == NULL) return 0;
    
    // Biến tích lũy kiểu `long` chống tràn khi cộng nhiều mẫu ADC.
    long sum = 0;
    // Lặp đọc `sensor->sample_count` lần, mỗi lần nghỉ 2ms để ổn định điện áp ADC.
    for (uint8_t i = 0; i < sensor->sample_count; i++) {
        sum += analogRead(sensor->pin);
        delay(2);
    }
    // Tính trung bình cộng và trả về kiểu `int`.
    return (int)(sum / sensor->sample_count);
}

/**
 * @brief Đọc độ ẩm đất quy đổi sang phần trăm 0.0% - 100.0% (phiên bản C).
 * @param sensor Con trỏ tới struct `lm393_soil_c_t`.
 * @return float Độ ẩm đất (%), hoặc `0.0f` nếu `sensor` NULL hoặc `dry_value == wet_value`.
 */
float lm393_soil_c_read_percentage(lm393_soil_c_t *sensor)
{
    // Bảo vệ con trỏ NULL và bảo vệ chia cho 0 khi hai ngưỡng hiệu chuẩn trùng nhau.
    if (sensor == NULL || sensor->dry_value == sensor->wet_value) return 0.0f;

    // Đọc giá trị ADC trung bình hiện tại.
    int current = lm393_soil_c_read_raw(sensor);
    float pct = 0.0f;

    // Nội suy tuyến tính sang phần trăm (hỗ trợ cả chiều nghịch LM393 lẫn chiều thuận).
    if (sensor->dry_value > sensor->wet_value) {
        pct = ((float)(sensor->dry_value - current) / (float)(sensor->dry_value - sensor->wet_value)) * 100.0f;
    } else {
        pct = ((float)(current - sensor->dry_value) / (float)(sensor->wet_value - sensor->dry_value)) * 100.0f;
    }

    // Kẹp kết quả trong đoạn hợp lệ [0.0f, 100.0f].
    if (pct < 0.0f) pct = 0.0f;
    if (pct > 100.0f) pct = 100.0f;

    return pct;
}

/**
 * @brief Cập nhật ngưỡng hiệu chuẩn khô/ướt mới cho struct cảm biến (phiên bản C).
 * @param sensor  Con trỏ tới struct `lm393_soil_c_t`.
 * @param dry_val Giá trị ADC mốc khô mới (0%).
 * @param wet_val Giá trị ADC mốc ướt mới (100%).
 */
void lm393_soil_c_set_calibration(lm393_soil_c_t *sensor, int dry_val, int wet_val)
{
    // Kiểm tra con trỏ hợp lệ trước khi ghi giá trị mới.
    if (sensor == NULL) return;
    sensor->dry_value = dry_val;
    sensor->wet_value = wet_val;
}

}
