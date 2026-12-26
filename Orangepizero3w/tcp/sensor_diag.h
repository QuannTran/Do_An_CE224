/*
 * ============================================================================
 * TỆP: sensor_diag.h
 * VAI TRÒ: Giao diện (Header) cho module Chẩn đoán tính hợp lệ cảm biến
 *          (Sensor Plausibility Check) và Bộ phân loại biểu cảm cây (Face State).
 *
 * INPUT / OUTPUT:
 *   - Input : Mẫu đo 3 kênh cảm biến (ce224_sensor_sample_t: nhiệt độ, độ ẩm
 *             không khí, độ ẩm đất) được server_tcp.c giải mã từ JSON ESP32.
 *   - Output: Kết quả chẩn đoán (ce224_diag_result_t) gồm cờ hợp lệ (valid),
 *             mã lỗi chi tiết (fault_code), biểu cảm cây (face_state) và chuỗi
 *             lý do ngắn gọn (reason) để ghi lên SHM & hiển thị LCD / Web.
 *
 * QUAN HỆ VỚI CÁC TỆP KHÁC:
 *   - Include "ce224_ipc.h" để dùng chung các enum ce224_fault_code_t và
 *     ce224_face_state_t theo chuẩn ABI v2.
 *   - Được cài đặt chi tiết trong sensor_diag.c.
 *   - Được gọi bởi server_tcp.c (trong handle_esp_json_frame) và được kiểm
 *     thử tự động bởi test_tcp_unit.c.
 *
 * LƯU Ý KIẾN TRÚC AN TOÀN CE224 v2 (TƯ DUY IEC 61508 / ISO 26262):
 *   - Thuật toán tự động tưới (AUTO) đã được chuyển xuống firmware ESP32 để
 *     đảm bảo cây vẫn được tưới cục bộ khi mất Wi-Fi.
 *   - Orange Pi KHÔNG tự quyết định bật/tắt bơm trong chế độ AUTO; thay vào đó
 *     module này kiểm định tính hợp lệ vật lý của dữ liệu cảm biến (phát hiện
 *     NaN/Inf, vượt dải đo vật lý, hoặc tuột/chập dây cảm biến đất 0% / 100%)
 *     nhằm bật cảnh báo lỗi tức thời lên màn hình LCD & Web Flask.
 *   - Toàn bộ API là hàm thuần túy (pure function), KHÔNG dùng biến toàn cục,
 *     KHÔNG cấp phát động (zero-alloc) và an toàn đa luồng (thread-safe).
 * ============================================================================
 */
#ifndef SENSOR_DIAG_H
#define SENSOR_DIAG_H

/* Kéo theo định nghĩa ce224_fault_code_t và ce224_face_state_t dùng chung toàn hệ thống */
#include "ce224_ipc.h"
/* Kiểu bool (true/false) cho trường valid */
#include <stdbool.h>
/* Kiểu số nguyên cố định độ rộng chuẩn C11 */
#include <stdint.h>

/* Tương thích khi include từ mã nguồn C++ */
#ifdef __cplusplus
extern "C" {
#endif

/* --------------------------------------------------------------------------
 * STRUCT: ce224_sensor_sample_t
 * Mục đích: Gói gọn 3 thông số môi trường thô vừa nhận được từ một khung JSON
 *           telemetry của ESP32 để truyền vào hàm kiểm định ce224_validate_sensor().
 * -------------------------------------------------------------------------- */
typedef struct {
    float temperature;   /* Nhiệt độ không khí đo từ cảm biến DHT22 (đơn vị: °C) */
    float air_humidity;  /* Độ ẩm không khí đo từ cảm biến DHT22 (đơn vị: % RH) */
    float soil_humidity; /* Độ ẩm đất đo từ cảm biến điện dung/ADC (đơn vị: %) */
} ce224_sensor_sample_t;

/* --------------------------------------------------------------------------
 * STRUCT: ce224_diag_result_t
 * Mục đích: Kết quả chẩn đoán trả về trực tiếp theo giá trị (return-by-value
 *           trên stack, không dùng malloc) sau khi kiểm tra một mẫu cảm biến.
 * -------------------------------------------------------------------------- */
typedef struct {
    bool               valid;      /* true = cảm biến hợp lệ vật lý; false = phát hiện lỗi cần cảnh báo */
    ce224_fault_code_t fault_code; /* Mã lỗi cụ thể (CE224_FAULT_NONE nếu valid == true) */
    ce224_face_state_t face_state; /* Biểu cảm khuôn mặt cây tương ứng (FACE_FAULT nếu có lỗi) */
    char               reason[32]; /* Chuỗi mô tả ngắn kết thúc '\0', khớp kích thước status_text[32] trong SHM */
} ce224_diag_result_t;

/* --------------------------------------------------------------------------
 * HÀM: ce224_compute_face_state
 * Mục đích: Phân loại biểu cảm khuôn mặt cây trên màn hình HMI dựa vào nhiệt độ
 *           và độ ẩm đất (giả định mẫu cảm biến đã được xác nhận hợp lệ).
 * Tham số:
 *   - temp: Nhiệt độ môi trường (°C).
 *   - soil: Độ ẩm đất (%).
 * Trả về: Một trong 4 trạng thái bình thường: FACE_HOT (>35°C), FACE_SAD (<30%),
 *         FACE_HAPPY (>60%) hoặc FACE_NORMAL (30..60%).
 * Lưu ý: Hàm thuần túy (stateless), zero-alloc, độ phức tạp O(1).
 * -------------------------------------------------------------------------- */
ce224_face_state_t  ce224_compute_face_state(float temp, float soil);

/* --------------------------------------------------------------------------
 * HÀM: ce224_validate_sensor
 * Mục đích: Thực hiện kiểm định tính hợp lệ vật lý (Sensor Plausibility Check)
 *           theo chuỗi lọc fail-fast: NULL -> NaN/Inf -> biên nhiệt độ -> biên
 *           độ ẩm không khí -> biên độ ẩm đất -> tuột/chập dây cảm biến đất.
 * Tham số:
 *   - sample: Con trỏ tới mẫu dữ liệu 3 cảm biến cần kiểm tra (chỉ đọc).
 * Trả về: Struct ce224_diag_result_t chứa cờ valid, fault_code, face_state
 *         và chuỗi mô tả reason[32] sẵn sàng sao chép vào SHM.
 * Lưu ý: An toàn khi sample == NULL (trả về lỗi thay vì crash), zero-alloc.
 * -------------------------------------------------------------------------- */
ce224_diag_result_t ce224_validate_sensor(const ce224_sensor_sample_t *sample);

#ifdef __cplusplus
}
#endif

#endif /* SENSOR_DIAG_H */
