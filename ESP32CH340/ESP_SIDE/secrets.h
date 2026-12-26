/**
 * ============================================================================
 * @file    secrets.h
 * @brief   Lưu trữ thông tin bảo mật (SSID và mật khẩu Wi-Fi) cho nút ESP32
 *          trong hệ thống giám sát & tưới tiêu tự động CE224.
 *
 * @details
 *  - Vai trò trong hệ thống CE224:
 *      Tách biệt thông tin đăng nhập mạng Wi-Fi (credentials) ra khỏi mã nguồn
 *      chính để dễ dàng thay đổi khi chuyển mạng và tránh vô tình lộ mật khẩu
 *      khi chia sẻ hoặc đẩy mã nguồn lên kho lưu trữ (Git).
 *  - Đầu vào (Input):
 *      Không có đầu vào lúc chạy; người lập trình điền trực tiếp tên Wi-Fi và
 *      mật khẩu trước khi biên dịch và nạp firmware vào ESP32.
 *  - Đầu ra (Output):
 *      Cung cấp 2 hằng số chuỗi tiền xử lý (`WIFI_SSID`, `WIFI_PASS`).
 *  - Liên kết với các file khác:
 *      + Được `#include "secrets.h"` trực tiếp bởi `ESP_SIDE.ino`.
 *      + Được sử dụng trong hàm `setup()` của `ESP_SIDE.ino` khi gọi
 *        `WiFi.begin(WIFI_SSID, WIFI_PASS)` để kết nối vào mạng LAN chung với
 *        máy chủ (OrangePi / Server).
 * ============================================================================
 */

/*
 * Chỉ thị `#pragma once` (Header Guard hiện đại):
 * Đảm bảo trình biên dịch chỉ chèn nội dung file này ĐÚNG 1 LẦN duy nhất
 * trong một đơn vị biên dịch, tránh lỗi định nghĩa trùng macro nếu file được
 * `#include` gián tiếp nhiều lần.
 */
#pragma once

/* ============================================================================
 * NHÓM CẤU HÌNH THÔNG TIN MẠNG WI-FI (MACROS)
 * ----------------------------------------------------------------------------
 * Lưu ý cho người mới học C/C++:
 *  - `#define TÊN GIÁ_TRỊ` là chỉ thị tiền xử lý (preprocessor macro): trước
 *    khi biên dịch, trình biên dịch sẽ thay thế trực tiếp mọi chỗ viết
 *    `WIFI_SSID` bằng chuỗi `"quanne"` và `WIFI_PASS` bằng `"12345678"`.
 *  - ESP32 chỉ hỗ trợ băng tần Wi-Fi 2.4 GHz (không hỗ trợ 5 GHz).
 * ============================================================================
 */

// Tên mạng Wi-Fi (SSID - Service Set Identifier) mà ESP32 sẽ kết nối tới.
#define WIFI_SSID "quanne"

// Mật khẩu đăng nhập mạng Wi-Fi tương ứng với SSID ở trên (chuẩn WPA/WPA2).
#define WIFI_PASS "12345678"
