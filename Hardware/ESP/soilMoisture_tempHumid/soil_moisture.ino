/**
 * @file soil_moisture.ino
 * @brief Chương trình đọc cảm biến độ ẩm đất LM393 & cảm biến nhiệt độ - độ ẩm DHT22
 * 
 * Tương thích với:
 * - ESP32 (NodeMCU-32S, ESP32 WROOM, ...)
 * - Arduino Uno / Nano / Mega / Pro Mini
 * - ESP8266 (NodeMCU, Wemos D1 Mini)
 * - STM32 (BluePill)
 */

#include "lm393_soil_sensor.h"
#include "dht22_sensor.h"

/* ==================================================================== */
/*                           CẤU HÌNH CHÂN PIN                          */
/* ==================================================================== */
#if defined(ESP32)
  #define SOIL_ANALOG_PIN   32    // Chân ADC1 trên ESP32: GPIO 32, 33, 34, 35
  #define DHT22_PIN         4     // Chân Digital nối Data DHT22 (GPIO 4, 15, 27...)
  #define DRY_VALUE_DEFAULT 3200  // ESP32 ADC 12-bit (0 - 4095)
  #define WET_VALUE_DEFAULT 1200
#elif defined(ESP8266)
  #define SOIL_ANALOG_PIN   A0    // Chân A0 (0 - 1023)
  #define DHT22_PIN         D4    // Chân D4 (GPIO 2)
  #define DRY_VALUE_DEFAULT 850
  #define WET_VALUE_DEFAULT 350
#else
  // Mặc định Arduino Uno / Nano / Mega
  #define SOIL_ANALOG_PIN   A0    // Chân Analog A0 (0 - 1023)
  #define DHT22_PIN         2     // Chân Digital D2
  #define DRY_VALUE_DEFAULT 800
  #define WET_VALUE_DEFAULT 300
#endif

// Khởi tạo các cảm biến
LM393SoilSensor soilSensor(SOIL_ANALOG_PIN, DRY_VALUE_DEFAULT, WET_VALUE_DEFAULT, 15);
DHT22Sensor     dht22(DHT22_PIN);

void setup() {
  Serial.begin(115200);
  while (!Serial && millis() < 3000); // Chờ cổng Serial kết nối

  Serial.println();
  Serial.println(F("================================================================"));
  Serial.println(F("     HE THONG GIAM SAT DAT VA KHONG KHI (LM393 + DHT22)        "));
  Serial.println(F("================================================================"));

  soilSensor.begin();
  dht22.begin();

  Serial.print(F("Chân LM393 (Đất): "));
  Serial.print(SOIL_ANALOG_PIN);
  Serial.print(F(" | Ngưỡng Khô (0%): "));
  Serial.print(soilSensor.getDryValue());
  Serial.print(F(" - Ướt (100%): "));
  Serial.println(soilSensor.getWetValue());

  Serial.print(F("Chân DHT22 (Không khí): "));
  Serial.println(DHT22_PIN);
  Serial.println(F("Đang đọc dữ liệu cảm biến (chu kỳ 2 giây/lần)...\n"));
}

void loop() {
  // 1. Đọc dữ liệu từ cảm biến độ ẩm đất LM393
  int soilRaw = soilSensor.readRaw();
  float soilPercent = soilSensor.readPercentage();

  // Đánh giá tình trạng đất
  String soilStatus = "";
  if (soilPercent < 25.0) {
    soilStatus = "Khô hạn (Cần tưới!)";
  } else if (soilPercent <= 70.0) {
    soilStatus = "Độ ẩm lý tưởng";
  } else {
    soilStatus = "Rất ẩm / Ngập nước";
  }

  // 2. Đọc dữ liệu từ cảm biến nhiệt độ & độ ẩm không khí DHT22
  dht_status_t dhtStatus = dht22.read();

  // 3. Hiển thị thông số ra Serial Monitor
  Serial.println(F("----------------------------------------------------------------"));
  // Thông số đất
  Serial.print(F("🌿 [ĐỘ ẨM ĐẤT]       Raw: "));
  Serial.print(soilRaw);
  Serial.print(F("  |  Độ ẩm: "));
  Serial.print(soilPercent, 1);
  Serial.print(F(" %  |  "));
  Serial.println(soilStatus);

  // Thông số không khí
  if (dhtStatus == DHT_OK || dhtStatus == DHT_ERR_TOO_FAST) {
    float temp = dht22.getTemperature();
    float humi = dht22.getHumidity();

    Serial.print(F("🌡️ [NHIỆT ĐỘ KHÍ]    "));
    Serial.print(temp, 1);
    Serial.print(F(" °C   |   💧 [ĐỘ ẨM KHÍ]  "));
    Serial.print(humi, 1);
    Serial.println(F(" %RH"));
  } else {
    Serial.print(F("⚠️ [LỖI DHT22]       "));
    Serial.println(DHT22Sensor::getStatusString(dhtStatus));
  }

  // DHT22 yêu cầu khoảng cách giữa 2 lần đọc tối thiểu 2 giây
  delay(2000);
}
