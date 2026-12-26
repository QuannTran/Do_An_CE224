/**
 * ============================================================================
 * @file    dht22_sensor.cpp
 * @brief   Triển khai chi tiết giao thức giao tiếp 1 dây (1-Wire) để đọc cảm
 *          biến nhiệt độ & độ ẩm không khí DHT22 (AM2302) cho hệ thống CE224.
 *
 * @details
 *  - Vai trò trong hệ thống CE224:
 *      Cài đặt toàn bộ thuật toán bit-banging đo độ rộng xung theo micro-giây
 *      (us) để giao tiếp trực tiếp với cảm biến DHT22 mà không cần thư viện
 *      ngoài. Bao gồm gửi xung Start, kiểm tra phản hồi bắt tay, giải mã 40 bit
 *      dữ liệu, kiểm tra checksum 8-bit và quy đổi ra nhiệt độ (°C) / độ ẩm (%RH).
 *  - Đầu vào (Input):
 *      + Chân GPIO Digital nối dây Data của DHT22 (truyền vào qua Constructor).
 *      + Tín hiệu xung điện áp HIGH/LOW trên chân Data do cảm biến phát ra.
 *  - Đầu ra (Output):
 *      + Giá trị `_temperature` (°C) và `_humidity` (%RH) lưu trong đối tượng.
 *      + Mã trạng thái `dht_status_t` báo thành công hoặc nguyên nhân lỗi.
 *  - Liên kết với các file khác:
 *      + Triển khai các khai báo trong `dht22_sensor.h`.
 *      + Được gọi định kỳ mỗi 2 giây trong `loop()` của `ESP_SIDE.ino`.
 * ============================================================================
 */

// Nạp file header tương ứng để trình biên dịch đối chiếu đúng chữ ký lớp/hàm.
#include "dht22_sensor.h"

/* ============================================================================
 *                    PHẦN 1: TRIỂN KHAI LỚP C++ (DHT22Sensor)
 * ============================================================================
 */

/**
 * @brief Hàm tạo (Constructor) của lớp `DHT22Sensor`.
 *
 * @details
 *  Sử dụng danh sách khởi tạo thành viên (Member Initializer List - phần sau
 *  dấu `:`) để gán giá trị ban đầu cho các biến thành viên ngay lúc đối tượng
 *  được tạo ra trong bộ nhớ:
 *   - `_pin`: lưu số chân GPIO kết nối dây Data của cảm biến.
 *   - `_temperature`, `_humidity`: khởi tạo bằng `NAN` (Not-a-Number) để đánh
 *     dấu rằng chưa có dữ liệu đo hợp lệ nào.
 *   - `_lastReadTime`: đặt tạm về 0 (sẽ cập nhật lại trong `begin()`).
 *   - `_lastStatus`: đặt mặc định là `DHT_ERR_TIMEOUT` vì chưa đọc thành công.
 *
 * @param pin Số chân GPIO nối với chân Data của cảm biến DHT22.
 */
DHT22Sensor::DHT22Sensor(uint8_t pin)
    : _pin(pin), _temperature(NAN), _humidity(NAN), _lastReadTime(0), _lastStatus(DHT_ERR_TIMEOUT)
{
}

/**
 * @brief Cấu hình phần cứng ban đầu cho chân giao tiếp DHT22.
 *
 * @details
 *  Gọi một lần trong `setup()` của `ESP_SIDE.ino`. Đặt chân Data ở trạng thái
 *  nghỉ mức cao (pull-up) theo chuẩn giao thức DHT22 và lùi mốc thời gian đọc
 *  gần nhất về 3 giây trước để lần gọi `read()` đầu tiên chạy được ngay lập tức.
 */
void DHT22Sensor::begin()
{
    // Cấu hình chân GPIO làm ngõ vào có điện trở kéo lên nguồn (INPUT_PULLUP):
    // khi không có truyền nhận, đường dây Data của DHT22 luôn ở mức nghỉ HIGH.
    pinMode(_pin, INPUT_PULLUP);

    // Gán mốc thời gian đọc trước đó lùi lại 3000ms (3 giây) so với hiện tại.
    // Lưu ý toán học số nguyên không dấu (uint32_t): ngay cả khi `millis() < 3000`
    // làm phép trừ bị tràn vòng (underflow thành số rất lớn), thì ở hàm `read()`,
    // phép tính `now - _lastReadTime` vẫn quay vòng lại ra đúng giá trị >= 3000ms,
    // đảm bảo lần đọc đầu tiên sau khi khởi động không bị báo `DHT_ERR_TOO_FAST`.
    _lastReadTime = millis() - 3000; // Cho phép đọc ngay lần đầu tiên
}

