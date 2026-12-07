#ifndef IRRIGATION_CONTROL_H
#define IRRIGATION_CONTROL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Dữ liệu cảm biến chuẩn hóa (khớp float với ESP32 + SHM + SQLite) */
typedef struct {
    float temperature;    /* Nhiệt độ không khí (°C) */
    float humidity;       /* Độ ẩm không khí (%) */
    float soil_moisture;  /* Độ ẩm đất (%) */
} SensorData_t;

/* Kết quả quyết định tưới trả về cho ESP32 */
typedef struct {
    int32_t pump_state;   /* 1: Bật máy bơm, 0: Tắt máy bơm */
    int32_t duration_sec; /* Thời gian tưới khuyến nghị (giây) */
    int32_t interval_sec; /* Chu kỳ gửi mẫu tiếp theo (giây) */
    int32_t face_state;   /* 0=SAD, 1=NORMAL, 2=HAPPY, 3=HOT */
    char    message[128]; /* Thông điệp giải thích quyết định */
} IrrigationDecision_t;

void                 irrigation_init(void);
int32_t              compute_face_state_c(float temp, float soil);
IrrigationDecision_t evaluate_irrigation(const SensorData_t *data);
IrrigationDecision_t evaluate_irrigation_legacy(const SensorData_t *data);

#ifdef __cplusplus
}
#endif

#endif /* IRRIGATION_CONTROL_H */
