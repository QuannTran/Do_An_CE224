/*
 * ============================================================================
 * CE224 Smart Irrigation Web HMI — Bộ Điều Khiển Giao Diện Chính (Main Controller)
 * File: web_flask/static/js/app.js
 * ============================================================================
 * Kiến trúc tổng thể:
 *   - Đóng vai trò lớp điều phối (Controller) kết nối DOM trong `index.html`,
 *     tầng gọi API `window.Ce224Api` (`api.js`) và biểu đồ `window.Ce224Chart` (`chart.js`).
 *   - Chức năng chính:
 *       1) Quản lý giao diện Tối/Sáng (Dark/Light theme) lưu bền vững trong `localStorage`.
 *       2) Điều hướng 4 Tab chính (`overview`, `control`, `charts`, `database`) hỗ trợ
 *          deep-link qua URL hash (`#charts`, `#database`...) và tải lười (lazy-load).
 *       3) Polling dữ liệu live mỗi 2 giây từ `/api/live`, tự tạm dừng khi ẩn tab trình
 *          duyệt (`document.hidden`) hoặc người dùng bấm nút Pause, đồng bộ 2 tab
 *          Tổng quan + Điều khiển và hiển thị Fail-safe Alert Banner khi ESP32/cảm biến lỗi.
 *       4) Điều khiển trực tiếp chế độ AUTO/MANUAL, bật/tắt bơm, Dừng khẩn cấp (E-STOP)
 *          qua `/run/ce224/ctrl.sock` và bàn phím ảo 4 nút LCD qua `/run/ce224/hmi.sock`.
 *       5) Vẽ biểu đồ lịch sử SQLite WAL (DAYS/TIME) và đồng bộ ngược xuống LCD `chart.bin`.
 *       6) Khám phá CSDL SQLite (tổng quan, bảng `sensor_readings`, `watering_log`,
 *          SQL Explorer chỉ đọc với các preset và phím tắt `Ctrl+Enter`).
 *   - Nguyên tắc bảo mật Frontend:
 *       + TUYỆT ĐỐI không dùng `innerHTML` cho dữ liệu động; mọi phần tử bảng/toast đều
 *         tạo qua `document.createElement` + `textContent` nhằm triệt tiêu nguy cơ XSS.
 * ============================================================================
 */

/*
 * Bọc toàn bộ mã trong IIFE ẩn danh + `"use strict"` để không làm ô nhiễm biến toàn cục `window`.
 */