/**
 * @brief Chờ cho đến khi chân GPIO thoát khỏi mức logic `level` và trả về thời gian tồn tại của xung.
 *
 * @details
 *  Giao thức 1 dây của DHT22 mã hóa dữ liệu bằng độ rộng xung mức HIGH/LOW
 *  tính bằng micro-giây (us). Hàm này lặp đọc liên tục chân `_pin` chừng nào
 *  chân vẫn còn ở mức `level`, đồng thời canh chừng thời gian tối đa
 *  `timeoutMicros` để tránh bị treo vô hạn (infinite loop) nếu đứt dây cảm biến.
 *
 * @param level         Mức logic cần đo độ rộng (`HIGH` = 1 hoặc `LOW` = 0).
 * @param timeoutMicros Ngưỡng thời gian chờ tối đa (micro-giây).
 * @return uint32_t     Độ rộng xung đo được (us), hoặc `0xFFFFFFFF` nếu hết thời gian chờ (timeout).
 */
uint32_t DHT22Sensor::waitForPulse(uint8_t level, uint32_t timeoutMicros)
{
    // Ghi lại mốc thời điểm bắt đầu đo bằng hàm `micros()` (độ phân giải 1 micro-giây).
    uint32_t start = micros();

    // Lặp liên tục (busy-wait) trong khi điện áp trên chân `_pin` vẫn giữ nguyên mức `level`.
    while (digitalRead(_pin) == level) {
        // Tính thời gian đã trôi qua (`micros() - start`). Nếu vượt quá `timeoutMicros`,
        // cảm biến không đổi trạng thái như kỳ vọng -> thoát ngay và báo lỗi timeout.
        if ((micros() - start) > timeoutMicros) {
            // Trả về mã đặc biệt `0xFFFFFFFF` (giá trị lớn nhất của uint32_t) làm cờ báo lỗi Timeout.
            return 0xFFFFFFFF; // Hết thời gian chờ (Timeout)
        }
    }

    // Chân đã chuyển sang mức logic ngược lại -> trả về tổng thời gian xung kéo dài (micro-giây).
    return micros() - start;
}

/**
 * @brief Thực hiện đầy đủ 6 bước giao tiếp để đọc nhiệt độ và độ ẩm từ DHT22.
 *
 * @details
 *  Trình tự chuẩn theo Datasheet DHT22 (AM2302):
 *   - Bước 0: Kiểm tra chu kỳ lấy mẫu tối thiểu 2 giây (0.5 Hz).
 *   - Bước 1: MCU phát tín hiệu Start (kéo LOW 5ms -> kéo HIGH 30us -> thả về INPUT_PULLUP).
 *   - Bước 2: Khóa ngắt (`noInterrupts()`) và chờ chuỗi bắt tay phản hồi từ DHT22
 *             (LOW ~80us tiếp theo là HIGH ~80us).
 *   - Bước 3: Đọc liên tiếp 40 bit dữ liệu (5 byte). Mỗi bit mở đầu bằng LOW ~50us,
 *             sau đó là HIGH (~26-28us ứng với bit 0; ~70us ứng với bit 1).
 *   - Bước 4: Mở lại ngắt (`interrupts()`) và đối chiếu byte thứ 5 (Checksum) với
 *             8 bit thấp của tổng 4 byte đầu.
 *   - Bước 5: Ghép `data[0]` và `data[1]` thành độ ẩm 16-bit rồi nhân 0.1.
 *   - Bước 6: Ghép `data[2]` (bỏ bit dấu) và `data[3]` thành nhiệt độ 16-bit,
 *             nhân 0.1 và đảo dấu nếu bit cao nhất (bit 7) của `data[2]` bằng 1.
 *
 * @param forceRead `true` để bỏ qua bước kiểm tra giãn cách 2 giây; `false` để tuân thủ chuẩn 2 giây.
 * @return dht_status_t `DHT_OK` nếu thành công, hoặc mã lỗi tương ứng.
 */
