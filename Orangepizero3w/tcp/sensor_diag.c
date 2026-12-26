/*
 * ============================================================================
 * TỆP: sensor_diag.c
 * VAI TRÒ: Cài đặt thuật toán Kiểm định tính hợp lệ vật lý cảm biến
 *          (Sensor Plausibility Check) và bộ phân loại biểu cảm cây.
 *
 * INPUT / OUTPUT:
 *   - Input : Con trỏ tới ce224_sensor_sample_t (nhiệt độ, độ ẩm không khí,
 *             độ ẩm đất) từ gói tin JSON của ESP32.
 *   - Output: Struct ce224_diag_result_t (trả về theo giá trị trên stack) gồm
 *             valid, fault_code, face_state và chuỗi reason[32].
 *
 * QUAN HỆ VỚI CÁC TỆP KHÁC:
 *   - Thực thi các hàm khai báo trong sensor_diag.h.
 *   - Được biên dịch và liên kết cùng server_tcp.c (Gateway trên Orange Pi)
 *     và test_tcp_unit.c (bộ unit test host-portable trên Windows/Linux).
 *
 * LƯU Ý AN TOÀN & NHÚNG (MISRA C / ZERO-ALLOC):
 *   - Không sử dụng malloc/free, không sử dụng trạng thái toàn cục.
 *   - Kiểm tra isnan()/isinf() TRƯỚC mọi phép so sánh ngưỡng vì trong chuẩn
 *     IEEE-754, mọi phép so sánh < hoặc > với NaN đều trả về false!
 *   - Các chuỗi mô tả lỗi (reason) không dấu tiếng Việt để tương thích 100%
 *     với mọi font LCD LVGL lẫn log serial UART.
 * ============================================================================
 */
#include "sensor_diag.h"

/* <math.h>: Cung cấp macro isnan() và isinf() kiểm tra số thực hỏng chuẩn IEEE-754 */
#include <math.h>
/* <stdio.h>: Cung cấp snprintf() định dạng chuỗi an toàn có giới hạn bộ đệm */
#include <stdio.h>
/* <string.h>: Cung cấp memset() xóa sạch struct kết quả trên stack trước khi dùng */
#include <string.h>

/* --------------------------------------------------------------------------
 * NHÓM HẰNG SỐ NGƯỠNG HỢP LỆ VẬT LÝ (PLAUSIBILITY THRESHOLDS)
 * Mục đích: Định nghĩa vùng làm việc khả dĩ của phần cứng cảm biến thực tế.
 *           Dữ liệu vượt các biên này chứng tỏ phần cứng hỏng, nhiễu bus 1-Wire
 *           hoặc đứt/chập dây nối ADC.
 * Lưu ý: Luôn dùng hậu tố 'f' (kiểu float) để khớp kiểu float của dữ liệu cảm
 *        biến, tránh ép kiểu ngầm lên double gây cảnh báo -Wconversion.
 * -------------------------------------------------------------------------- */
#define TEMP_MIN_VALID_C      (-10.0f) /* Ngưỡng dưới nhiệt độ môi trường hợp lệ của DHT22 (-10°C) */
#define TEMP_MAX_VALID_C       (80.0f) /* Ngưỡng trên nhiệt độ hoạt động tối đa theo datasheet DHT22 (+80°C) */
#define HUM_MIN_VALID_PCT       (0.0f) /* Ngưỡng dưới vật lý của mọi đại lượng độ ẩm phần trăm (0%) */
#define HUM_MAX_VALID_PCT     (100.0f) /* Ngưỡng trên vật lý của mọi đại lượng độ ẩm phần trăm (100%) */
#define SOIL_OPEN_LOW_PCT       (0.1f) /* Độ ẩm đất <= 0.1%: nghi cảm biến bị rút khỏi đất/tuột dây nguồn hoặc ADC = 0 */
#define SOIL_SHORT_HIGH_PCT    (99.9f) /* Độ ẩm đất >= 99.9%: nghi chập 2 chân que đo hoặc chập mạch tín hiệu về rail */

