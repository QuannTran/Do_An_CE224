/*
 * ============================================================================
 * TỆP: ce224_hmac.h
 * VAI TRÒ: Giao diện (Header) cho thư viện băm mật mã SHA-256 (chuẩn FIPS 180-4)
 *          và mã xác thực thông điệp HMAC-SHA256 (chuẩn FIPS 198-1 / RFC 4231)
 *          thuần ISO C11, 100% Zero-Allocation.
 *
 * INPUT / OUTPUT:
 *   - Input : Khóa bí mật dùng chung (PSK — Pre-Shared Key), dữ liệu thông điệp
 *             (hoặc các trường telemetry từ ESP32) và chữ ký hex cần xác thực.
 *   - Output: Mã băm 32 byte nhị phân, chuỗi hex 64 ký tự hoặc kết quả kiểm
 *             chứng đúng/sai (bool) theo thời gian hằng (constant-time).
 *
 * QUAN HỆ VỚI CÁC TỆP KHÁC:
 *   - Được cài đặt chi tiết trong ce224_hmac.c.
 *   - Được gọi bởi server_tcp.c (trong handle_esp_json_frame) để xác thực các
 *     gói JSON telemetry từ ESP32 trên mạng LAN (ngăn giả mạo cảm biến/bơm).
 *   - Được kiểm chứng khớp vector chuẩn RFC 4231 trong test_tcp_unit.c.
 *
 * LƯU Ý NHÚNG & BẢO MẬT:
 *   - Không kéo phụ thuộc thư viện nặng bên ngoài (như OpenSSL hay mbedTLS)
 *     giúp file thực thi siêu gọn và biên dịch chéo ARM64/Windows cực dễ.
 *   - Không dùng malloc/free: mọi bộ đệm đều cấp phát trên stack với kích thước
 *     cố định nhỏ, và tự xóa khóa trung gian sau khi tính xong HMAC.
 *   - Cung cấp hàm so sánh constant-time (ce224_ct_hex_equal) chống tấn công
 *     kênh kề thời gian (Timing Side-Channel Attack).
 * ============================================================================
 */
#ifndef CE224_HMAC_H
#define CE224_HMAC_H

/* <stddef.h>: Cung cấp kiểu kích thước size_t */
#include <stddef.h>
/* <stdint.h>: Cung cấp uint8_t, int64_t... độ rộng cố định chuẩn C11 */
#include <stdint.h>
/* <stdbool.h>: Cung cấp kiểu trả về bool (true/false) */
#include <stdbool.h>

