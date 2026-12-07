/*
 * logic_control.c — Thuật toán quyết định tưới tự động tối ưu đa biến (CE224)
 *
 * Kết hợp Độ ẩm đất (LM393) + Nhiệt độ không khí + Độ ẩm không khí (DHT22)
 * để tránh lãng phí nước do bay hơi khi trời quá nóng hoặc sắp mưa.
 */

#include "irrigation_control.h"
#include <stdio.h>
#include <string.h>

#define SOIL_CRITICAL_DRY        20.0f  /* < 20%: Đất cực khô, bắt buộc tưới cấp cứu */
#define SOIL_DRY_THRESHOLD       40.0f  /* < 40%: Đất khô, xét điều kiện thời tiết */
#define SOIL_OPTIMAL_HIGH        70.0f  /* >= 70%: Đất đủ ẩm, dừng tưới */
#define TEMP_HIGH_THRESHOLD      32.0f  /* >= 32°C: Trời nóng, hoãn tưới tránh bay hơi */
#define HUMIDITY_RAIN_THRESHOLD  75.0f  /* >= 75%: Không khí rất ẩm/sắp mưa, hoãn tưới */

void irrigation_init(void)
{
    printf("[IRRIGATION] Optimal multi-variable control module initialized.\n");
}

int32_t compute_face_state_c(float temp, float soil)
{
    if (temp > 35.0f) {
        return 3; /* FACE_HOT */
    }
    if (soil < 30.0f) {
        return 0; /* FACE_SAD */
    }
    if (soil > 60.0f) {
        return 2; /* FACE_HAPPY */
    }
    return 1;     /* FACE_NORMAL */
}

IrrigationDecision_t evaluate_irrigation(const SensorData_t *data)
{
    IrrigationDecision_t decision;
    memset(&decision, 0, sizeof(decision));

    if (!data) {
        decision.pump_state   = 0;
        decision.interval_sec = 5;
        decision.face_state   = 1;
        (void)snprintf(decision.message, sizeof(decision.message), "Invalid sensor pointer");
        return decision;
    }

    decision.face_state = compute_face_state_c(data->temperature, data->soil_moisture);

    if (data->soil_moisture >= SOIL_OPTIMAL_HIGH) {
        decision.pump_state   = 0;
        decision.duration_sec = 0;
        decision.interval_sec = 60;
        (void)snprintf(decision.message, sizeof(decision.message),
                       "Soil adequate (%.1f%%). No watering needed.",
                       (double)data->soil_moisture);
    } else if (data->soil_moisture < SOIL_CRITICAL_DRY) {
        decision.pump_state   = 1;
        decision.duration_sec = 7;
        decision.interval_sec = 5;
        (void)snprintf(decision.message, sizeof(decision.message),
                       "CRITICAL dry (%.1f%%)! Emergency watering.",
                       (double)data->soil_moisture);
    } else if (data->soil_moisture < SOIL_DRY_THRESHOLD) {
        if (data->temperature >= TEMP_HIGH_THRESHOLD) {
            decision.pump_state   = 0;
            decision.duration_sec = 0;
            decision.interval_sec = 5;
            (void)snprintf(decision.message, sizeof(decision.message),
                           "Dry (%.1f%%) but hot (%.1fC). Delaying irrigation.",
                           (double)data->soil_moisture, (double)data->temperature);
        } else if (data->humidity >= HUMIDITY_RAIN_THRESHOLD) {
            decision.pump_state   = 0;
            decision.duration_sec = 0;
            decision.interval_sec = 5;
            (void)snprintf(decision.message, sizeof(decision.message),
                           "Air humid (%.1f%%). Postponing to wait for rain.",
                           (double)data->humidity);
        } else {
            decision.pump_state   = 1;
            decision.duration_sec = 5;
            decision.interval_sec = 5;
            (void)snprintf(decision.message, sizeof(decision.message),
                           "Optimal watering (%.1f%%, %.1fC).",
                           (double)data->soil_moisture, (double)data->temperature);
        }
    } else {
        decision.pump_state   = 0;
        decision.duration_sec = 0;
        decision.interval_sec = 5;
        (void)snprintf(decision.message, sizeof(decision.message),
                       "Soil safe zone (%.1f%%). Standby.",
                       (double)data->soil_moisture);
    }

    return decision;
}
