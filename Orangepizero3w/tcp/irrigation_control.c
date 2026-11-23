/*
 * irrigation_control.c — Phiên bản logic tưới đơn giản cũ (giữ lại tham khảo dưới tên legacy)
 */

#include "irrigation_control.h"
#include <stdio.h>
#include <string.h>

#define LEGACY_SOIL_DRY_THRESH       35.0f
#define LEGACY_SOIL_VERY_DRY_THRESH  20.0f
#define LEGACY_TEMP_HIGH_THRESH      35.0f
#define LEGACY_HUMIDITY_RAIN_THRESH  85.0f

IrrigationDecision_t evaluate_irrigation_legacy(const SensorData_t *data)
{
    IrrigationDecision_t decision;
    memset(&decision, 0, sizeof(decision));

    if (!data) {
        return decision;
    }

    decision.face_state   = compute_face_state_c(data->temperature, data->soil_moisture);
    decision.interval_sec = 5;

    if (data->humidity >= LEGACY_HUMIDITY_RAIN_THRESH &&
        data->soil_moisture > LEGACY_SOIL_VERY_DRY_THRESH) {
        decision.pump_state   = 0;
        decision.duration_sec = 0;
        (void)snprintf(decision.message, sizeof(decision.message),
                       "Air humid (%.1f%%), skipping irrigation.", (double)data->humidity);
    } else if (data->soil_moisture < LEGACY_SOIL_VERY_DRY_THRESH) {
        decision.pump_state   = 1;
        decision.duration_sec = 7;
        (void)snprintf(decision.message, sizeof(decision.message),
                       "Soil critically dry (%.1f%%)! Watering 7s.", (double)data->soil_moisture);
    } else if (data->soil_moisture < LEGACY_SOIL_DRY_THRESH) {
        decision.pump_state   = 1;
        decision.duration_sec = (data->temperature > LEGACY_TEMP_HIGH_THRESH) ? 5 : 3;
        (void)snprintf(decision.message, sizeof(decision.message),
                       "Soil dry (%.1f%%). Watering %ds.",
                       (double)data->soil_moisture, decision.duration_sec);
    } else {
        decision.pump_state   = 0;
        decision.duration_sec = 0;
        (void)snprintf(decision.message, sizeof(decision.message),
                       "Soil adequate (%.1f%%). No watering needed.", (double)data->soil_moisture);
    }

    return decision;
}
