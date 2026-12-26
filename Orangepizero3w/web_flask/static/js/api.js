/*
 * ============================================================================
 * CE224 Web HMI — Client gọi API JSON mỏng nhẹ (Thin JSON API Client)
 * File: web_flask/static/js/api.js
 * ============================================================================
 * Mục đích:
 *   - Cung cấp tầng giao tiếp HTTP/JSON tập trung giữa trình duyệt (Frontend)
 *     và máy chủ Flask (Backend trên Orange Pi Zero 3W).
 *   - Tách biệt hoàn toàn chi tiết gọi mạng (`fetch`, timeout, chuẩn hóa lỗi,
 *     build query string) khỏi logic giao diện trong `app.js`.
 *   - Xuất duy nhất một đối tượng toàn cục `window.Ce224Api` để `app.js` sử dụng.
 *   - Chạy thuần Vanilla JS không cần thư viện ngoài (offline-first trong mạng LAN).
 * ============================================================================
 */

/*
 * Sử dụng mẫu IIFE (Immediately Invoked Function Expression):
 *   - Đóng gói toàn bộ hàm nội bộ (`requestJson`, `buildQuery`) vào phạm vi riêng,
 *     tránh rò rỉ biến ra phạm vi toàn cục `window`.
 *   - Truyền `window` vào tham số `global` để gắn API công khai `global.Ce224Api`.
 */