dht_status_t DHT22Sensor::read(bool forceRead)
{
    // Lấy mốc thời gian hiện tại (tính bằng mili-giây kể từ lúc ESP32 khởi động).
    uint32_t now = millis();

    // Cảm biến DHT22 chỉ có thể lấy mẫu tối đa 1 lần mỗi 2 giây (tần số 0.5 Hz).
    // Nếu không ép đọc (`!forceRead`) và khoảng thời gian từ lần đọc trước < 2000ms,
    // trả về cảnh báo ngay mà không giao tiếp lại (giữ nguyên nhiệt độ/độ ẩm cũ).
    if (!forceRead && (now - _lastReadTime < 2000)) {
        return DHT_ERR_TOO_FAST;
    }
    // Cập nhật mốc thời gian của lần đọc mới này.
    _lastReadTime = now;

    // Khai báo mảng 5 byte (5 * 8 = 40 bit) và xóa sạch về 0 để hứng toàn bộ khung truyền DHT22:
    //   data[0]: Byte cao của độ ẩm (Humidity High)
    //   data[1]: Byte thấp của độ ẩm (Humidity Low)
    //   data[2]: Byte cao của nhiệt độ (Temperature High, bit 7 là bit dấu âm)
    //   data[3]: Byte thấp của nhiệt độ (Temperature Low)
    //   data[4]: Mã kiểm tra toàn vẹn dữ liệu (Checksum)
    uint8_t data[5] = {0, 0, 0, 0, 0};

    // ------------------------------------------------------------------------
    // 1. Gửi tín hiệu Start tới cảm biến (MCU chủ động đánh thức DHT22)
    // ------------------------------------------------------------------------
    // Chuyển chân Data sang chế độ ngõ ra (OUTPUT) để ESP32 chủ động điều khiển mức áp.
    pinMode(_pin, OUTPUT);
    // Kéo đường dây Data xuống mức LOW (0V) để báo hiệu bắt đầu yêu cầu đọc.
    digitalWrite(_pin, LOW);
    // Giữ mức LOW trong 5ms (Datasheet yêu cầu tối thiểu 1ms, giữ 5ms giúp cảm biến nhận chắc chắn).
    delay(5); // Kéo xuống LOW ít nhất 1-10ms (chuẩn 5ms rất ổn định trên mọi MCU)

    // Kéo đường dây Data lên mức HIGH (3.3V) để kết thúc xung Start.
    digitalWrite(_pin, HIGH);
    // Giữ mức HIGH khoảng 30 micro-giây trước khi nhường quyền điều khiển dây cho DHT22.
    delayMicroseconds(30);

    // Chuyển chân Data về chế độ ngõ vào có kéo lên (INPUT_PULLUP) để lắng nghe DHT22 phản hồi.
    pinMode(_pin, INPUT_PULLUP);

    // Bắt đầu phần đo thời gian chính xác cao (đơn vị micro-giây):
    // Khóa tạm thời toàn bộ ngắt CPU (`noInterrupts()`) để Wi-Fi/FreeRTOS/Timer
    // không chen ngang làm sai lệch thời gian đo độ rộng xung.
    // LƯU Ý CỰC QUAN TRỌNG: Mọi nhánh `return` phía dưới đều PHẢI gọi lại `interrupts()`!
    noInterrupts();

    // ------------------------------------------------------------------------
    // 2. Chờ cảm biến phản hồi bắt tay (DHT kéo LOW ~80us rồi kéo HIGH ~80us)
    // ------------------------------------------------------------------------
    // Bước 2a: Đợi đường dây hạ từ HIGH xuống LOW (dấu hiệu DHT22 bắt đầu trả lời).
    // Cho phép chờ tối đa 100us; nếu quá hạn nghĩa là cảm biến không phản hồi.
    if (waitForPulse(HIGH, 100) == 0xFFFFFFFF) {
        interrupts(); // Mở lại ngắt trước khi thoát lỗi
        _lastStatus = DHT_ERR_TIMEOUT;
        return DHT_ERR_TIMEOUT;
    }
    // Bước 2b: Đo pha LOW ~80us của tín hiệu bắt tay (cho biên an toàn timeout = 120us).
    if (waitForPulse(LOW, 120) == 0xFFFFFFFF) {
        interrupts(); // Mở lại ngắt trước khi thoát lỗi
        _lastStatus = DHT_ERR_TIMEOUT;
        return DHT_ERR_TIMEOUT;
    }
    // Bước 2c: Đo pha HIGH ~80us của tín hiệu bắt tay (cho biên an toàn timeout = 120us).
    if (waitForPulse(HIGH, 120) == 0xFFFFFFFF) {
        interrupts(); // Mở lại ngắt trước khi thoát lỗi
        _lastStatus = DHT_ERR_TIMEOUT;
        return DHT_ERR_TIMEOUT;
    }

    // ------------------------------------------------------------------------
    // 3. Đọc lần lượt 40 bit dữ liệu (tương ứng 5 byte, truyền bit cao MSB trước)
    // ------------------------------------------------------------------------
    for (int i = 0; i < 40; i++) {
        // Mỗi bit đều mở đầu bằng một xung LOW kéo dài ~50us (timeout an toàn 80us).
        if (waitForPulse(LOW, 80) == 0xFFFFFFFF) {
            interrupts(); // Mở lại ngắt trước khi thoát lỗi
            _lastStatus = DHT_ERR_TIMEOUT;
            return DHT_ERR_TIMEOUT;
        }

        // Đo độ rộng xung HIGH ngay sau đó để phân biệt giá trị bit là 0 hay 1:
        //  - Xung HIGH ngắn (~26 - 28us) -> Bit 0
        //  - Xung HIGH dài  (~70us)      -> Bit 1
        uint32_t highDuration = waitForPulse(HIGH, 120);
        if (highDuration == 0xFFFFFFFF) {
            interrupts(); // Mở lại ngắt trước khi thoát lỗi
            _lastStatus = DHT_ERR_TIMEOUT;
            return DHT_ERR_TIMEOUT;
        }

        // Chọn ngưỡng phân tách ở giữa là 40us:
        // Nếu xung HIGH dài hơn 40us -> đây là bit 1, ta cần bật bit tương ứng trong mảng `data`.
        // (Nếu <= 40us là bit 0 -> không cần làm gì vì ban đầu mảng `data` đã khởi tạo toàn số 0).
        if (highDuration > 40) {
            // Giải thích phép toán định vị byte và dịch bit (MSB first):
            //  - `i / 8`: xác định bit thứ `i` nằm ở byte nào (0..4). VD: i=0..7 -> data[0]; i=8..15 -> data[1].
            //  - `i % 8`: vị trí bit tính từ trái sang phải trong byte đó (0..7).
            //  - `7 - (i % 8)`: đổi sang vị trí bit chuẩn từ phải sang trái (7..0), vì DHT22 gửi bit cao nhất trước.
            //  - `1 << (7 - (i % 8))`: tạo mặt nạ (bitmask) chỉ có 1 bit bằng 1 tại đúng vị trí cần ghi.
            //  - `|=`: phép OR bit để bật bit đó lên 1 mà không làm ảnh hưởng các bit đã ghi trước đó.
            //  Ví dụ: i = 0 -> data[0] |= (1 << 7) = 0b10000000; i = 7 -> data[0] |= (1 << 0) = 0b00000001.
            data[i / 8] |= (1 << (7 - (i % 8)));
        }
    }

    // Hoàn tất đọc trọn vẹn 40 bit -> lập tức mở lại toàn bộ ngắt CPU để Wi-Fi/FreeRTOS hoạt động bình thường.
    interrupts();

    // ------------------------------------------------------------------------
    // 4. Kiểm tra mã Checksum (đảm bảo dữ liệu không bị nhiễu điện từ)
    // ------------------------------------------------------------------------
    // Theo Datasheet DHT22, byte thứ 5 (`data[4]`) phải bằng 8 bit thấp của tổng 4 byte đầu.
    // Phép `& 0xFF` (AND với 0b11111111) dùng để lấy đúng 8 bit cuối (tương đương chia lấy dư cho 256).
    uint8_t checksum = (data[0] + data[1] + data[2] + data[3]) & 0xFF;
    // Nếu mã kiểm tra tính được khác với `data[4]` nhận từ cảm biến -> loại bỏ dữ liệu rác.
    if (data[4] != checksum) {
        _lastStatus = DHT_ERR_CHECKSUM;
        return DHT_ERR_CHECKSUM;
    }

    // ------------------------------------------------------------------------
    // 5. Giải mã độ ẩm không khí (16-bit Big-Endian: data[0] là byte cao, data[1] là byte thấp)
    // ------------------------------------------------------------------------
    // Ép kiểu `data[0]` lên `uint16_t` rồi dịch trái 8 bit (`<< 8`) để đưa vào byte cao (bit 15..8),
    // sau đó dùng phép OR bit (`|`) ghép `data[1]` vào byte thấp (bit 7..0).
    uint16_t rawHumidity = ((uint16_t)data[0] << 8) | data[1];
    // Độ phân giải của DHT22 là 0.1 %RH (VD: rawHumidity = 654 -> độ ẩm là 65.4%).
    _humidity = (float)rawHumidity * 0.1f;

    // ------------------------------------------------------------------------
    // 6. Giải mã nhiệt độ (16-bit: data[2] & data[3], trong đó bit 7 của data[2] là bit dấu âm)
    // ------------------------------------------------------------------------
    // Phép `& 0x7F` (0b01111111) dùng để xóa bit cao nhất (bit dấu âm), chỉ giữ lại 7 bit độ lớn
    // của `data[2]`, rồi dịch trái 8 bit và ghép với `data[3]` tạo thành giá trị độ lớn nhiệt độ.
    uint16_t rawTemp = (((uint16_t)data[2] & 0x7F) << 8) | data[3];
    // Quy đổi độ phân giải 0.1 °C (VD: rawTemp = 285 -> nhiệt độ là 28.5°C).
    float temp = (float)rawTemp * 0.1f;
    // Kiểm tra bit dấu (bit 7 của `data[2]`) bằng mặt nạ `0x80` (0b10000000):
    // Nếu khác 0 nghĩa là nhiệt độ môi trường đang dưới 0°C -> đảo dấu thành số âm.
    if (data[2] & 0x80) {
        temp = -temp; // Nhiệt độ âm dưới 0°C
    }
    // Lưu kết quả nhiệt độ hợp lệ vào thuộc tính của đối tượng.
    _temperature = temp;

    // Đánh dấu lần đọc thành công và trả về `DHT_OK`.
    _lastStatus = DHT_OK;
    return DHT_OK;
}

