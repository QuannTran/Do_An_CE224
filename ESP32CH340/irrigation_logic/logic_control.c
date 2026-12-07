#include "irrigation_control.h"
#include <stdio.h>
#include <string.h>

// Các ngưỡng cài đặt cho hệ thống tưới tối ưu và tiết kiệm
#define SOIL_CRITICAL_DRY        20   // < 20%: Đất cực khô, bắt buộc phải tưới cấp cứu
#define SOIL_DRY_THRESHOLD       40   // < 40%: Đất khô, cần xem xét tưới tối ưu
#define SOIL_OPTIMAL_HIGH        70   // >= 70%: Đất đã đủ ẩm hoàn toàn, dừng tưới
#define TEMP_HIGH_THRESHOLD      32.0 // > 32°C: Trời quá nóng, hoãn tưới để tránh bay hơi (trừ khi quá khô)
#define HUMIDITY_RAIN_THRESHOLD  75.0 // > 75%: Không khí quá ẩm/sắp mưa, hoãn tưới để tiết kiệm nước

void irrigation_init(void) {
    printf("[IRRIGATION MODULE] Initialized optimal logic module successfully.\n");
}

IrrigationDecision_t evaluate_irrigation(const SensorData_t *data) {
    IrrigationDecision_t decision;
    memset(&decision, 0, sizeof(decision));

    printf("\n--- [EVALUATE SENSORS] ---\n");
    printf("Temperature  : %.2f °C\n", data->temperature);
    printf("Air Humidity : %.2f %%\n", data->humidity);
    printf("Soil Moisture: %d %%\n", data->soil_moisture);

    // dat du am ( >= 70% )
    if (data->soil_moisture >= SOIL_OPTIMAL_HIGH) {
        decision.pump_state = 0;
        decision.duration_sec = 0;
        decision.interval_sec = 60;
        snprintf(decision.message, sizeof(decision.message),
                 "Soil moisture adequate (%d%%). No watering needed. Deep sleep 1m.", data->soil_moisture);
    }
    
    // dat cuc kho (< 20% )
    else if (data->soil_moisture < SOIL_CRITICAL_DRY) {
        decision.pump_state = 1;
        decision.duration_sec = 5;
        decision.interval_sec = 5;
        snprintf(decision.message, sizeof(decision.message),
                 "CRITICAL: Soil critically dry (%d%%)! Emergency watering. Re-checking in 5s.", data->soil_moisture);
    }
    
    // dat trong khoang ( 20 => 40) 
    else if (data->soil_moisture < SOIL_DRY_THRESHOLD) {
        
        // Kiểm tra điều kiện thời tiết để tối ưu hóa và tiết kiệm nước
        if (data->temperature >= TEMP_HIGH_THRESHOLD) {
            // Trời quá nóng -> Hoãn tưới để tránh bay hơi nước lãng phí
            decision.pump_state = 0;
            decision.duration_sec = 0;
            decision.interval_sec = 300;
            snprintf(decision.message, sizeof(decision.message),
                     "Optimizing: Soil dry (%d%%) but temp too high (%.1f C). Delaying irrigation 5m.", 
                     data->soil_moisture, data->temperature);
        }
        else if (data->humidity >= HUMIDITY_RAIN_THRESHOLD) {
            // Trời quá ẩm/Sắp mưa -> Hoãn tưới để tận dụng nước mưa tự nhiên
            decision.pump_state = 0;
            decision.duration_sec = 0;
            decision.interval_sec = 300;
            snprintf(decision.message, sizeof(decision.message),
                     "Optimizing: Air humidity high (%.1f%%). Postponing to check for rain.", data->humidity);
        }
        else {
            // dat kho, troi mat, khong mua -> Tưới tối ưu
            decision.pump_state = 1;
            decision.duration_sec = 5;
            decision.interval_sec = 5;
            snprintf(decision.message, sizeof(decision.message),
                     "Optimal Conditions! Watering (%d%%), Temp: %.1f C. Monitoring real-time (5s).", 
                     data->soil_moisture, data->temperature);
        }
    }
    
    // dat lon (> 40% && < 70%)
    else {
        decision.pump_state = 0;
        decision.duration_sec = 0;
        decision.interval_sec = 600;
        snprintf(decision.message, sizeof(decision.message),
                 "Soil in safe zone (%d%%). Deep sleep 10m.", data->soil_moisture);
    }

    printf("[DECISION] Pump: %s | Duration: %ds | Next Scan: %ds | Note: %s\n",
           decision.pump_state ? "ON" : "OFF", decision.duration_sec, decision.interval_sec, decision.message);
    printf("--------------------------\n");

    return decision; 
}