(function (global) {
  // Bật chế độ nghiêm ngặt (Strict Mode) giúp phát hiện sớm lỗi gán biến chưa khai báo,
  // tránh hành vi ngầm định nguy hiểm của JavaScript truyền thống.
  "use strict";

  /**
   * Hàm lõi gửi yêu cầu HTTP và giải mã JSON theo chuẩn phong bì (envelope) của CE224 Backend.
   *
   * @param {string} url     - Đường dẫn endpoint tương đối (ví dụ "/api/live").
   * @param {Object} options - Tùy chọn bổ sung cho `fetch` (method, body, headers...).
   * @returns {Promise<Object>} Đối tượng JSON phản hồi có dạng `{ ok: true, data: ... }`.
   * @throws {Error} Ném lỗi có gắn thêm thuộc tính `err.code` và `err.status` nếu quá hạn,
   *                 mất mạng, HTTP status >= 400 hoặc backend trả về `{ ok: false }`.
   */
  async function requestJson(url, options) {
    // Tạo AbortController để chủ động hủy request `fetch` nếu server không phản hồi kịp.
    const ctrl = new AbortController();
    // Thiết lập bộ đếm timeout cứng 6000 ms (6 giây): tránh treo UI khi Orange Pi bận hoặc đứt Wi-Fi.
    const timer = window.setTimeout(function () {
      ctrl.abort(); // Kích hoạt tín hiệu hủy, làm `fetch()` reject với AbortError.
    }, 6000);

    try {
      // Hợp nhất cấu hình mặc định với `options` truyền vào (ưu tiên `options` nếu trùng khóa).
      const opts = Object.assign(
        {
          // Khai báo client kỳ vọng nhận dữ liệu JSON từ Flask.
          headers: { Accept: "application/json" },
          // Gắn tín hiệu của AbortController để hỗ trợ hủy tự động sau 6 giây.
          signal: ctrl.signal,
          // Chỉ gửi cookie/credentials cho cùng origin (chống rò rỉ phiên và khớp cơ chế kiểm tra CSRF/Origin ở backend).
          credentials: "same-origin",
        },
        options || {}
      );
      // Nếu người gọi truyền `body` là một object JavaScript thuần:
      // tự động bổ sung header Content-Type JSON và tuần tự hóa sang chuỗi JSON.
      if (opts.body && typeof opts.body === "object") {
        opts.headers = Object.assign({ "Content-Type": "application/json" }, opts.headers);
        opts.body = JSON.stringify(opts.body);
      }

      // Thực thi lời gọi mạng bất đồng bộ bằng Fetch API chuẩn của trình duyệt.
      const res = await fetch(url, opts);
      // Khởi tạo biến chứa payload JSON giải mã được; mặc định null nếu body không phải JSON hợp lệ.
      let payload = null;
      try {
        // Thử đọc và parse thân phản hồi dưới dạng JSON.
        payload = await res.json();
      } catch (_e) {
        // Bỏ qua lỗi parse (ví dụ server trả trang lỗi HTML 502/500) để xử lý thống nhất bên dưới.
        payload = null;
      }

      // Kiểm tra đồng thời 3 điều kiện thành công:
      // 1) HTTP status thuộc nhóm 2xx (`res.ok`),
      // 2) Parse được JSON (`payload` khác null),
      // 3) Cờ nghiệp vụ từ backend không phải `false` (`payload.ok !== false`).
      if (!res.ok || !payload || payload.ok === false) {
        // Ưu tiên lấy thông điệp lỗi tiếng Việt/chi tiết từ backend; nếu không có thì fallback theo mã HTTP.
        const msg =
          (payload && payload.error && payload.error.message) ||
          "Lỗi HTTP " + res.status;
        // Lấy mã lỗi định danh (VD: VALIDATION_ERROR, IPC_UNAVAILABLE, CSRF_REJECTED) hoặc mặc định HTTP_ERROR.
        const code = (payload && payload.error && payload.error.code) || "HTTP_ERROR";
        // Tạo đối tượng Error chuẩn và gắn metadata `code`, `status` cho tầng UI hiển thị/xử lý.
        const err = new Error(msg);
        err.code = code;
        err.status = res.status;
        throw err;
      }
      // Trả về toàn bộ payload hợp lệ (`{ ok: true, data: ..., pagination?: ... }`).
      return payload;
    } finally {
      // Luôn dọn dẹp bộ hẹn giờ timeout (dù thành công hay có lỗi) để không rò rỉ timer.
      window.clearTimeout(timer);
    }
  }

  /**
   * Xây dựng chuỗi query URL an toàn từ một object tham số (ví dụ `{ page: 1, mode: "AUTO" }`).
   * Tự động bỏ qua các trường rỗng (`undefined`, `null`, `""`) và tự mã hóa ký tự đặc biệt.
   *
   * @param {Object} params - Tập cặp khóa-giá trị lọc/phân trang.
   * @returns {string} Chuỗi dạng `"?a=1&b=2"` hoặc chuỗi rỗng `""` nếu không có tham số hợp lệ.
   */
  function buildQuery(params) {
    // Dùng URLSearchParams chuẩn web để tự động percent-encode giá trị tham số.
    const usp = new URLSearchParams();
    // Duyệt qua toàn bộ khóa của đối tượng tham số (an toàn cả khi `params` là null/undefined).
    Object.keys(params || {}).forEach(function (k) {
      const v = params[k];
      // Chỉ đưa tham số có giá trị thực sự vào query string (lọc bỏ ô filter đang để trống).
      if (v !== undefined && v !== null && v !== "") {
        usp.set(k, String(v));
      }
    });
    // Chuyển thành chuỗi query đã mã hóa.
    const qs = usp.toString();
    // Chỉ thêm tiền tố "?" khi có ít nhất 1 tham số.
    return qs ? "?" + qs : "";
  }

  /*
   * Gắn danh sách các hàm gọi REST API của hệ thống CE224 lên `window.Ce224Api`.
   * Mỗi phương thức ánh xạ 1-1 với một route Flask trong `web_flask/app.py`.
   */
  global.Ce224Api = {
    // Kiểm tra sức khỏe toàn bộ tiến trình nền: `ctrl.sock` (ce224-tcp), SQLite WAL (RO), `live_state.json`, hostname.
    getHealth: function () {
      return requestJson("/api/health");
    },

    // Lấy dữ liệu cảm biến & trạng thái thời gian thực (đọc từ file tmpfs `/run/ce224/live_state.json`).
    getLive: function () {
      return requestJson("/api/live");
    },

    // Chuyển chế độ hoạt động giữa TỰ ĐỘNG (auto_mode = 1, ESP32 tự tưới) và THỦ CÔNG (auto_mode = 0).
    // Backend sẽ gửi lệnh JSON qua Unix socket `/run/ce224/ctrl.sock` tới tiến trình C `ce224-tcp`.
    setMode: function (autoMode) {
      return requestJson("/api/control/mode", {
        method: "POST",
        body: { auto_mode: autoMode ? 1 : 0 }, // Ép kiểu boolean sang số nguyên 1/0 đúng giao thức IPC C.
      });
    },

    // Bật (1) hoặc Tắt (0) máy bơm thủ công; backend tự động đưa hệ thống về chế độ MANUAL để tránh xung đột.
    setMotor: function (motorState) {
      return requestJson("/api/control/motor", {
        method: "POST",
        body: { motor_state: motorState ? 1 : 0 }, // Ép kiểu boolean sang 1 (BẬT) / 0 (TẮT).
      });
    },

    // Dừng khẩn cấp (Emergency Stop): tắt bơm ngay lập tức và ép về MANUAL với nguồn ghi log là `WEB_ESTOP`.
    emergencyStop: function () {
      return requestJson("/api/control/emergency-stop", {
        method: "POST",
        body: {}, // Gửi body JSON rỗng hợp lệ cho request POST.
      });
    },

    // Bơm sự kiện phím bấm ảo ("UP" | "DOWN" | "OK" | "ESC") vào `/run/ce224/hmi.sock` (AF_UNIX SOCK_DGRAM)
    // để điều khiển từ xa màn hình LCD ILI9341 2.4" như bấm nút GPIO vật lý.
    sendHmiButton: function (button) {
      return requestJson("/api/hmi/button", {
        method: "POST",
        body: { button: button },
      });
    },

    // Đồng bộ bộ lọc biểu đồ trên Web xuống màn hình LCD vật lý (tạo lại file `chart.bin` cho LVGL).
    syncLcdChart: function (metric, rangeMode, value) {
      return requestJson("/api/hmi/chart-sync", {
        method: "POST",
        // Đảm bảo `value` (số ngày hoặc mốc giờ HH:MM:SS) luôn là chuỗi trước khi gửi.
        body: { metric: metric, range_mode: rangeMode, value: String(value) },
      });
    },

    // Truy vấn chuỗi dữ liệu lịch sử vẽ biểu đồ từ SQLite WAL theo `metric`, `rangeMode`, `days`, `startTime`, `maxPoints`.
    getCharts: function (params) {
      return requestJson("/api/charts" + buildQuery(params));
    },

    // Lấy thống kê tổng quan CSDL SQLite (tổng số bản ghi cảm biến, lượt tưới Auto/Manual, dung lượng DB/WAL, retention).
    getDbOverview: function () {
      return requestJson("/api/db/overview");
    },

    // Lấy danh sách bản ghi bảng `sensor_readings` có lọc (ngày, trạng thái cây) và phân trang.
    getReadings: function (params) {
      return requestJson("/api/db/readings" + buildQuery(params));
    },

    // Lấy danh sách nhật ký tưới bảng `watering_log` có lọc (chế độ AUTO/MANUAL, nguồn điều khiển) và phân trang.
    getWateringLog: function (params) {
      return requestJson("/api/db/watering-log" + buildQuery(params));
    },

    // Gửi câu truy vấn SQL chỉ đọc (SELECT / WITH / EXPLAIN / PRAGMA metadata) tới SQL Explorer ở backend.
    runReadonlySql: function (sql) {
      return requestJson("/api/db/query", {
        method: "POST",
        body: { sql: sql },
      });
    },
  };
})(window);
