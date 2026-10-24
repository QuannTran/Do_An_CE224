#include "irrigation_control.h"
#include <stdio.h>
#include <string.h>

// Các ngưỡng cài đặt cho hệ thống tưới
#define SOIL_DRY_THRESHOLD       35   // Độ ẩm đất dưới 35% được coi là đất khô, cần tưới
#define SOIL_VERY_DRY_THRESHOLD  20   // Độ ẩm đất dưới 20% là cực khô
#define TEMP_HIGH_THRESHOLD      35.0 // Nhiệt độ cao (> 35°C)
#define HUMIDITY_RAIN_THRESHOLD  85.0 // Độ ẩm không khí cao (> 85%), có thể trời sắp mưa hoặc vừa mưa

void irrigation_init(void) {
    printf("[IRRIGATION MODULE] Initialized logic module successfully.\n");
}

IrrigationDecision_t evaluate_irrigation(const SensorData_t *data) {
    IrrigationDecision_t decision;
    memset(&decision, 0, sizeof(decision));

    printf("\n--- [EVALUATE SENSORS] ---\n");
    printf("Temperature  : %.2f °C\n", data->temperature);
    printf("Air Humidity : %.2f %%\n", data->humidity);
    printf("Soil Moisture: %d %%\n", data->soil_moisture);

    // Kịch bản 1: Trời đang có độ ẩm không khí rất cao (khả năng có mưa) và đất chưa quá khô
    if (data->humidity >= HUMIDITY_RAIN_THRESHOLD && data->soil_moisture > SOIL_VERY_DRY_THRESHOLD) {
        decision.pump_state = 0;
        decision.duration_sec = 0;
        snprintf(decision.message, sizeof(decision.message),
                 "Air humidity high (%.1f%%), skipping irrigation.", data->humidity);
    }
    // Kịch bản 2: Đất cực khô (dưới 20%) -> Tưới lâu hơn (7 giây)
    else if (data->soil_moisture < SOIL_VERY_DRY_THRESHOLD) {
        decision.pump_state = 1;
        decision.duration_sec = 7;
        snprintf(decision.message, sizeof(decision.message),
                 "Soil critically dry (%d%%)! Watering for 7s.", data->soil_moisture);
    }
    // Kịch bản 3: Đất khô (từ 20% đến 35%) -> Cần tưới
    else if (data->soil_moisture < SOIL_DRY_THRESHOLD) {
        decision.pump_state = 1;
        // Nếu nhiệt độ cao thì tưới 5s, bình thường tưới 3s
        if (data->temperature > TEMP_HIGH_THRESHOLD) {
            decision.duration_sec = 5;
            snprintf(decision.message, sizeof(decision.message),
                     "Soil dry (%d%%) & hot (%.1f C). Watering for 5s.", data->soil_moisture, data->temperature);
        } else {
            decision.duration_sec = 3;
            snprintf(decision.message, sizeof(decision.message),
                     "Soil dry (%d%%). Watering for 3s.", data->soil_moisture);
        }
    }
    // Kịch bản 4: Độ ẩm đất tốt (>= 35%) -> Không cần tưới
    else {
        decision.pump_state = 0;
        decision.duration_sec = 0;
        snprintf(decision.message, sizeof(decision.message),
                 "Soil moisture adequate (%d%%). No watering needed.", data->soil_moisture);
    }

    printf("[DECISION] Pump: %s | Duration: %ds | Note: %s\n",
           decision.pump_state ? "ON" : "OFF", decision.duration_sec, decision.message);
    printf("--------------------------\n");

    return decision;
}
