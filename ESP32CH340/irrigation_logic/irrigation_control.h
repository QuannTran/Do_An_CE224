#ifndef IRRIGATION_CONTROL_H
#define IRRIGATION_CONTROL_H

#ifdef __cplusplus
extern "C" {
#endif

// Cấu trúc chứa dữ liệu đầu vào từ cảm biến
typedef struct {
    float temperature;
    float humidity;
    int soil_moisture;
} SensorData_t;

// Cấu trúc chứa quyết định điều khiển trả về
typedef struct {
    int pump_state;      // 1 = Bật bơm, 0 = Tắt bơm
    int duration_sec;    // Thời gian bơm (giây)
    int interval_sec;    // Thời gian ngủ/đợi đến lần quét tiếp theo
    char message[128];   // Chuỗi thông báo trạng thái
} IrrigationDecision_t;

// Khai báo các hàm từ logic_control.c
void irrigation_init(void);
IrrigationDecision_t evaluate_irrigation(const SensorData_t *data);

#ifdef __cplusplus
}
#endif

#endif /* IRRIGATION_CONTROL_H */