/* Tương thích khi include từ mã nguồn C++ */
#ifdef __cplusplus
extern "C" {
#endif

/* --------------------------------------------------------------------------
 * HẰNG SỐ KÍCH THƯỚC ĐẦU RA SHA-256 / HMAC-SHA256
 * Mục đích: Định nghĩa cố định độ dài mã băm dạng byte và dạng chuỗi thập lục phân.
 * -------------------------------------------------------------------------- */
#define CE224_SHA256_DIGEST_LEN  32U /* Độ dài mã băm SHA-256: 256 bit / 8 = đúng 32 byte nhị phân */
#define CE224_SHA256_HEX_LEN     64U /* Độ dài chuỗi hex biểu diễn 32 byte (mỗi byte = 2 ký tự '0'-'9','a'-'f') */

/* --------------------------------------------------------------------------
 * HÀM: ce224_sha256
 * Mục đích: Tính hàm băm mật mã một chiều SHA-256 (FIPS 180-4) cho mảng byte bất kỳ.
 * Tham số:
 *   - data: Con trỏ tới dữ liệu đầu vào (có thể NULL khi len == 0).
 *   - len : Số byte dữ liệu đầu vào.
 *   - out : Mảng đầu ra tối thiểu 32 byte nhận kết quả mã băm (Big-Endian).
 * Trả về: Không có (kết quả ghi trực tiếp vào out).
 * Lưu ý: Zero-alloc, mọi trạng thái trung gian nằm trên stack.
 * -------------------------------------------------------------------------- */
void ce224_sha256(const uint8_t *data, size_t len, uint8_t out[CE224_SHA256_DIGEST_LEN]);

/* --------------------------------------------------------------------------
 * HÀM: ce224_hmac_sha256
 * Mục đích: Tính mã xác thực thông điệp HMAC-SHA256 theo công thức FIPS 198-1:
 *           HMAC(K, m) = SHA256((K' XOR opad) || SHA256((K' XOR ipad) || m)).
 * Tham số:
 *   - key    : Con trỏ tới khóa bí mật PSK.
 *   - key_len: Độ dài khóa tính theo byte (nếu > 64 B sẽ tự động băm rút gọn về 32 B).
 *   - msg    : Con trỏ tới nội dung thông điệp cần ký.
 *   - msg_len: Độ dài thông điệp tính theo byte.
 *   - out    : Mảng đầu ra 32 byte nhận chữ ký HMAC-SHA256.
 * Trả về: Không có (kết quả ghi trực tiếp vào out).
 * Lưu ý bảo mật: Zero-alloc; tự động xóa sạch các vùng nhớ chứa khóa trên stack
 *                trước khi thoát hàm.
 * -------------------------------------------------------------------------- */
void ce224_hmac_sha256(const uint8_t *key, size_t key_len,
                       const uint8_t *msg, size_t msg_len,
                       uint8_t out[CE224_SHA256_DIGEST_LEN]);

/* --------------------------------------------------------------------------
 * HÀM: ce224_bytes_to_hex
 * Mục đích: Chuyển đổi mảng byte nhị phân sang chuỗi ký tự hex chữ thường
 *           kết thúc bằng ký tự '\0' (VD: 0x0A -> "0a").
 * Tham số:
 *   - in     : Mảng byte nguồn.
 *   - len    : Số byte cần chuyển đổi.
 *   - out_hex: Bộ đệm chuỗi đích.
 *   - out_cap: Sức chứa bộ đệm đích (phải >= len * 2 + 1 để đủ chỗ cho '\0').
 * Trả về: Không có. Nếu bộ đệm quá nhỏ hoặc in == NULL sẽ ghi chuỗi rỗng "".
 * -------------------------------------------------------------------------- */
void ce224_bytes_to_hex(const uint8_t *in, size_t len, char *out_hex, size_t out_cap);

/* --------------------------------------------------------------------------
 * HÀM: ce224_ct_hex_equal
 * Mục đích: So sánh hai chuỗi hex (không phân biệt chữ hoa/thường) trong
 *           THỜI GIAN HẰNG (constant-time) để chống tấn công timing side-channel.
 *           Khác với strcmp()/memcmp() dừng ngay ở byte sai đầu tiên (làm lộ
 *           vị trí ký tự đúng qua thời gian phản hồi), hàm này luôn duyệt hết
 *           đúng len ký tự bằng phép XOR + OR tích lũy.
 * Tham số:
 *   - a, b: Hai chuỗi hex cần đối chiếu (mỗi chuỗi phải có ít nhất len byte hợp lệ).
 *   - len : Số ký tự cần so sánh (thường là CE224_SHA256_HEX_LEN = 64).
 * Trả về: true nếu cả len ký tự khớp hoàn toàn (bất kể hoa/thường), ngược lại false.
 * -------------------------------------------------------------------------- */
bool ce224_ct_hex_equal(const char *a, const char *b, size_t len);

/* --------------------------------------------------------------------------
 * HÀM: ce224_verify_sensor_hmac
 * Mục đích: Dựng chuỗi chuẩn hóa (canonical string) của gói telemetry cảm biến
 *           theo đúng quy ước chung giữa ESP32 và Orange Pi:
 *             "<device>|<temp:.2f>|<hum:.2f>|<soil:.2f>|<timestamp>"
 *           rồi tính HMAC-SHA256 bằng khóa PSK và so sánh thời gian hằng với
 *           chữ ký hex gửi kèm trong gói JSON.
 * Tham số:
 *   - psk, psk_len: Khóa bí mật Pre-Shared Key và độ dài byte.
 *   - device      : Tên định danh thiết bị (nếu NULL/rỗng sẽ mặc định là "esp32").
 *   - temp        : Nhiệt độ (°C), làm tròn 2 chữ số thập phân khi ký.
 *   - hum         : Độ ẩm không khí (%), làm tròn 2 chữ số thập phân khi ký.
 *   - soil        : Độ ẩm đất (%), làm tròn 2 chữ số thập phân khi ký.
 *   - ts_val      : Dấu thời gian / số đếm chống phát lại (timestamp) từ ESP32.
 *   - provided_hex: Chuỗi chữ ký hex 64 ký tự nhận từ trường "hmac" của JSON.
 * Trả về: true nếu chữ ký hợp lệ (đúng khóa PSK & dữ liệu nguyên vẹn), ngược lại false.
 * -------------------------------------------------------------------------- */
bool ce224_verify_sensor_hmac(const uint8_t *psk, size_t psk_len,
                              const char *device, float temp, float hum, float soil,
                              int64_t ts_val, const char *provided_hex);

#ifdef __cplusplus
}
#endif

#endif /* CE224_HMAC_H */