/* --------------------------------------------------------------------------
 * HÀM: ce224_compute_face_state
 * Mục đích: Ánh xạ cặp (nhiệt độ, độ ẩm đất) đã hợp lệ thành biểu cảm nhân vật
 *           hiển thị trực quan trên màn hình LCD LVGL và trang Web.
 * Tham số:
 *   - temp: Nhiệt độ môi trường (°C), đã qua bước kiểm tra hợp lệ.
 *   - soil: Độ ẩm đất (%), đã qua bước kiểm tra hợp lệ.
 * Trả về:
 *   - FACE_HOT    nếu temp > 35.0°C (ưu tiên cao nhất — cảnh báo sốc nhiệt).
 *   - FACE_SAD    nếu soil < 30.0%  (đất khô, cây cần tưới).
 *   - FACE_HAPPY  nếu soil > 60.0%  (đất đủ ẩm, điều kiện lý tưởng).
 *   - FACE_NORMAL trong khoảng còn lại (30.0% <= soil <= 60.0%).
 * Lưu ý: Hàm thuần túy, zero-alloc, thực thi tất định O(1).
 * -------------------------------------------------------------------------- */
ce224_face_state_t ce224_compute_face_state(float temp, float soil)
{
    /* Ưu tiên 1: Nhiệt độ vượt quá 35°C -> báo nóng bất kể đất đang ẩm hay khô */
    if (temp > 35.0f) {
        return FACE_HOT;
    }
    /* Ưu tiên 2: Nhiệt độ ổn nhưng độ ẩm đất tụt dưới 30% -> cây khát (mặt buồn) */
    if (soil < 30.0f) {
        return FACE_SAD;
    }
    /* Ưu tiên 3: Độ ẩm đất cao trên 60% và trời mát -> cây vui vẻ */
    if (soil > 60.0f) {
        return FACE_HAPPY;
    }
    /* Mặc định: Độ ẩm đất trong vùng trung tính [30% .. 60%] -> mặt bình thường */
    return FACE_NORMAL;
}

/* --------------------------------------------------------------------------
 * HÀM: ce224_validate_sensor
 * Mục đích: Kiểm tra tính hợp lệ vật lý (Plausibility Check) cho 1 mẫu dữ liệu
 *           gồm 3 kênh cảm biến. Áp dụng nguyên lý fail-fast: gặp điều kiện
 *           lỗi đầu tiên lập tức gán mã lỗi + mặt FACE_FAULT rồi trả về ngay.
 * Tham số:
 *   - sample: Con trỏ hằng tới struct chứa 3 giá trị đo (có thể NULL).
 * Trả về:
 *   - Struct ce224_diag_result_t chứa đầy đủ valid, fault_code, face_state, reason.
 * Lưu ý nhúng & an toàn:
 *   - Không ghi ra ngoài vùng nhớ; mọi chuỗi reason đều dùng snprintf có kiểm soát
 *     độ dài sizeof(res.reason) = 32 byte, luôn bảo đảm ký tự kết thúc '\0'.
 *   - Ép kiểu (void) trước snprintf nhằm thể hiện chủ đích bỏ qua giá trị trả về
 *     (chuỗi hằng tĩnh luôn nhỏ hơn 32 byte) theo quy tắc lập trình nhúng an toàn.
 * -------------------------------------------------------------------------- */
