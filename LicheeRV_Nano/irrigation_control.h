#ifndef IRRIGATION_CONTROL_H
#define IRRIGATION_CONTROL_H

// Cấu trúc lưu trữ dữ liệu cảm biến nhận từ ESP32
typedef struct {
    float temperature;    // Nhiệt độ không khí (°C)
    float humidity;       // Độ ẩm không khí (%)
    int   soil_moisture;  // Độ ẩm đất (%)
} SensorData_t;

// Cấu trúc quyết định tưới trả về cho ESP32
enum pump_state { 
    int  pump_state;      // 1: Bật máy bơm, 0: Tắt máy bơm
    int  duration_sec;    // Thời gian bơm (giây)
    char message[128];    // Thông điệp giải thích lý do
} IrrigationDecision_t;

// Khởi tạo/cấu hình (nếu cần)
void irrigation_init(void);

// Hàm phân tích dữ liệu cảm biến và ra quyết định tưới
IrrigationDecision_t evaluate_irrigation(const SensorData_t *data);

#endif // IRRIGATION_CONTROL_H