(function () {
  "use strict";

  // Tham chiếu tới client API JSON đã được nạp trước đó qua `<script src="...api.js" defer>`.
  const API = window.Ce224Api;
  // Danh sách trắng (whitelist) tên 4 tab hợp lệ, dùng để kiểm tra URL hash và điều phối hiển thị panel.
  const VALID_TABS = ["overview", "control", "charts", "database"];

  /*
   * Tập câu lệnh SQL mẫu (chỉ đọc) gắn với 4 nút preset trong sub-panel SQL Explorer.
   * Khóa của đối tượng khớp chính xác với thuộc tính `data-sql-preset` trong `index.html`.
   */
  const SQL_PRESETS = {
    // 20 bản ghi cảm biến mới nhất theo chiều giảm dần của `id`.
    latest:
      "SELECT id, timestamp, temperature, air_humidity, soil_humidity, face_state\n" +
      "FROM sensor_readings\nORDER BY id DESC\nLIMIT 20;",
    // Thống kê trung bình nhiệt độ, ẩm không khí và min/trung bình ẩm đất gộp theo từng ngày (30 ngày gần nhất).
    daily:
      "SELECT substr(timestamp, 1, 10) AS ngay,\n" +
      "       COUNT(*) AS so_mau,\n" +
      "       ROUND(AVG(temperature), 2) AS nhiet_do_tb,\n" +
      "       ROUND(AVG(air_humidity), 2) AS am_kk_tb,\n" +
      "       ROUND(MIN(soil_humidity), 2) AS am_dat_min,\n" +
      "       ROUND(AVG(soil_humidity), 2) AS am_dat_tb\n" +
      "FROM sensor_readings\nGROUP BY ngay\nORDER BY ngay DESC\nLIMIT 30;",
    // Thống kê số lần tưới và độ ẩm đất trung bình tại thời điểm kích bơm phân theo chế độ & nguồn lệnh.
    watering:
      "SELECT mode, source, COUNT(*) AS so_lan,\n" +
      "       ROUND(AVG(trigger_humidity), 1) AS am_dat_tb_luc_bat\n" +
      "FROM watering_log\nGROUP BY mode, source\nORDER BY so_lan DESC;",
    // Truy vấn metadata hệ thống SQLite để xem cấu trúc CREATE TABLE/INDEX hiện có (bỏ qua bảng nội bộ `sqlite_%`).
    schema:
      "SELECT type, name, tbl_name, sql\n" +
      "FROM sqlite_master\nWHERE name NOT LIKE 'sqlite_%'\nORDER BY type, name;",
  };

  /*
   * Ánh xạ trạng thái khuôn mặt cây trồng sang chuỗi lệnh đường cong SVG Quadratic Bezier (`d`)
   * cho thẻ `<path id="face-mouth-path">` (viewBox 100x100) — mô phỏng biểu cảm trên màn hình LCD 2.4".
   */
  const FACE_MOUTHS = {
    HAPPY: "M 30 61 Q 50 79 70 61",  // Miệng cười cong sâu xuống dưới (đủ nước >60%).
    NORMAL: "M 34 65 Q 50 71 66 65", // Miệng mỉm nhẹ (trạng thái ổn định).
    SAD: "M 32 72 Q 50 56 68 72",    // Miệng buồn cong ngược lên trên (đất khô <30%).
    HOT: "M 32 71 Q 50 58 68 71",    // Miệng nhăn khi nhiệt độ cao (>35°C).
    FAULT: "M 32 67 L 68 67",        // Đường thẳng ngang báo lỗi cảm biến hoặc mất kết nối ESP32.
  };

  /*
   * Ánh xạ mã số nguyên `face_state` lưu trong cột SQLite `sensor_readings.face_state`
   * sang nhãn tiếng Việt dễ đọc khi kết xuất bảng dữ liệu.
   */
  const FACE_LABELS = {
    0: "Khát nước",
    1: "Bình thường",
    2: "Đủ nước",
    3: "Nóng",
    4: "Cảnh báo",
  };

  /*
   * Kho trạng thái trung tâm của ứng dụng Frontend (Single Source of Truth phía trình duyệt).
   */
  const state = {
    activeTab: "overview",       // Tab hiện đang mở ("overview" | "control" | "charts" | "database").
    streamPaused: false,         // Cờ tạm dừng polling 2s do người dùng bấm nút `#btn-stream-toggle`.
    pollTimer: null,             // ID bộ hẹn giờ `setInterval` để có thể dừng sạch sẽ qua `clearInterval`.
    chartMetric: "soil_humidity",// Đại lượng biểu đồ đang chọn ("soil_humidity" | "temperature" | "air_humidity" | "all").
    chartRangeMode: "DAYS",      // Chế độ khoảng thời gian biểu đồ ("DAYS" theo ngày hoặc "TIME" từ mốc giờ hôm nay).
    readingsPage: 1,             // Trang hiện tại của bảng `sensor_readings`.
    readingsTotalPages: 1,       // Tổng số trang của bảng `sensor_readings` trả về từ API.
    wateringPage: 1,             // Trang hiện tại của bảng `watering_log`.
    wateringTotalPages: 1,       // Tổng số trang của bảng `watering_log`.
    dbLoadedOnce: false,         // Cờ lazy-load: chỉ tải dữ liệu SQLite khi người dùng mở tab Database lần đầu.
    chartLoadedOnce: false,      // Cờ lazy-load: chỉ tải dữ liệu biểu đồ khi người dùng mở tab Charts lần đầu.
    chartCtrl: null,             // Instance bộ điều khiển biểu đồ trả về từ `Ce224Chart.create(...)`.
  };

  // Hàm rút gọn tra cứu phần tử DOM theo `id` (giúp mã gọn gàng và dễ đọc).
  function $(id) {
    return document.getElementById(id);
  }

  /**
   * Xóa sạch mọi phần tử con bên trong `el` bằng DOM API chuẩn (an toàn hơn và tránh rò rỉ khi cập nhật bảng).
   */
  function clearChildren(el) {
    while (el.firstChild) {
      el.removeChild(el.firstChild);
    }
  }

  /**
   * Hiển thị thông báo nổi (Toast) ở góc dưới phải màn hình, tự động biến mất sau 3 giây.
   * Giới hạn tối đa 2 toast hiển thị cùng lúc để tránh che khuất bảng điều khiển.
   *
   * @param {string} message - Nội dung thông báo tiếng Việt (gán bằng `textContent`, chống XSS).
   * @param {"ok"|"err"|"info"} kind - Mức độ phân loại màu viền trái của toast.
   */
  function showToast(message, kind) {
    const stack = $("toast-stack");
    if (!stack) return;
    // Nếu đang có >= 2 toast, gỡ bỏ toast cũ nhất trước khi chèn toast mới.
    while (stack.children.length >= 2) {
      stack.removeChild(stack.firstChild);
    }
    // Tạo node DOM thuần bằng `createElement` + `textContent` (không dùng `innerHTML`).
    const item = document.createElement("div");
    item.className = "toast " + (kind === "err" ? "toast-err" : kind === "info" ? "toast-info" : "toast-ok");
    item.textContent = message;
    stack.appendChild(item);
    // Hẹn giờ tự xóa toast sau 3000 ms (kiểm tra `parentNode === stack` phòng trường hợp đã bị đẩy ra sớm).
    window.setTimeout(function () {
      if (item.parentNode === stack) {
        stack.removeChild(item);
      }
    }, 3000);
  }

  /**
   * Khóa tạm thời nút bấm trong lúc đang chờ phản hồi mạng/IPC để chống người dùng bấm đúp (double-submit)
   * và thông báo trạng thái bận cho trình đọc màn hình qua thuộc tính `aria-busy`.
   */
  function setButtonBusy(btn, busy) {
    if (!btn) return;
    btn.disabled = busy;
    btn.setAttribute("aria-busy", busy ? "true" : "false");
  }

  /**
   * Định dạng dung lượng tệp SQLite/WAL từ byte sang đơn vị dễ đọc (B, KB, MB).
   */
  function formatBytes(n) {
    if (n === null || n === undefined) return "--";
    if (n < 1024) return n + " B";
    if (n < 1024 * 1024) return (n / 1024).toFixed(1) + " KB";
    return (n / (1024 * 1024)).toFixed(2) + " MB";
  }

  /**
   * Định dạng thời lượng một lượt tưới (tính bằng giây) sang chuỗi `"45s"`, `"2m 15s"`,
   * hoặc `"Đang tưới"` nếu `end_time` chưa đóng (`duration_sec === null`).
   */
  function formatDuration(sec) {
    if (sec === null || sec === undefined) return "Đang tưới";
    if (sec < 60) return sec + "s";
    return Math.floor(sec / 60) + "m " + (sec % 60) + "s";
  }

  // =========================================================================
  // QUẢN LÝ GIAO DIỆN SÁNG / TỐI (THEME MANAGEMENT: DARK / LIGHT)
  // =========================================================================
  /**
   * Khôi phục theme đã lưu trong `localStorage` (mặc định là Dark Cockpit khớp màn hình LCD)
   * và gắn sự kiện chuyển đổi cho nút `#btn-theme-toggle`.
   */
  function initTheme() {
    // Đọc lựa chọn trước đó của người dùng; chỉ dùng "light" nếu đúng giá trị này, còn lại mặc định "dark".
    const saved = window.localStorage.getItem("ce224_theme");
    const theme = saved === "light" ? "light" : "dark";
    // Gán thuộc tính `data-theme` trên phần tử gốc `<html>` để kích hoạt bộ biến CSS trong `tokens.css`.
    document.documentElement.setAttribute("data-theme", theme);
    $("btn-theme-toggle").addEventListener("click", function () {
      const cur = document.documentElement.getAttribute("data-theme");
      const next = cur === "dark" ? "light" : "dark";
      document.documentElement.setAttribute("data-theme", next);
      window.localStorage.setItem("ce224_theme", next);
      showToast("Đã chuyển sang giao diện " + (next === "dark" ? "Tối (Dark)" : "Sáng (Light)"), "info");
    });
  }

  // =========================================================================
  // ĐIỀU HƯỚNG TAB & DEEP-LINK QUA URL HASH (NAVIGATION TABS)
  // =========================================================================
  /**
   * Chuyển sang một tab đích, đồng bộ cả thanh nav Desktop lẫn Bottom Nav Mobile,
   * ẩn/hiện các `<section class="tab-panel">`, cập nhật URL hash và tải dữ liệu tương ứng.
   *
   * @param {string} tabName    - Tên tab ("overview" | "control" | "charts" | "database").
   * @param {boolean} updateHash - Có đẩy hash mới vào lịch sử trình duyệt (`history.pushState`) hay không.
   */
  function switchTab(tabName, updateHash) {
    // Kiểm tra tên tab trong danh sách hợp lệ; nếu sai thì fallback an toàn về "overview".
    const target = VALID_TABS.includes(tabName) ? tabName : "overview";
    state.activeTab = target;

    // Cập nhật trạng thái `aria-selected` cho đồng thời cả nút tab trên desktop và mobile.
    document.querySelectorAll(".nav-tab[data-tab]").forEach(function (btn) {
      const active = btn.getAttribute("data-tab") === target;
      btn.setAttribute("aria-selected", active ? "true" : "false");
    });

    // Bật/tắt thuộc tính `hidden` cho 4 panel nội dung tương ứng (kết hợp `[hidden] { display: none !important; }`).
    VALID_TABS.forEach(function (name) {
      const panel = $("panel-" + name);
      if (panel) panel.hidden = name !== target;
    });

    // Cập nhật URL hash (VD: `#charts`) để người dùng có thể F5 hoặc chia sẻ link trực tiếp tới tab đang xem.
    if (updateHash && window.location.hash !== "#" + target) {
      window.history.pushState(null, "", "#" + target);
    }

    // Chiến lược tải dữ liệu theo ngữ cảnh:
    // - Tab Điều khiển: luôn làm mới trạng thái sức khỏe dịch vụ (`loadHealth`).
    // - Tab Biểu đồ & CSDL: tải lười (chỉ gọi API tự động ở lần mở tab đầu tiên).
    if (target === "control") {
      loadHealth();
    } else if (target === "charts" && !state.chartLoadedOnce) {
      loadChartData();
    } else if (target === "database" && !state.dbLoadedOnce) {
      loadDbAll();
    }
  }

  /**
   * Đăng ký sự kiện click cho các nút điều hướng tab, lắng nghe nút Back/Forward (`hashchange`)
   * và mở đúng tab theo URL hash ban đầu khi vừa tải trang.
   */
  function initTabs() {
    document.querySelectorAll(".nav-tab[data-tab]").forEach(function (btn) {
      btn.addEventListener("click", function () {
        switchTab(btn.getAttribute("data-tab"), true);
      });
    });

    // Đồng bộ giao diện khi người dùng bấm nút Back/Forward của trình duyệt làm thay đổi hash.
    window.addEventListener("hashchange", function () {
      const h = window.location.hash.replace(/^#/, "");
      if (VALID_TABS.includes(h)) {
        switchTab(h, false);
      }
    });

    // Đọc hash hiện tại lúc khởi động trang (nếu không có hoặc không hợp lệ thì mở tab "overview").
    const initial = window.location.hash.replace(/^#/, "");
    switchTab(VALID_TABS.includes(initial) ? initial : "overview", false);
  }

  // =========================================================================
  // KẾT XUẤT DỮ LIỆU THỜI GIAN THỰC (MIRROR LCD IDLE + FAIL-SAFE BANNER)
  // =========================================================================
  /**
   * Nhận gói dữ liệu live từ `/api/live` và cập nhật ĐỒNG BỘ toàn bộ giao diện:
   *   - Thanh Topbar (đồng hồ server, pill trạng thái ESP32)
   *   - Fail-safe Alert Banner khi mất gói >15s / mất tmpfs / lỗi cảm biến
   *   - Widget khuôn mặt trạng thái cây trồng (đồng bộ 1:1 với màn hình LCD chính)
   *   - 3 thẻ KPI (Nhiệt độ, Ẩm không khí, Ẩm đất) kèm thanh `<progress>` và badge ngữ nghĩa
   *   - Đồng bộ trạng thái Chế độ (AUTO/MANUAL) & Bơm (ON/OFF) trên CẢ 2 TAB: Tổng quan & Điều khiển.
   */
  function renderLiveState(d) {
    // 1) Đồng hồ giờ máy chủ trên Topbar & huy hiệu trạng thái ESP32 trên Topbar + Tab Điều khiển.
    $("topbar-clock").textContent = (d.server_time || "").slice(11, 19) || "--:--:--";
    const espPill = $("esp-status-pill");
    const espTxt = $("esp-status-text");
    const ctrlBadge = $("ctrl-esp-badge");

    // Phân cấp 4 trạng thái ưu tiên từ nghiêm trọng nhất đến bình thường:
    //   Offline/Stale (>15s không có gói mới) -> Chờ gói đầu tiên -> Lỗi cảm biến -> Online ổn định.
    if (!d.available || d.stale) {
      espPill.className = "pill pill-danger";
      espTxt.textContent = d.age_sec !== null ? "ESP32 OFFLINE (" + d.age_sec + "s)" : "ESP32 OFFLINE";
      ctrlBadge.className = "pill pill-danger";
      ctrlBadge.textContent = "ESP32 OFFLINE";
    } else if (d.waiting_first) {
      espPill.className = "pill pill-warn";
      espTxt.textContent = "Chờ ESP32...";
      ctrlBadge.className = "pill pill-warn";
      ctrlBadge.textContent = "Chờ gói đầu";
    } else if (d.sensor_fault) {
      espPill.className = "pill pill-warn";
      espTxt.textContent = "Lỗi cảm biến";
      ctrlBadge.className = "pill pill-warn";
      ctrlBadge.textContent = "Cảnh báo cảm biến";
    } else {
      espPill.className = "pill pill-ok";
      espTxt.textContent = "ESP32 ONLINE";
      ctrlBadge.className = "pill pill-ok";
      ctrlBadge.textContent = "ESP32 ONLINE";
    }

    // 2) Fail-safe Alert Banner: hiện cảnh báo nổi bật đầu trang khi có sự cố phần cứng/kết nối,
    //    đồng thời nhắc người vận hành rằng nút Dừng khẩn cấp qua `ctrl.sock` vẫn luôn sẵn sàng.
    const banner = $("fault-banner");
    if (!d.available || d.stale || d.sensor_fault) {
      banner.hidden = false;
      // Mất kết nối/dữ liệu cũ -> nền đỏ nghiêm trọng; chỉ lỗi cảm biến -> nền vàng cảnh báo (`alert-warn`).
      banner.className = d.stale || !d.available ? "alert-banner" : "alert-banner alert-warn";
      $("fault-banner-title").textContent = d.fault_label || "Cảnh báo phần cứng";
      $("fault-banner-desc").textContent =
        "Trạng thái từ ce224-tcp: " +
        (d.status || "FAULT") +
        (d.timestamp ? " · Gói cuối lúc " + d.timestamp.replace("T", " ") : "") +
        ". Nút tắt bơm khẩn cấp vẫn hoạt động trực tiếp qua ctrl.sock.";
    } else {
      banner.hidden = true;
    }

    // 3) Widget vòng tròn khuôn mặt trạng thái cây trồng (mô phỏng trung tâm màn hình LCD Idle).
    const facePanel = $("face-panel");
    const faceKey = d.face_key || "NORMAL";
    // Gắn class `face-happy | face-normal | face-sad | face-hot | face-fault` để CSS đổi màu nét vẽ SVG.
    facePanel.className = "card face-panel face-" + faceKey.toLowerCase();
    $("face-code-pill").textContent = faceKey;
    // Đổi màu pill mã trạng thái tương ứng với mức độ biểu cảm.
    $("face-code-pill").className =
      "pill " +
      (faceKey === "HAPPY"
        ? "pill-ok"
        : faceKey === "SAD" || faceKey === "FAULT"
        ? "pill-danger"
        : faceKey === "HOT"
        ? "pill-warn"
        : "pill-info");
    // Cập nhật đường cong miệng SVG theo bảng `FACE_MOUTHS`.
    $("face-mouth-path").setAttribute("d", FACE_MOUTHS[faceKey] || FACE_MOUTHS.NORMAL);
    $("face-state-label").textContent = d.face_label || "--";
    $("live-status-text").textContent = "Trạng thái gateway: " + (d.status || "--");

    // 4) Giá trị số liệu 3 kênh cảm biến:
    //    Chỉ hiển thị số khi dữ liệu sẵn sàng, còn mới (không stale) và đã qua trạng thái chờ gói đầu
    //    (đồng nhất quy tắc xóa trắng số thành `--.-` như màn hình LCD vật lý để tránh đọc nhầm số cũ).
    const showNumeric = d.available && !d.stale && !d.waiting_first;
    const tempVal = showNumeric && d.temperature !== null ? Number(d.temperature) : null;
    const airVal = showNumeric && d.air_humidity !== null ? Number(d.air_humidity) : null;
    const soilVal = showNumeric && d.soil_humidity !== null ? Number(d.soil_humidity) : null;

    // Hiển thị 1 chữ số thập phân (hoặc "--.-" khi không hợp lệ).
    $("kpi-temp-val").textContent = tempVal !== null ? tempVal.toFixed(1) : "--.-";
    $("kpi-air-val").textContent = airVal !== null ? airVal.toFixed(1) : "--.-";
    $("kpi-soil-val").textContent = soilVal !== null ? soilVal.toFixed(1) : "--.-";

    // Kẹp (clamp) giá trị vào đúng biên [0..60] cho nhiệt độ và [0..100] cho độ ẩm trước khi gán thanh `<progress>`.
    $("kpi-temp-bar").value = tempVal !== null ? Math.max(0, Math.min(60, tempVal)) : 0;
    $("kpi-air-bar").value = airVal !== null ? Math.max(0, Math.min(100, airVal)) : 0;
    $("kpi-soil-bar").value = soilVal !== null ? Math.max(0, Math.min(100, soilVal)) : 0;

    // 5) Badge trạng thái từng kênh (luôn kết hợp CẢ chữ lẫn màu sắc, không chỉ dựa vào màu — chuẩn WCAG).
    const tb = $("kpi-temp-badge");
    if (tempVal === null) {
      tb.className = "pill";
      tb.textContent = "Chưa có";
    } else if (tempVal > 35) {
      tb.className = "pill pill-danger";
      tb.textContent = "Nóng >35°C";
    } else {
      tb.className = "pill pill-ok";
      tb.textContent = "Ổn định";
    }

    const ab = $("kpi-air-badge");
    ab.className = airVal === null ? "pill" : "pill pill-info";
    ab.textContent = airVal === null ? "Chưa có" : airVal > 80 ? "Ẩm cao" : "Bình thường";

    const sb = $("kpi-soil-badge");
    if (soilVal === null) {
      sb.className = "pill";
      sb.textContent = "Chưa có";
    } else if (soilVal < 30) {
      sb.className = "pill pill-danger";
      sb.textContent = "Khát nước";
    } else if (soilVal > 60) {
      sb.className = "pill pill-ok";
      sb.textContent = "Đủ nước";
    } else {
      sb.className = "pill pill-info";
      sb.textContent = "Bình thường";
    }

    // 6) Đồng bộ trạng thái Chế độ (AUTO/MANUAL) & Máy bơm (ON/OFF) trên CẢ 2 TAB (Tổng quan & Điều khiển).
    const isAuto = Boolean(d.auto_mode);
    const isPumpOn = Boolean(d.motor_state);

    // Cập nhật 4 ô thông số tóm tắt dưới mặt cây ở Tab 1 (Tổng quan).
    $("ov-mode-val").textContent = isAuto ? "TỰ ĐỘNG (ESP32)" : "THỦ CÔNG";
    $("ov-pump-val").textContent = isPumpOn ? "ĐANG BẬT (ON)" : "ĐANG TẮT (OFF)";
    $("ov-rx-count").textContent = String(d.esp_rx_count || 0);
    $("ov-last-ts").textContent = d.timestamp ? d.timestamp.slice(11, 19) : "--:--:--";

    // Cập nhật các pill trạng thái và chỉ số nhanh trên Tab 2 (Điều khiển).
    $("ctrl-mode-pill").textContent = isAuto ? "TỰ ĐỘNG (AUTO)" : "THỦ CÔNG (MANUAL)";
    $("ctrl-mode-pill").className = "pill " + (isAuto ? "pill-info" : "pill-warn");
    $("ctrl-pump-pill").textContent = isPumpOn ? "BƠM: ĐANG BẬT" : "BƠM: ĐANG TẮT";
    $("ctrl-pump-pill").className = "pill " + (isPumpOn ? "pill-ok" : "");

    $("ctrl-temp-val").textContent = tempVal !== null ? tempVal.toFixed(1) + " °C" : "--.- °C";
    $("ctrl-soil-val").textContent = soilVal !== null ? soilVal.toFixed(1) + " %" : "--.- %";

    // Tô sáng viền kích hoạt (`is-active`, `btn-info`) và cập nhật `aria-pressed` đồng thời cho cặp nút
    // ở thanh Điều khiển nhanh (Tab 1) và Bảng điều khiển đầy đủ (Tab 2).
    [$("btn-quick-auto"), $("btn-ctrl-auto")].forEach(function (b) {
      b.classList.toggle("btn-info", isAuto);
      b.classList.toggle("is-active", isAuto);
      b.setAttribute("aria-pressed", isAuto ? "true" : "false");
    });
    [$("btn-quick-manual"), $("btn-ctrl-manual")].forEach(function (b) {
      b.classList.toggle("btn-info", !isAuto);
      b.classList.toggle("is-active", !isAuto);
      b.setAttribute("aria-pressed", !isAuto ? "true" : "false");
    });
    [$("btn-quick-pump-on"), $("btn-ctrl-pump-on")].forEach(function (b) {
      b.classList.toggle("is-active", isPumpOn);
      b.setAttribute("aria-pressed", isPumpOn ? "true" : "false");
    });
    [$("btn-quick-pump-off"), $("btn-ctrl-pump-off")].forEach(function (b) {
      b.classList.toggle("is-active", !isPumpOn);
      b.setAttribute("aria-pressed", !isPumpOn ? "true" : "false");
    });
  }

  /**
   * Gọi `/api/live` một lần và đổ kết quả ra UI.
   * Nếu mất kết nối tới Flask server (đứt mạng, server tắt hoặc timeout 6s), tự động bật
   * Fail-safe Banner và chuyển pill Topbar sang màu đỏ báo lỗi.
   */
  async function pollLiveOnce() {
    try {
      const res = await API.getLive();
      renderLiveState(res.data);
    } catch (err) {
      $("esp-status-pill").className = "pill pill-danger";
      $("esp-status-text").textContent = "Mất kết nối Web API";
      $("fault-banner").hidden = false;
      $("fault-banner-title").textContent = "Không kết nối được Flask API trên Orange Pi";
      $("fault-banner-desc").textContent = err.message;
    }
  }

  /**
   * Bắt đầu vòng lặp polling 2 giây/lần để cập nhật telemetry gần thời gian thực.
   * Tự động bỏ qua lượt gọi nếu người dùng đang tạm dừng (`streamPaused`) HOẶC tab trình duyệt
   * đang bị ẩn (`document.hidden`) nhằm tiết kiệm CPU và băng thông trên Orange Pi Zero 3W.
   */
  function startPolling() {
    stopPolling(); // Đảm bảo không bao giờ tồn tại 2 timer song song.
    pollLiveOnce(); // Gọi ngay lập tức lần đầu không cần chờ hết 2 giây.
    state.pollTimer = window.setInterval(function () {
      if (!state.streamPaused && !document.hidden) {
        pollLiveOnce();
      }
    }, 2000);
  }

  /**
   * Hủy vòng lặp polling hiện hành nếu đang chạy.
   */
  function stopPolling() {
    if (state.pollTimer) {
      window.clearInterval(state.pollTimer);
      state.pollTimer = null;
    }
  }

  // =========================================================================
  // XỬ LÝ ĐIỀU KHIỂN TRỰC TIẾP & PHÍM BẤM LCD ẢO (DIRECT CONTROL & VIRTUAL LCD)
  // =========================================================================
  /**
   * Bộ xử lý hợp nhất cho tất cả các nút điều khiển chấp hành có thuộc tính `data-action`
   * trên cả Tab Tổng quan và Tab Điều khiển:
   *   - `data-action="set-mode"` + `data-auto="0|1"`
   *   - `data-action="set-motor"` + `data-motor="0|1"`
   *   - `data-action="estop"` (Dừng khẩn cấp)
   */
  async function handleControlClick(btn) {
    const action = btn.getAttribute("data-action");
    // Khóa nút ngay khi bấm để chống gửi trùng lệnh IPC.
    setButtonBusy(btn, true);
    try {
      let res;
      if (action === "set-mode") {
        const autoMode = btn.getAttribute("data-auto") === "1";
        res = await API.setMode(autoMode);
        showToast(
          "Đã chuyển chế độ " + (autoMode ? "TỰ ĐỘNG (ESP32)" : "THỦ CÔNG") + " · ACK " + res.data.latency_ms + " ms",
          "ok"
        );
      } else if (action === "set-motor") {
        const motorState = btn.getAttribute("data-motor") === "1";
        res = await API.setMotor(motorState);
        showToast(
          "Đã " + (motorState ? "BẬT" : "TẮT") + " máy bơm (MANUAL) · ACK " + res.data.latency_ms + " ms",
          "ok"
        );
      } else if (action === "estop") {
        res = await API.emergencyStop();
        showToast("DỪNG KHẨN CẤP thành công · ACK " + res.data.latency_ms + " ms", "ok");
      }
      // Hiển thị độ trễ phản hồi IPC (`ctrl.sock` ACK latency) đồng bộ trên cả 2 tab.
      if (res && res.data && res.data.latency_ms !== undefined) {
        $("quick-ipc-latency").textContent = "ACK " + res.data.latency_ms + " ms";
        $("ctrl-ack-ms").textContent = res.data.latency_ms + " ms";
      }
      // Kéo lại trạng thái live ngay lập tức để UI phản ánh đúng trạng thái mới từ `ce224-tcp`.
      await pollLiveOnce();
      // Nếu tab SQLite đã từng mở, làm mới luôn bảng `watering_log` vì thao tác bơm vừa ghi thêm bản ghi mới.
      if (state.dbLoadedOnce) {
        loadWateringLog();
      }
    } catch (err) {
      showToast("Lỗi điều khiển: " + err.message, "err");
    } finally {
      // Luôn mở khóa lại nút bấm dù lệnh thành công hay thất bại.
      setButtonBusy(btn, false);
    }
  }

  /**
   * Gửi sự kiện phím bấm vật lý mô phỏng (`UP`, `DOWN`, `OK`, `ESC`) qua `/api/hmi/button`
   * xuống tiến trình LCD `ce224_hmi`.
   */
  async function handleHmiKeyClick(btn) {
    const key = btn.getAttribute("data-hmi-btn");
    setButtonBusy(btn, true);
    try {
      await API.sendHmiButton(key);
      showToast("Đã gửi phím " + key + " tới màn hình LCD 2.4\"", "info");
    } catch (err) {
      showToast("Lỗi phím LCD: " + err.message, "err");
    } finally {
      setButtonBusy(btn, false);
    }
  }

  /**
   * Gọi `/api/health` để chẩn đoán nhanh 4 thành phần cốt lõi trên Orange Pi Zero 3W:
   * tiến trình `ce224-tcp` (`ctrl.sock`), CSDL SQLite WAL (RO), file `live_state.json` trên tmpfs và hostname.
   */
  async function loadHealth() {
    try {
      const res = await API.getHealth();
      const h = res.data;
      $("health-tcp-val").textContent = h.tcp_ctrl_ok ? "OK (" + h.tcp_ctrl_latency_ms + " ms)" : "OFFLINE";
      $("health-db-val").textContent = h.db_ok ? "OK (WAL RO)" : "LỖI";
      $("health-live-val").textContent = h.live_state_ok ? "OK (tmpfs)" : "CHƯA CÓ";
      $("health-host-val").textContent = h.hostname || "--";
    } catch (_err) {
      $("health-tcp-val").textContent = "LỖI";
    }
  }

  // =========================================================================
  // BIỂU ĐỒ LỊCH SỬ CẢM BIẾN (HISTORICAL CHARTS)
  // =========================================================================
  /**
   * Tải dữ liệu chuỗi thời gian từ `/api/charts` theo bộ lọc đang chọn (`metric`, `rangeMode`,
   * số ngày hoặc mốc giờ bắt đầu), đẩy sang `Ce224Chart` vẽ SVG và cập nhật 4 ô thống kê Min/Avg/Max/Last.
   */
  async function loadChartData() {
    state.chartLoadedOnce = true;
    // Gom tham số truy vấn; giới hạn `maxPoints: 180` để backend tự downsampling giúp SVG nhẹ và mượt.
    const params = {
      metric: state.chartMetric,
      rangeMode: state.chartRangeMode,
      days: $("input-chart-days").value || "1",
      startTime: $("input-chart-time").value || "00:00:00",
      maxPoints: 180,
    };
    try {
      const res = await API.getCharts(params);
      const d = res.data;
      // Hiển thị nhãn khoảng thời gian và tỷ lệ mẫu sau downsampling (VD: "Hiển thị 180/1440 mẫu").
      $("chart-range-subtitle").textContent =
        d.rangeLabel + " · Hiển thị " + d.count + "/" + d.rawCount + " mẫu";
      // Bàn giao dữ liệu cho controller SVG vẽ lại đồ thị.
      state.chartCtrl.setData(d);

      // Cập nhật 4 thẻ thống kê (Mới nhất, Thấp nhất, Trung bình, Cao nhất):
      // Nếu đang xem chế độ 3 đường ("all"), hiển thị thống kê đại diện của kênh chính là Độ ẩm đất.
      if (d.metric === "all" && d.statsByMetric) {
        const s = d.statsByMetric.soil_humidity || {};
        $("stat-last").textContent = s.last !== null && s.last !== undefined ? s.last + "% (Đất)" : "--";
        $("stat-min").textContent = s.min !== null && s.min !== undefined ? s.min + "%" : "--";
        $("stat-avg").textContent = s.avg !== null && s.avg !== undefined ? s.avg + "%" : "--";
        $("stat-max").textContent = s.max !== null && s.max !== undefined ? s.max + "%" : "--";
      } else if (d.stats) {
        const u = d.unit || "";
        $("stat-last").textContent = d.stats.last !== null ? d.stats.last + " " + u : "--";
        $("stat-min").textContent = d.stats.min !== null ? d.stats.min + " " + u : "--";
        $("stat-avg").textContent = d.stats.avg !== null ? d.stats.avg + " " + u : "--";
        $("stat-max").textContent = d.stats.max !== null ? d.stats.max + " " + u : "--";
      }
    } catch (err) {
      showToast("Lỗi tải biểu đồ: " + err.message, "err");
    }
  }

  /**
   * Khởi tạo bộ điều khiển SVG chart và gắn toàn bộ sự kiện cho thanh công cụ Tab Biểu đồ:
   * chọn đại lượng, chuyển đổi DAYS/TIME, preset nhanh, nút Zoom và nút Đồng bộ lên LCD.
   */
  function initCharts() {
    // Khởi tạo đối tượng vẽ biểu đồ và truyền callback cập nhật thanh tooltip khi di chuột/nhấn phím mũi tên.
    state.chartCtrl = window.Ce224Chart.create(
      $("history-chart-svg"),
      $("chart-stage"),
      function (tsText, valText) {
        $("chart-hover-ts").textContent = tsText;
        $("chart-hover-val").textContent = valText;
      }
    );

    // Nhóm nút Segmented chọn đại lượng vẽ (`soil_humidity`, `temperature`, `air_humidity`, `all`).
    document.querySelectorAll("[data-chart-metric]").forEach(function (btn) {
      btn.addEventListener("click", function () {
        state.chartMetric = btn.getAttribute("data-chart-metric");
        document.querySelectorAll("[data-chart-metric]").forEach(function (b) {
          const active = b === btn;
          b.classList.toggle("is-active", active);
          b.setAttribute("aria-pressed", active ? "true" : "false");
        });
        loadChartData();
      });
    });

    // Nhóm nút Segmented chọn chế độ lọc khoảng thời gian: theo số ngày (DAYS) hoặc từ mốc giờ hôm nay (TIME).
    document.querySelectorAll("[data-range-mode]").forEach(function (btn) {
      btn.addEventListener("click", function () {
        state.chartRangeMode = btn.getAttribute("data-range-mode");
        document.querySelectorAll("[data-range-mode]").forEach(function (b) {
          const active = b === btn;
          b.classList.toggle("is-active", active);
          b.setAttribute("aria-pressed", active ? "true" : "false");
        });
        // Hiện đúng hàng bộ lọc tương ứng với chế độ vừa chọn và ẩn hàng còn lại.
        $("chart-days-controls").hidden = state.chartRangeMode !== "DAYS";
        $("chart-time-controls").hidden = state.chartRangeMode !== "TIME";
        loadChartData();
      });
    });

    // Các nút chọn nhanh số ngày (1 / 3 / 7 / 30 ngày).
    document.querySelectorAll("[data-preset-days]").forEach(function (btn) {
      btn.addEventListener("click", function () {
        $("input-chart-days").value = btn.getAttribute("data-preset-days");
        loadChartData();
      });
    });

    // Các nút chọn nhanh mốc giờ hôm nay (00:00 / 06:00 / 12:00).
    document.querySelectorAll("[data-preset-time]").forEach(function (btn) {
      btn.addEventListener("click", function () {
        $("input-chart-time").value = btn.getAttribute("data-preset-time");
        loadChartData();
      });
    });

    // Nút tải biểu đồ thủ công và 3 nút điều khiển phóng to/thu nhỏ/đặt lại zoom.
    $("btn-load-chart-days").addEventListener("click", loadChartData);
    $("btn-load-chart-time").addEventListener("click", loadChartData);
    $("btn-chart-zoom-in").addEventListener("click", function () {
      state.chartCtrl.zoomIn();
    });
    $("btn-chart-zoom-out").addEventListener("click", function () {
      state.chartCtrl.zoomOut();
    });
    $("btn-chart-zoom-reset").addEventListener("click", function () {
      state.chartCtrl.resetZoom();
    });

    // Nút "Đồng bộ lên LCD": đẩy cấu hình metric & khoảng thời gian xuống backend để vẽ lại `chart.bin` cho LCD 2.4".
    $("btn-chart-push-lcd").addEventListener("click", async function () {
      const btn = $("btn-chart-push-lcd");
      // Vì màn hình LCD 2.4" chỉ vẽ 1 đại lượng tại một thời điểm, nếu web đang ở chế độ "all" thì mặc định gửi "soil_humidity".
      const metric = state.chartMetric === "all" ? "soil_humidity" : state.chartMetric;
      const val =
        state.chartRangeMode === "TIME"
          ? $("input-chart-time").value || "00:00:00"
          : $("input-chart-days").value || "1";
      setButtonBusy(btn, true);
      try {
        const res = await API.syncLcdChart(metric, state.chartRangeMode, val);
        showToast("Đã đồng bộ biểu đồ lên chart.bin LCD · " + res.data.latency_ms + " ms", "ok");
      } catch (err) {
        showToast("Không đồng bộ được biểu đồ LCD: " + err.message, "err");
      } finally {
        setButtonBusy(btn, false);
      }
    });
  }

  // =========================================================================
  // TAB CƠ SỞ DỮ LIỆU SQLITE (OVERVIEW, READINGS, WATERING LOG, RO SQL EXPLORER)
  // =========================================================================
  /**
   * Tải 4 chỉ số tổng quan của tệp SQLite WAL: tổng bản ghi cảm biến, tổng lượt tưới (tách Auto/Manual),
   * dung lượng file DB chính + file WAL và chế độ lưu trữ (retention days).
   */
  async function loadDbOverview() {
    try {
      const res = await API.getDbOverview();
      const d = res.data;
      $("db-readings-cnt").textContent = String(d.sensor_readings_count);
      $("db-watering-cnt").textContent =
        d.watering_log_count + " (A:" + d.watering_auto_count + " / M:" + d.watering_manual_count + ")";
      $("db-size-val").textContent = formatBytes(d.size_bytes) + " / WAL " + formatBytes(d.wal_bytes);
      $("db-mode-val").textContent = d.journal_mode + " · " + d.retention_days + " ngày";
    } catch (err) {
      showToast("Lỗi đọc tổng quan SQLite: " + err.message, "err");
    }
  }

  /**
   * Tải và dựng bảng `sensor_readings` theo bộ lọc (từ ngày, đến ngày, trạng thái mặt cây) và trang hiện tại.
   * Tạo DOM thuần bằng `createElement` + `textContent` (tuyệt đối không ghép chuỗi HTML) để chống XSS.
   */
  async function loadReadings() {
    const tbody = $("tbody-readings");
    try {
      const res = await API.getReadings({
        page: state.readingsPage,
        pageSize: 15,
        from: $("filter-from-date").value,
        to: $("filter-to-date").value,
        faceState: $("filter-face").value,
        sortOrder: "desc",
      });
      // Xóa các dòng cũ trước khi dựng lại bảng.
      clearChildren(tbody);
      if (!res.data || res.data.length === 0) {
        // Hiển thị 1 dòng trạng thái rỗng gộp đủ 6 cột.
        const tr = document.createElement("tr");
        const td = document.createElement("td");
        td.colSpan = 6;
        td.className = "empty-state";
        td.textContent = "Không có bản ghi cảm biến phù hợp bộ lọc.";
        tr.appendChild(td);
        tbody.appendChild(tr);
      } else {
        // Duyệt từng bản ghi và tạo 6 ô `<td>` an toàn bằng `textContent`.
        res.data.forEach(function (r) {
          const tr = document.createElement("tr");
          [
            r.id,
            r.timestamp.replace("T", " "),
            r.temperature.toFixed(1),
            r.air_humidity.toFixed(1),
            r.soil_humidity.toFixed(1),
            FACE_LABELS[r.face_state] || String(r.face_state),
          ].forEach(function (val, idx) {
            const td = document.createElement("td");
            // 5 cột đầu là số/thời gian -> áp dụng class `tabular` (monospace đều cột) để dễ so sánh theo hàng dọc.
            if (idx < 5) td.className = "tabular";
            td.textContent = String(val);
            tr.appendChild(td);
          });
          tbody.appendChild(tr);
        });
      }
      // Cập nhật thông tin phân trang và khóa nút Trước/Sau khi ở trang biên.
      const pg = res.pagination;
      state.readingsTotalPages = pg.totalPages;
      $("readings-page-info").textContent =
        "Trang " + pg.page + " / " + pg.totalPages + " · Tổng " + pg.totalItems + " bản ghi";
      $("btn-readings-prev").disabled = pg.page <= 1;
      $("btn-readings-next").disabled = pg.page >= pg.totalPages;
    } catch (err) {
      showToast("Lỗi tải bảng sensor_readings: " + err.message, "err");
    }
  }

  /**
   * Tải và dựng bảng `watering_log` theo bộ lọc chế độ (`AUTO`/`MANUAL`) và nguồn điều khiển
   * (`WEB`, `HMI`, `TCP`, `WEB_ESTOP`), sử dụng DOM API an toàn chống XSS.
   */
  async function loadWateringLog() {
    const tbody = $("tbody-watering");
    try {
      const res = await API.getWateringLog({
        page: state.wateringPage,
        pageSize: 15,
        mode: $("filter-water-mode").value,
        source: $("filter-water-source").value,
        sortOrder: "desc",
      });
      clearChildren(tbody);
      if (!res.data || res.data.length === 0) {
        const tr = document.createElement("tr");
        const td = document.createElement("td");
        td.colSpan = 7;
        td.className = "empty-state";
        td.textContent = "Chưa có nhật ký tưới nào khớp bộ lọc.";
        tr.appendChild(td);
        tbody.appendChild(tr);
      } else {
        res.data.forEach(function (r) {
          const tr = document.createElement("tr");
          [
            r.id,
            r.start_time.replace("T", " "),
            r.end_time ? r.end_time.replace("T", " ") : "--",
            formatDuration(r.duration_sec),
            r.mode,
            r.source,
            r.trigger_humidity !== null ? r.trigger_humidity.toFixed(1) : "--",
          ].forEach(function (val, idx) {
            const td = document.createElement("td");
            // Gắn font chữ số thẳng hàng (`tabular`) cho các cột ID, thời gian, thời lượng và độ ẩm đất kích hoạt.
            if (idx === 0 || idx === 1 || idx === 2 || idx === 3 || idx === 6) td.className = "tabular";
            td.textContent = String(val);
            tr.appendChild(td);
          });
          tbody.appendChild(tr);
        });
      }
      // Cập nhật thanh phân trang nhật ký tưới.
      const pg = res.pagination;
      state.wateringTotalPages = pg.totalPages;
      $("watering-page-info").textContent =
        "Trang " + pg.page + " / " + pg.totalPages + " · Tổng " + pg.totalItems + " lượt";
      $("btn-watering-prev").disabled = pg.page <= 1;
      $("btn-watering-next").disabled = pg.page >= pg.totalPages;
    } catch (err) {
      showToast("Lỗi tải watering_log: " + err.message, "err");
    }
  }

  /**
   * Thực thi câu lệnh SQL chỉ đọc nhập trong `#sql-editor` qua `/api/db/query`.
   * Tự động dựng tiêu đề cột (`<thead>`) và các dòng kết quả (`<tbody>`) động theo kết quả trả về,
   * dùng 100% `createElement` + `textContent` để đảm bảo dữ liệu bất kỳ từ DB không thể thực thi mã HTML/JS.
   */
  async function runSqlExplorer() {
    const btn = $("btn-run-sql");
    const errBox = $("sql-error-box");
    const thead = $("thead-sql");
    const tbody = $("tbody-sql");
    const sql = $("sql-editor").value;

    // Ẩn khung báo lỗi cũ và khóa nút trong lúc backend thực thi truy vấn.
    errBox.hidden = true;
    setButtonBusy(btn, true);
    try {
      const res = await API.runReadonlySql(sql);
      const d = res.data;
      // Hiển thị số dòng, thời gian chạy (ms) và thông báo cắt bớt nếu vượt trần 500 dòng.
      $("sql-run-meta").textContent =
        d.rowCount + " dòng · " + d.elapsedMs + " ms" + (d.truncated ? " (cắt tại " + d.maxRows + ")" : "");

      // Xóa bảng kết quả cũ và dựng hàng tiêu đề cột mới theo `d.columns`.
      clearChildren(thead);
      clearChildren(tbody);
      if (d.columns.length > 0) {
        const hr = document.createElement("tr");
        d.columns.forEach(function (col) {
          const th = document.createElement("th");
          th.textContent = col;
          hr.appendChild(th);
        });
        thead.appendChild(hr);
      }

      if (d.rows.length === 0) {
        // Truy vấn hợp lệ nhưng không khớp bản ghi nào.
        const tr = document.createElement("tr");
        const td = document.createElement("td");
        td.colSpan = Math.max(1, d.columns.length);
        td.className = "empty-state";
        td.textContent = "Truy vấn thành công — 0 dòng trả về.";
        tr.appendChild(td);
        tbody.appendChild(tr);
      } else {
        // Dựng từng dòng và từng ô kết quả; giá trị NULL trong SQL hiển thị rõ là chuỗi "NULL".
        d.rows.forEach(function (row) {
          const tr = document.createElement("tr");
          row.forEach(function (cell) {
            const td = document.createElement("td");
            td.className = "tabular";
            td.textContent = cell === null || cell === undefined ? "NULL" : String(cell);
            tr.appendChild(td);
          });
          tbody.appendChild(tr);
        });
      }
    } catch (err) {
      // Nếu backend từ chối câu lệnh (VD: DROP/DELETE/INSERT/multi-statement hoặc sai cú pháp SQL):
      // hiển thị hộp lỗi có mã lỗi cụ thể (`[SQL_FORBIDDEN] ...` / `[SQL_ERROR] ...`).
      errBox.hidden = false;
      errBox.textContent = "[" + (err.code || "ERROR") + "] " + err.message;
      $("sql-run-meta").textContent = "Truy vấn bị từ chối";
    } finally {
      setButtonBusy(btn, false);
    }
  }

  /**
   * Tải đồng thời cả 3 khu vực dữ liệu của Tab SQLite (tổng quan, bảng cảm biến, nhật ký tưới).
   */
  function loadDbAll() {
    state.dbLoadedOnce = true;
    loadDbOverview();
    loadReadings();
    loadWateringLog();
  }

  /**
   * Khởi tạo toàn bộ tương tác trong Tab CSDL SQLite: chuyển 3 sub-tab, bộ lọc + phân trang cho 2 bảng,
   * các nút SQL Preset mẫu và phím tắt `Ctrl+Enter` (Windows/Linux) / `Cmd+Enter` (macOS) để chạy SQL nhanh.
   */
  function initDatabaseTab() {
    // Chuyển đổi giữa 3 sub-panel: `sensor_readings`, `watering_log` và `SQL Explorer`.
    document.querySelectorAll("[data-db-subtab]").forEach(function (btn) {
      btn.addEventListener("click", function () {
        const target = btn.getAttribute("data-db-subtab");
        document.querySelectorAll("[data-db-subtab]").forEach(function (b) {
          const active = b === btn;
          b.classList.toggle("is-active", active);
          b.setAttribute("aria-selected", active ? "true" : "false");
        });
        $("db-panel-readings").hidden = target !== "readings";
        $("db-panel-watering").hidden = target !== "watering";
        $("db-panel-sql").hidden = target !== "sql";
      });
    });

    // Nút làm mới toàn bộ thống kê và bảng DB.
    $("btn-refresh-db").addEventListener("click", loadDbAll);
    // Áp dụng bộ lọc cho `sensor_readings` (luôn quay về trang 1).
    $("btn-apply-readings-filter").addEventListener("click", function () {
      state.readingsPage = 1;
      loadReadings();
    });
    // Xóa sạch điều kiện lọc `sensor_readings` và tải lại từ trang 1.
    $("btn-clear-readings-filter").addEventListener("click", function () {
      $("filter-from-date").value = "";
      $("filter-to-date").value = "";
      $("filter-face").value = "";
      state.readingsPage = 1;
      loadReadings();
    });
    // Chuyển trang trước / trang sau của bảng `sensor_readings`.
    $("btn-readings-prev").addEventListener("click", function () {
      if (state.readingsPage > 1) {
        state.readingsPage -= 1;
        loadReadings();
      }
    });
    $("btn-readings-next").addEventListener("click", function () {
      if (state.readingsPage < state.readingsTotalPages) {
        state.readingsPage += 1;
        loadReadings();
      }
    });

    // Bộ lọc và phân trang cho bảng `watering_log`.
    $("btn-apply-watering-filter").addEventListener("click", function () {
      state.wateringPage = 1;
      loadWateringLog();
    });
    $("btn-watering-prev").addEventListener("click", function () {
      if (state.wateringPage > 1) {
        state.wateringPage -= 1;
        loadWateringLog();
      }
    });
    $("btn-watering-next").addEventListener("click", function () {
      if (state.wateringPage < state.wateringTotalPages) {
        state.wateringPage += 1;
        loadWateringLog();
      }
    });

    // Nút chọn câu SQL mẫu: điền câu lệnh từ `SQL_PRESETS` vào `#sql-editor` và chạy ngay lập tức.
    document.querySelectorAll("[data-sql-preset]").forEach(function (btn) {
      btn.addEventListener("click", function () {
        const key = btn.getAttribute("data-sql-preset");
        if (SQL_PRESETS[key]) {
          $("sql-editor").value = SQL_PRESETS[key];
          runSqlExplorer();
        }
      });
    });
    // Nút bấm chạy câu lệnh SQL hiện tại trong editor.
    $("btn-run-sql").addEventListener("click", runSqlExplorer);
    // Phím tắt tiện dụng `Ctrl+Enter` (hoặc `Cmd+Enter` trên macOS) ngay trong ô soạn thảo SQL.
    $("sql-editor").addEventListener("keydown", function (evt) {
      if ((evt.ctrlKey || evt.metaKey) && evt.key === "Enter") {
        evt.preventDefault(); // Không chèn ký tự xuống dòng vào textarea.
        runSqlExplorer();
      }
    });
  }

  // =========================================================================
  // KHỞI ĐỘNG ỨNG DỤNG (BOOTSTRAP)
  // =========================================================================
  /**
   * Điểm vào chính sau khi DOM sẵn sàng: khởi tạo lần lượt từng phân hệ,
   * gắn sự kiện cho các nút điều khiển/LCD/topbar và khởi động vòng polling 2s.
   */
  function init() {
    initTheme();
    initTabs();
    initCharts();
    initDatabaseTab();

    // Gắn bộ xử lý điều khiển bơm/chế độ/E-STOP cho mọi nút mang thuộc tính `data-action`.
    document.querySelectorAll("[data-action]").forEach(function (btn) {
      btn.addEventListener("click", function () {
        handleControlClick(btn);
      });
    });

    // Gắn bộ xử lý bàn phím ảo LCD cho 4 nút mang thuộc tính `data-hmi-btn` (UP/DOWN/OK/ESC).
    document.querySelectorAll("[data-hmi-btn]").forEach(function (btn) {
      btn.addEventListener("click", function () {
        handleHmiKeyClick(btn);
      });
    });

    // Nút kiểm tra lại sức khỏe các tiến trình trong Tab Điều khiển.
    $("btn-check-health").addEventListener("click", function () {
      loadHealth().then(function () {
        showToast("Đã cập nhật trạng thái dịch vụ hệ thống", "info");
      });
    });

    // Nút làm mới thủ công trên Topbar: luôn kéo `/api/live`, đồng thời cập nhật dữ liệu riêng của tab đang mở.
    $("btn-refresh-now").addEventListener("click", function () {
      pollLiveOnce();
      if (state.activeTab === "charts") loadChartData();
      if (state.activeTab === "database") loadDbAll();
      if (state.activeTab === "control") loadHealth();
      showToast("Đã làm mới dữ liệu trực tiếp", "info");
    });

    // Nút Tạm dừng / Tiếp tục luồng cập nhật live 2 giây trên Topbar.
    $("btn-stream-toggle").addEventListener("click", function () {
      state.streamPaused = !state.streamPaused;
      const btn = $("btn-stream-toggle");
      btn.setAttribute("aria-pressed", state.streamPaused ? "true" : "false");
      $("stream-toggle-label").textContent = state.streamPaused ? "Đang tạm dừng" : "Đang live";
      showToast(state.streamPaused ? "Đã tạm dừng tự động làm mới 2s" : "Đã bật lại luồng live 2s", "info");
    });

    // Page Visibility API: ngay khi người dùng quay lại tab trình duyệt sau khi thu nhỏ/chuyển tab,
    // gọi ngay `pollLiveOnce()` để cập nhật số liệu mới nhất mà không cần chờ hết chu kỳ 2 giây.
    document.addEventListener("visibilitychange", function () {
      if (!document.hidden && !state.streamPaused) {
        pollLiveOnce();
      }
    });

    // Khởi động chu kỳ polling 2 giây.
    startPolling();
  }

  // Đảm bảo chỉ chạy `init()` sau khi cây DOM đã phân tích xong (tương thích cả khi dùng `defer` hay tải đồng bộ).
  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", init);
  } else {
    init();
  }
})();