ce224_diag_result_t ce224_validate_sensor(const ce224_sensor_sample_t *sample)
{
    ce224_diag_result_t res;
    /* Xóa toàn bộ byte của struct kết quả (kể cả byte đệm) về 0 để tránh rò rác stack */
    memset(&res, 0, sizeof(res));

    /* Bước 1 — Phòng thủ con trỏ NULL: tránh truy cập bộ nhớ bất hợp pháp (Segfault) */
    if (!sample) {
        res.valid      = false;
        res.fault_code = CE224_FAULT_NAN_INF;
        res.face_state = FACE_FAULT;
        (void)snprintf(res.reason, sizeof(res.reason), "Null sample");
        return res;
    }

    /*
     * Bước 2 — Kiểm tra NaN (Not-a-Number) và Inf (vô cực) trên cả 3 kênh:
     * QUAN TRỌNG: Phải đặt bước này TRƯỚC các câu lệnh so sánh < / > ở dưới,
     * bởi vì theo chuẩn số thực IEEE-754, biểu thức (NAN < -10.0f) và (NAN > 80.0f)
     * ĐỀU cho kết quả false! Nếu bỏ qua bước này, dữ liệu NaN sẽ lọt qua như hợp lệ.
     */
    if (isnan(sample->temperature) || isinf(sample->temperature) ||
        isnan(sample->air_humidity) || isinf(sample->air_humidity) ||
        isnan(sample->soil_humidity) || isinf(sample->soil_humidity)) {
        res.valid      = false;
        res.fault_code = CE224_FAULT_NAN_INF;
        res.face_state = FACE_FAULT;
        (void)snprintf(res.reason, sizeof(res.reason), "LOI CAM BIEN (NaN)");
        return res;
    }

    /* Bước 3 — Kiểm tra dải nhiệt độ vật lý [-10.0 .. 80.0] °C của cảm biến DHT22 */
    if (sample->temperature < TEMP_MIN_VALID_C || sample->temperature > TEMP_MAX_VALID_C) {
        res.valid      = false;
        res.fault_code = CE224_FAULT_TEMP_RANGE;
        res.face_state = FACE_FAULT;
        (void)snprintf(res.reason, sizeof(res.reason), "LOI DHT22 (Temp)");
        return res;
    }

    /* Bước 4 — Kiểm tra dải độ ẩm không khí vật lý [0.0 .. 100.0] % của DHT22 */
    if (sample->air_humidity < HUM_MIN_VALID_PCT || sample->air_humidity > HUM_MAX_VALID_PCT) {
        res.valid      = false;
        res.fault_code = CE224_FAULT_HUM_RANGE;
        res.face_state = FACE_FAULT;
        (void)snprintf(res.reason, sizeof(res.reason), "LOI DHT22 (Hum)");
        return res;
    }

    /* Bước 5 — Kiểm tra dải phần trăm vật lý [0.0 .. 100.0] % của cảm biến độ ẩm đất */
    if (sample->soil_humidity < HUM_MIN_VALID_PCT || sample->soil_humidity > HUM_MAX_VALID_PCT) {
        res.valid      = false;
        res.fault_code = CE224_FAULT_SOIL_RANGE;
        res.face_state = FACE_FAULT;
        (void)snprintf(res.reason, sizeof(res.reason), "LOI AM DAT (Range)");
        return res;
    }

    /*
     * Bước 6 — Phát hiện sự cố dây dẫn phần cứng của cảm biến độ ẩm đất:
     *   - Giá trị <= 0.1% (gần 0 tuyệt đối): dây tín hiệu bị tuột/đứt hoặc cảm biến rút khỏi đất.
     *   - Giá trị >= 99.9% (gần 100 tuyệt đối): hai điện cực bị chập nhau hoặc chập nguồn.
     *   Đây là lớp bảo vệ an toàn cực kỳ quan trọng tránh việc bơm nước chạy mãi vì đất báo 0%.
     */
    if (sample->soil_humidity <= SOIL_OPEN_LOW_PCT || sample->soil_humidity >= SOIL_SHORT_HIGH_PCT) {
        res.valid      = false;
        res.fault_code = CE224_FAULT_SOIL_OPEN;
        res.face_state = FACE_FAULT;
        (void)snprintf(res.reason, sizeof(res.reason), "TUOT/CHAP CAM BIEN DAT");
        return res;
    }

    /* Bước 7 — Tất cả bài kiểm định đều đạt: đánh dấu hợp lệ và tính biểu cảm khuôn mặt cây */
    res.valid      = true;
    res.fault_code = CE224_FAULT_NONE;
    res.face_state = ce224_compute_face_state(sample->temperature, sample->soil_humidity);
    (void)snprintf(res.reason, sizeof(res.reason), "OK");
    return res;
}
