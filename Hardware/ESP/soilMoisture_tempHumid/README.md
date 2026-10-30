# Thư Viện Đọc Cảm Biến LM393 & DHT22 Cho Arduino IDE

Bộ thư viện C/C++ thuần không phụ thuộc thư viện ngoài (Zero Dependency), được thiết kế tối ưu cho **Arduino IDE**. Đọc đồng thời:
1. **Độ ẩm đất** từ chân Analog (AO) của cảm biến **LM393** (chuyển đổi ra $0.0\% - 100.0\%$).
2. **Nhiệt độ & Độ ẩm không khí** từ cảm biến số **DHT22** (AM2302).

Hỗ trợ mọi dòng vi điều khiển: **ESP32, ESP8266, Arduino Uno/Nano/Mega, STM32, RP2040...**

---

## 1. Cấu Trúc Thư Mục

```text
d:/archive_arduino/soil_moisture/
├── soil_moisture.ino       # File Sketch chính (Mở trực tiếp bằng Arduino IDE)
├── lm393_soil_sensor.h     # Header cảm biến độ ẩm đất LM393
├── lm393_soil_sensor.cpp   # Triển khai thuật toán lọc nhiễu & tính % đất
├── dht22_sensor.h          # Header cảm biến nhiệt độ & độ ẩm DHT22
├── dht22_sensor.cpp        # Triển khai giao thức 1-wire đọc 40-bit DHT22
└── README.md               # Hướng dẫn chi tiết & sơ đồ nối dây
```

> **Cách mở dự án:**  
> Mở Arduino IDE $\rightarrow$ **File -> Open...** $\rightarrow$ chọn file `soil_moisture.ino`. Arduino IDE sẽ tự động mở đủ tất cả 4 tab thư viện đi kèm. Không cần cài thêm thư viện phụ thuộc nào từ Library Manager!

---

## 2. Sơ Đồ Đấu Nối Dây (Wiring)

### 🌿 Cảm biến độ ẩm đất LM393
| Chân LM393 | Arduino Uno / Nano | ESP32 | ESP8266 | Ghi chú |
| :--- | :--- | :--- | :--- | :--- |
| **VCC** | 5V (hoặc 3.3V) | 3.3V | 3.3V | Nguồn cấp |
| **GND** | GND | GND | GND | Nối mass chung |
| **AO** (Analog Out) | **A0** (hoặc A1-A5) | **GPIO 32** (hoặc 33, 34, 35) | **A0** | Tín hiệu Analog |
| **DO** (Digital Out) | *(Bỏ trống)* | *(Bỏ trống)* | *(Bỏ trống)* | Không cần dùng |

### 🌡️ Cảm biến nhiệt ẩm không khí DHT22 (AM2302)
| Chân DHT22 | Arduino Uno / Nano | ESP32 | ESP8266 | Ghi chú |
| :--- | :--- | :--- | :--- | :--- |
| **Chân 1 (VCC)** | 5V hoặc 3.3V | 3.3V | 3.3V | Nguồn cấp |
| **Chân 2 (DATA / OUT)** | **D2** | **GPIO 4** | **D4 (GPIO 2)** | Chân truyền dữ liệu |
| **Chân 3 (NC)** | Bỏ trống | Bỏ trống | Bỏ trống | Chân không dùng |
| **Chân 4 (GND)** | GND | GND | GND | Nối mass chung |

> 💡 **Mẹo với DHT22:** 
> - Nếu bạn dùng **module DHT22 hàn sẵn trên bo mạch nhỏ có 3 chân** (+, -, out), mạch đã có sẵn điện trở kéo (Pull-up resistor).
> - Nếu bạn dùng **cảm biến rời 4 chân**, hãy gắn thêm một điện trở $4.7\text{k}\Omega - 10\text{k}\Omega$ giữa chân VCC và chân DATA để tín hiệu truyền ổn định nhất.

---

## 3. Hướng Dẫn Sử Dụng Trong Code

### Đọc cảm biến đất LM393:
```cpp
#include "lm393_soil_sensor.h"

// Khởi tạo: Pin, Giá trị khi khô (0%), Giá trị khi ướt (100%), Số lần lấy mẫu
LM393SoilSensor soilSensor(32, 3200, 1200, 15);

void setup() {
  soilSensor.begin();
}

void loop() {
  int raw = soilSensor.readRaw();             // Đọc ADC Raw
  float pct = soilSensor.readPercentage();    // Đọc phần trăm độ ẩm (0 - 100%)
}
```

### Đọc cảm biến nhiệt ẩm DHT22:
```cpp
#include "dht22_sensor.h"

DHT22Sensor dht(4); // Pin DATA nối chân GPIO 4

void setup() {
  dht.begin();
}

void loop() {
  dht_status_t status = dht.read();
  if (status == DHT_OK || status == DHT_ERR_TOO_FAST) {
    float temp = dht.getTemperature(); // Lấy nhiệt độ (°C)
    float humi = dht.getHumidity();    // Lấy độ ẩm không khí (%RH)
  } else {
    Serial.println(DHT22Sensor::getStatusString(status)); // In lỗi nếu có
  }
  delay(2000); // DHT22 cần giãn cách đọc ít nhất 2 giây
}
```

---

## 4. Các Mã Lỗi DHT22 Thường Gặp
* **`DHT_OK`**: Đọc dữ liệu thành công.
* **`DHT_ERR_TIMEOUT`**: Hết thời gian chờ phản hồi. Nguyên nhân thường do lỏng dây DATA, cắm nhầm chân, hoặc thiếu nguồn / thiếu trở kéo (Pull-up).
* **`DHT_ERR_CHECKSUM`**: Sai mã kiểm tra. Nguyên nhân thường do dây dẫn quá dài hoặc bị nhiễu điện từ nguồn xung.
* **`DHT_ERR_TOO_FAST`**: Gọi hàm đọc nhanh hơn 2 giây giữa 2 lần. Hàm sẽ trả về giá trị của lần đọc thành công gần nhất.