/**
 * @brief Trả về giá trị nhiệt độ (°C) đã đọc được gần nhất.
 * @return float Nhiệt độ (°C), hoặc `NAN` nếu chưa từng đọc thành công.
 */
float DHT22Sensor::getTemperature()
{
    return _temperature;
}

/**
 * @brief Trả về giá trị độ ẩm không khí (%RH) đã đọc được gần nhất.
 * @return float Độ ẩm (%RH), hoặc `NAN` nếu chưa từng đọc thành công.
 */
float DHT22Sensor::getHumidity()
{
    return _humidity;
}

/**
 * @brief Chuyển đổi mã trạng thái enum `dht_status_t` thành chuỗi mô tả dễ hiểu.
 * @param status Mã trạng thái trả về từ hàm `read()`.
 * @return const char* Con trỏ tới chuỗi mô tả trạng thái bằng tiếng Việt.
 */
const char* DHT22Sensor::getStatusString(dht_status_t status)
{
    // Dùng cấu trúc rẽ nhánh `switch` để ánh xạ từng mã lỗi sang thông báo tương ứng.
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
            // Nhánh dự phòng bắt buộc trong chuẩn nhúng an toàn khi gặp giá trị enum ngoài dự kiến.
            return "Lỗi không xác định";
    }
}

