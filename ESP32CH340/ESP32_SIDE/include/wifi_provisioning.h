#ifndef WIFI_PROVISIONING_H
#define WIFI_PROVISIONING_H

#include <Arduino.h>

/*
    WIFI PROVISIONING QUA SOFT AP

    - SSID/PASS được lưu trong flash (NVS, qua thư viện Preferences),
      mất điện vẫn còn.
    - Lần đầu (flash chưa có WiFi) hoặc mất WiFi quá lâu, ESP32 tự phát
      một WiFi tên "<DEVICE_NAME>-Setup". Điện thoại kết nối vào đó,
      trang cấu hình tự bật lên (hoặc mở http://192.168.4.1), chọn WiFi,
      nhập mật khẩu là xong.
    - Giữ nút BOOT (GPIO0) 3 giây: xoá WiFi đã lưu và mở lại trang cấu hình.
    - Tự kết nối lại khi rớt WiFi, thời gian chờ giữa các lần tăng dần.
*/

// Mật khẩu của WiFi cấu hình do ESP32 phát ra (ít nhất 8 ký tự, "" = không mật khẩu)
#ifndef PROV_AP_PASS
#define PROV_AP_PASS "12345678"
#endif

// Nút giữ để xoá WiFi đã lưu (nút BOOT trên board ESP32 DevKit)
#ifndef PROV_RESET_PIN
#define PROV_RESET_PIN 0
#endif
#define PROV_RESET_HOLD_MS 3000UL

// Mất WiFi liên tục bao lâu thì mở trang cấu hình
#define PROV_PORTAL_AFTER_MS 10000UL

// Thời gian chờ mỗi lần thử kết nối, và khoảng nghỉ giữa các lần thử
#define WIFI_CONNECT_TIMEOUT_MS 10000UL
#define WIFI_RETRY_MIN_MS 2000UL
#define WIFI_RETRY_MAX_MS 30000UL

// Gọi 1 lần trong setup(). Không chặn: hàm trả về ngay, việc kết nối
// được làm dần trong wifi_prov_loop().
void wifi_prov_begin(const char *device_name);

// Gọi liên tục trong loop().
void wifi_prov_loop();

bool wifi_prov_connected();
bool wifi_prov_portal_active();

// Xoá SSID/PASS trong flash, ngắt WiFi và mở trang cấu hình.
void wifi_prov_reset();

#endif