/* ============================================================================
 *                    PHẦN 2: TRIỂN KHAI GIAO DIỆN THUẦN C (WRAPPER)
 * ----------------------------------------------------------------------------
 * Bọc lớp C++ `DHT22Sensor` bên trong các hàm mang liên kết `extern "C"` để
 * những file mã nguồn thuần C (`.c`) vẫn có thể gọi đọc DHT22 mà không bị lỗi
 * liên kết tên hàm (Name Mangling).
 * ============================================================================
 */

extern "C" {

/**
 * @brief Khởi tạo struct cảm biến DHT22 và cấu hình chân GPIO (phiên bản C).
 * @param sensor Con trỏ tới struct `dht22_c_t` của người dùng.
 * @param pin    Số chân GPIO nối dây Data của cảm biến DHT22.
 */
void dht22_c_init(dht22_c_t *sensor, uint8_t pin)
{
    // Bảo vệ chống truy cập con trỏ rỗng (NULL pointer dereference) gây crash ESP32.
    if (sensor == NULL) return;
    // Lưu thông tin chân GPIO và đặt giá trị ban đầu cho các trường trong struct.
    sensor->pin = pin;
    sensor->temperature = NAN;
    sensor->humidity = NAN;
    // Lùi mốc đọc gần nhất về 3 giây trước để cho phép đọc ngay lần đầu.
    sensor->last_read_time = millis() - 3000;
    sensor->last_status = DHT_ERR_TIMEOUT;
    // Cấu hình chân Data làm ngõ vào kéo lên nguồn theo chuẩn giao thức 1 dây DHT22.
    pinMode(pin, INPUT_PULLUP);
}

/**
 * @brief Đọc dữ liệu nhiệt độ & độ ẩm mới từ cảm biến DHT22 (phiên bản C).
 * @param sensor     Con trỏ tới struct `dht22_c_t` đã được khởi tạo.
 * @param force_read `true` để ép đọc ngay; `false` để đọc theo giới hạn 2 giây.
 * @return dht_status_t Mã trạng thái kết quả đọc.
 */
dht_status_t dht22_c_read(dht22_c_t *sensor, bool force_read)
{
    // Nếu con trỏ struct không hợp lệ, trả về mã lỗi timeout để tránh crash.
    if (sensor == NULL) return DHT_ERR_TIMEOUT;

    // Tạo một đối tượng tạm `DHT22Sensor` trên stack gắn với chân `sensor->pin`
    // để tái sử dụng toàn bộ thuật toán đọc xung đã viết ở phần C++.
    DHT22Sensor cppSensor(sensor->pin);
    dht_status_t status = cppSensor.read(force_read);
    
    // Lưu mã trạng thái mới nhất vào struct.
    sensor->last_status = status;
    // Chỉ ghi đè nhiệt độ và độ ẩm vào struct khi đọc thành công (`DHT_OK`),
    // nếu lỗi thì giữ lại số đo hợp lệ cũ.
    if (status == DHT_OK) {
        sensor->temperature = cppSensor.getTemperature();
        sensor->humidity = cppSensor.getHumidity();
    }
    return status;
}

/**
 * @brief Lấy giá trị nhiệt độ (°C) từ struct `dht22_c_t` (phiên bản C).
 * @param sensor Con trỏ tới struct cảm biến.
 * @return float Nhiệt độ (°C) nếu `sensor != NULL`, ngược lại trả về `NAN`.
 */
float dht22_c_get_temperature(dht22_c_t *sensor)
{
    // Toán tử ba ngôi (`điều_kiện ? đúng : sai`): kiểm tra an toàn con trỏ NULL trước khi đọc.
    return (sensor != NULL) ? sensor->temperature : NAN;
}

/**
 * @brief Lấy giá trị độ ẩm (%RH) từ struct `dht22_c_t` (phiên bản C).
 * @param sensor Con trỏ tới struct cảm biến.
 * @return float Độ ẩm (%RH) nếu `sensor != NULL`, ngược lại trả về `NAN`.
 */
float dht22_c_get_humidity(dht22_c_t *sensor)
{
    // Kiểm tra an toàn con trỏ NULL trước khi truy xuất `sensor->humidity`.
    return (sensor != NULL) ? sensor->humidity : NAN;
}

/**
 * @brief Chuyển mã trạng thái sang chuỗi mô tả tiếng Việt (phiên bản C).
 * @param status Mã trạng thái `dht_status_t`.
 * @return const char* Chuỗi mô tả trạng thái.
 */
const char* dht22_c_get_status_string(dht_status_t status)
{
    // Chuyển tiếp lời gọi sang hàm tĩnh `DHT22Sensor::getStatusString` để tránh trùng lặp code.
    return DHT22Sensor::getStatusString(status);
}

}
