/*
 * ============================================================================
 * CE224 Web HMI — Biểu Đồ SVG Tương Tác Offline-First & Hỗ Trợ Accessibility
 * File: web_flask/static/js/chart.js
 * ============================================================================
 * Mục đích:
 *   - Vẽ biểu đồ đường (Line + Area) lịch sử cảm biến hoàn toàn bằng SVG thuần,
 *     KHÔNG phụ thuộc thư viện CDN bên ngoài (hoạt động 100% offline trên mạng LAN
 *     của Orange Pi Zero 3W).
 *   - Hỗ trợ đầy đủ 2 chế độ vẽ:
 *       1) Đơn đại lượng (`soil_humidity`, `temperature`, `air_humidity`): có vùng
 *          tô nền mờ (area fill) và đường ngưỡng cảnh báo (khô 30%, nóng 35°C).
 *       2) Đa đại lượng (`all`): chồng 3 đường cùng lúc để so sánh tương quan.
 *   - Hỗ trợ tương tác mượt mà bằng chuột/cảm ứng (`pointermove`, `pointerdown`)
 *     và bàn phím (`ArrowLeft`/`ArrowRight`, `+`/`-`/`0`) với thanh crosshair soi
 *     từng mốc dữ liệu và phóng to/thu nhỏ neo theo dữ liệu mới nhất.
 *   - Toàn bộ phần tử SVG được tạo an toàn bằng `createElementNS` + `textContent`
 *     (không dùng `innerHTML`, chống XSS tuyệt đối).
 * ============================================================================
 */

/*
 * Đóng gói trong IIFE để giữ biến cấu hình và hàm tiện ích riêng tư,
 * chỉ xuất nhà máy khởi tạo `window.Ce224Chart = { create: createChartController }`.
 */
(function (global) {
  "use strict";

  // URI Namespace bắt buộc của chuẩn SVG XML; nếu dùng `document.createElement` thông thường
  // trình duyệt sẽ tạo thẻ HTML không xác định và không hiển thị hình đồ họa SVG.
  const SVG_NS = "http://www.w3.org/2000/svg";
  // Kích thước hệ tọa độ ảo `viewBox="0 0 880 330"` của SVG (co giãn responsive theo khung chứa).
  const VIEW_W = 880;
  const VIEW_H = 330;
  // Khoảng lề (padding) quanh vùng vẽ biểu đồ: chừa chỗ cho nhãn trục Y bên trái (56px),
  // nhãn thời gian trục X bên dưới (48px), và khoảng thoáng trên/phải tránh cắt nét vẽ.
  const PAD = { top: 24, right: 44, bottom: 48, left: 56 };

  /**
   * Tạo một phần tử SVG thuộc đúng SVG Namespace, gán thuộc tính và nội dung văn bản an toàn.
   *
   * @param {string} tag    - Tên thẻ SVG (VD: "line", "path", "circle", "text").
   * @param {Object} attrs  - Bảng thuộc tính SVG cần gán (VD: `{ x1, y1, class }`).
   * @param {string|number} [text] - Nội dung chữ bên trong thẻ (nếu là thẻ `<text>`).
   * @returns {SVGElement} Phần tử SVG đã cấu hình sẵn.
   */
  function svgEl(tag, attrs, text) {
    // Khởi tạo node DOM trong không gian tên SVG.
    const el = document.createElementNS(SVG_NS, tag);
    if (attrs) {
      // Duyệt từng khóa thuộc tính và ép sang chuỗi để gọi `setAttribute`.
      Object.keys(attrs).forEach(function (k) {
        el.setAttribute(k, String(attrs[k]));
      });
    }
    // Gán nội dung chữ bằng `textContent` (không phân tích HTML, an toàn chống XSS).
    if (text !== undefined && text !== null) {
      el.textContent = String(text);
    }
    return el;
  }

  /**
   * Xóa sạch toàn bộ phần tử con của một node SVG trước khi vẽ lại khung hình mới.
   * Dùng vòng lặp `removeChild` thay vì `innerHTML = ""` để an toàn và chuẩn DOM.
   */
  function clearEl(el) {
    while (el.firstChild) {
      el.removeChild(el.firstChild);
    }
  }

  /**
   * Rút gọn chuỗi thời gian ISO (`YYYY-MM-DDTHH:MM:SS`) để hiển thị gọn trên trục X.
   *
   * @param {string} ts       - Chuỗi timestamp đầy đủ từ SQLite/Backend.
   * @param {boolean} multiDay - `true` nếu đang xem nhiều ngày (chế độ DAYS), `false` nếu trong hôm nay (TIME).
   * @returns {string} Dạng `"DD/MM HH:MM"` (nhiều ngày) hoặc `"HH:MM:SS"` (trong ngày).
   */
  function formatShortTs(ts, multiDay) {
    if (!ts) return "";
    // Chế độ nhiều ngày: cắt ngày (8..10), tháng (5..7) và giờ:phút (11..16).
    if (multiDay && ts.length >= 16) {
      return ts.slice(8, 10) + "/" + ts.slice(5, 7) + " " + ts.slice(11, 16);
    }
    // Chế độ trong ngày: lấy phần giờ:phút:giây (11..19).
    return ts.length >= 19 ? ts.slice(11, 19) : ts;
  }

  /**
   * Khởi tạo bộ điều khiển biểu đồ SVG tương tác cho một cặp `<svg>` và khung `.chart-stage`.
   *
   * @param {SVGSVGElement} svgElement   - Phần tử `<svg id="history-chart-svg">` để vẽ đồ họa.
   * @param {HTMLElement} stageElement   - Khung chứa focusable (`tabindex="0"`) nhận sự kiện bàn phím.
   * @param {Function} onInspect         - Callback `(tsText, valText)` cập nhật thanh tooltip bên dưới biểu đồ.
   * @returns {Object} Giao diện điều khiển `{ setData, zoomIn, zoomOut, resetZoom }`.
   */
  function createChartController(svgElement, stageElement, onInspect) {
    // Trạng thái nội bộ của phiên biểu đồ hiện tại (closure riêng cho từng instance).
    const state = {
      raw: null,       // Dữ liệu gốc nhận từ `/api/charts` (chứa timestamps, values/series, metric, rangeMode...).
      zoomLevel: 1,    // Hệ số phóng to hiện tại (1 = toàn bộ dải, tối đa 8x).
      activeIdx: -1,   // Chỉ số điểm đang được crosshair soi trong lát cắt hiện tại (-1 = mặc định điểm cuối cùng).
      sliceStart: 0,   // Chỉ số bắt đầu của cửa sổ zoom trong mảng `raw.timestamps`.
      sliceEnd: 0,     // Chỉ số kết thúc (exclusive) của cửa sổ zoom.
    };

    /**
     * Tính cửa sổ chỉ số `[start, end)` cần hiển thị dựa trên tổng số mẫu và mức `zoomLevel`.
     * Luôn neo về phía cuối (các mẫu mới nhất) và đảm bảo hiển thị tối thiểu 4 điểm để đường có ý nghĩa.
     */
    function getVisibleIndices(total) {
      if (total <= 1) return { start: 0, end: total };
      // Độ rộng lát cắt giảm dần khi zoomLevel tăng, nhưng không ít hơn 4 điểm.
      const span = Math.max(4, Math.ceil(total / state.zoomLevel));
      // Neo về bên phải (`total`) để người dùng luôn phóng to vào diễn biến gần nhất.
      const start = Math.max(0, total - span);
      return { start: start, end: total };
    }

    /**
     * Vẽ trạng thái rỗng khi khoảng thời gian lọc không có bản ghi nào trong SQLite.
     */
    function renderEmpty(msg) {
      clearEl(svgElement);
      // Đặt dòng thông báo căn giữa khung viewBox.
      svgElement.appendChild(
        svgEl(
          "text",
          {
            x: VIEW_W / 2,
            y: VIEW_H / 2,
            "text-anchor": "middle",
            class: "chart-axis-text",
          },
          msg
        )
      );
      // Đồng bộ thanh tooltip về trạng thái chưa có điểm dữ liệu.
      if (onInspect) onInspect("Không có điểm dữ liệu", "--");
    }

    /**
     * Tự động tính miền giá trị trục Y (`min`, `max`) bao trọn tất cả chuỗi số liệu đang vẽ,
     * cộng thêm lề thoáng 12% để đường đồ thị không bị dính sát cạnh trên/dưới.
     */
    function computeRange(seriesList) {
      let minV = Infinity;
      let maxV = -Infinity;
      // Quét toàn bộ giá trị hữu hạn của tất cả các đường đang hiển thị.
      seriesList.forEach(function (s) {
        s.values.forEach(function (v) {
          if (typeof v === "number" && Number.isFinite(v)) {
            if (v < minV) minV = v;
            if (v > maxV) maxV = v;
          }
        });
      });
      // Fallback về dải 0..100 nếu tất cả giá trị đều null/NaN.
      if (!Number.isFinite(minV) || !Number.isFinite(maxV)) {
        return { min: 0, max: 100 };
      }
      // Nếu dữ liệu gần như phẳng (biên độ < 2), mở rộng tối thiểu ±2 đơn vị để biểu đồ dễ đọc.
      if (maxV - minV < 2) {
        minV -= 2;
        maxV += 2;
      } else {
        // Ngược lại thêm biên độ đệm 12% ở cả hai đầu trên và dưới.
        const margin = (maxV - minV) * 0.12;
        minV -= margin;
        maxV += margin;
      }
      // Làm tròn xuống/lên về số nguyên để các mốc chia lưới trục Y đẹp mắt.
      return { min: Math.floor(minV), max: Math.ceil(maxV) };
    }

    /**
     * Hàm kết xuất chính: vẽ lại toàn bộ lưới trục Y, đường ngưỡng, trục X, vùng tô nền,
     * các đường dữ liệu, thanh crosshair và điểm tròn đang soi theo `state` hiện hành.
     */
    function render() {
      const data = state.raw;
      // Nếu chưa có dữ liệu hoặc mảng thời gian rỗng -> hiển thị thông báo trống.
      if (!data || !data.timestamps || data.timestamps.length === 0) {
        renderEmpty("Chưa có dữ liệu trong khoảng thời gian đã chọn.");
        return;
      }

      // Tính cửa sổ lát cắt theo mức zoom hiện tại và lưu vào `state` để handler chuột/phím dùng lại.
      const total = data.timestamps.length;
      const win = getVisibleIndices(total);
      state.sliceStart = win.start;
      state.sliceEnd = win.end;

      // Cắt mảng nhãn thời gian trong cửa sổ đang xem.
      const tsSlice = data.timestamps.slice(win.start, win.end);
      const count = tsSlice.length;
      // Nếu xem theo chế độ nhiều ngày (DAYS), trục X sẽ hiện thêm ngày/tháng.
      const multiDay = data.rangeMode === "DAYS";

      // Chuẩn hóa danh sách các chuỗi (series) cần vẽ: 3 đường chồng nhau hoặc 1 đường kèm vùng tô nền.
      const seriesList = [];
      if (data.metric === "all" && data.series) {
        // Chế độ "Tất cả (3 đường)": không tô area (`areaClass: ""`) để tránh che khuất nhau.
        seriesList.push({
          key: "soil_humidity",
          label: "Ẩm đất",
          unit: "%",
          lineClass: "chart-line chart-line-soil",
          areaClass: "",
          values: data.series.soil_humidity.slice(win.start, win.end),
        });
        seriesList.push({
          key: "temperature",
          label: "Nhiệt độ",
          unit: "°C",
          lineClass: "chart-line chart-line-temp",
          areaClass: "",
          values: data.series.temperature.slice(win.start, win.end),
        });
        seriesList.push({
          key: "air_humidity",
          label: "Ẩm KK",
          unit: "%",
          lineClass: "chart-line chart-line-air",
          areaClass: "",
          values: data.series.air_humidity.slice(win.start, win.end),
        });
      } else {
        // Chế độ đơn đại lượng: ánh xạ tên metric sang cặp class CSS [đường nét, vùng tô nền].
        const clsMap = {
          temperature: ["chart-line chart-line-temp", "chart-area-temp"],
          air_humidity: ["chart-line chart-line-air", "chart-area-air"],
          soil_humidity: ["chart-line chart-line-soil", "chart-area-soil"],
        };
        // Lấy cặp class tương ứng (mặc định fallback về màu độ ẩm đất).
        const pair = clsMap[data.metric] || clsMap.soil_humidity;
        seriesList.push({
          key: data.metric,
          label: data.label || data.metric,
          unit: data.unit || "",
          lineClass: pair[0],
          areaClass: pair[1],
          values: (data.values || []).slice(win.start, win.end),
        });
      }

      // Tính miền trục Y và kích thước thực tế của vùng vẽ đồ thị bên trong phần lề `PAD`.
      const range = computeRange(seriesList);
      const plotW = VIEW_W - PAD.left - PAD.right;
      const plotH = VIEW_H - PAD.top - PAD.bottom;

      // Hàm nội suy tọa độ X theo chỉ số mẫu `i` (0 .. count-1); nếu chỉ có 1 điểm thì đặt giữa đồ thị.
      function xAt(i) {
        if (count <= 1) return PAD.left + plotW / 2;
        return PAD.left + (i / (count - 1)) * plotW;
      }

      // Hàm nội suy tọa độ Y theo giá trị đo `v` (trục Y SVG hướng xuống dưới nên đảo dấu `plotH - ratio * plotH`).
      // Dùng `Math.max(0.001, ...)` để tránh lỗi chia cho 0 khi max === min.
      function yAt(v) {
        const ratio = (v - range.min) / Math.max(0.001, range.max - range.min);
        return PAD.top + plotH - ratio * plotH;
      }

      // Xóa toàn bộ đồ họa cũ trước khi dựng cây SVG mới.
      clearEl(svgElement);

      // 1) Vẽ 5 đường lưới ngang và nhãn giá trị trên trục Y (chia làm 4 khoảng đều nhau).
      for (let g = 0; g <= 4; g++) {
        // g = 0 ứng với đỉnh trên cùng (range.max), g = 4 ứng với đáy dưới cùng (range.min).
        const val = range.min + ((range.max - range.min) * (4 - g)) / 4;
        const y = PAD.top + (plotH * g) / 4;
        svgElement.appendChild(
          svgEl("line", { x1: PAD.left, y1: y, x2: VIEW_W - PAD.right, y2: y, class: "chart-grid-line" })
        );
        svgElement.appendChild(
          svgEl(
            "text",
            { x: PAD.left - 8, y: y + 4, "text-anchor": "end", class: "chart-axis-text" },
            val.toFixed(1)
          )
        );
      }

      // 2) Vẽ đường ngưỡng cảnh báo (Threshold Guide Line) khi xem đơn đại lượng và ngưỡng nằm trong miền Y:
      //    - Độ ẩm đất: ngưỡng khô 30% (khớp logic chuyển mặt SAD / kích tưới AUTO trên ESP32).
      //    - Nhiệt độ: ngưỡng nóng 35°C (khớp logic chuyển mặt HOT trên LCD/Web).
      if (data.metric === "soil_humidity" && range.min <= 30 && range.max >= 30) {
        const yDry = yAt(30);
        svgElement.appendChild(
          svgEl("line", {
            x1: PAD.left,
            y1: yDry,
            x2: VIEW_W - PAD.right,
            y2: yDry,
            class: "chart-threshold-line",
            stroke: "var(--color-destructive)", // Màu đỏ cảnh báo theo design token.
          })
        );
        svgElement.appendChild(
          svgEl(
            "text",
            { x: VIEW_W - PAD.right - 4, y: yDry - 5, "text-anchor": "end", class: "chart-axis-text" },
            "Ngưỡng khô 30%"
          )
        );
      } else if (data.metric === "temperature" && range.min <= 35 && range.max >= 35) {
        const yHot = yAt(35);
        svgElement.appendChild(
          svgEl("line", {
            x1: PAD.left,
            y1: yHot,
            x2: VIEW_W - PAD.right,
            y2: yHot,
            class: "chart-threshold-line",
            stroke: "var(--telemetry-temp)", // Màu cam nhiệt độ theo design token.
          })
        );
        svgElement.appendChild(
          svgEl(
            "text",
            { x: VIEW_W - PAD.right - 4, y: yHot - 5, "text-anchor": "end", class: "chart-axis-text" },
            "Ngưỡng nóng 35°C"
          )
        );
      }

      // 3) Vẽ tối đa 6 nhãn thời gian chia đều trên trục X; căn lề hai biên ("start"/"end") để chữ không bị tràn mép.
      const xTicks = Math.min(6, count);
      for (let t = 0; t < xTicks; t++) {
        const idx = xTicks === 1 ? 0 : Math.round((t * (count - 1)) / (xTicks - 1));
        const x = xAt(idx);
        const anchor = xTicks === 1 ? "middle" : t === 0 ? "start" : t === xTicks - 1 ? "end" : "middle";
        svgElement.appendChild(
          svgEl(
            "text",
            { x: x, y: VIEW_H - 16, "text-anchor": anchor, class: "chart-axis-text" },
            formatShortTs(tsSlice[idx], multiDay)
          )
        );
      }

      // 4) Vẽ lớp vùng tô nền (area) trước và đường nối (line) đè lên trên cho từng chuỗi dữ liệu.
      seriesList.forEach(function (s) {
        // Tính trước toàn bộ mảng cặp tọa độ [x, y] của từng mẫu trong lát cắt.
        const coords = [];
        for (let i = 0; i < count; i++) {
          coords.push([xAt(i), yAt(s.values[i])]);
        }
        // Dựng chuỗi lệnh SVG Path: điểm đầu dùng "M x y" (MoveTo), các điểm sau dùng "L x y" (LineTo).
        const dLine = coords
          .map(function (pt, idx) {
            return (idx === 0 ? "M " : "L ") + pt[0].toFixed(1) + " " + pt[1].toFixed(1);
          })
          .join(" ");

        // Nếu ở chế độ đơn đại lượng và có >= 2 điểm: khép kín đa giác xuống đường đáy `baseY` bằng lệnh "Z" để tô vùng nền mờ.
        if (s.areaClass && coords.length > 1) {
          const baseY = (PAD.top + plotH).toFixed(1);
          const dArea =
            dLine +
            " L " +
            coords[coords.length - 1][0].toFixed(1) +
            " " +
            baseY +
            " L " +
            coords[0][0].toFixed(1) +
            " " +
            baseY +
            " Z";
          svgElement.appendChild(svgEl("path", { d: dArea, class: s.areaClass }));
        }
        // Vẽ đường chính đè lên trên lớp nền.
        svgElement.appendChild(svgEl("path", { d: dLine, class: s.lineClass }));
      });

      // 5) Vẽ thanh dóng dọc (Crosshair) và các chấm tròn nổi bật tại điểm đang soi (`inspectIdx`).
      // Nếu `state.activeIdx` chưa chọn hoặc vượt biên sau khi zoom/tải mới -> tự chọn điểm mới nhất (`count - 1`).
      const inspectIdx =
        state.activeIdx >= 0 && state.activeIdx < count ? state.activeIdx : count - 1;
      state.activeIdx = inspectIdx;
      const cx = xAt(inspectIdx);
      svgElement.appendChild(
        svgEl("line", { x1: cx, y1: PAD.top, x2: cx, y2: PAD.top + plotH, class: "chart-crosshair" })
      );

      // Vẽ chấm tròn đánh dấu trên từng đường và gom chuỗi hiển thị cho thanh tooltip.
      const parts = [];
      seriesList.forEach(function (s) {
        const val = s.values[inspectIdx];
        const cy = yAt(val);
        // Chọn màu tô chấm tròn khớp với biến CSS của từng kênh cảm biến.
        const fillVar =
          s.key === "temperature"
            ? "var(--telemetry-temp)"
            : s.key === "air_humidity"
            ? "var(--telemetry-air)"
            : "var(--telemetry-soil)";
        svgElement.appendChild(
          svgEl("circle", { cx: cx, cy: cy, r: 5, fill: fillVar, class: "chart-point-active" })
        );
        parts.push(s.label + ": " + Number(val).toFixed(1) + s.unit);
      });

      // Gọi callback cập nhật thanh thông tin soi điểm bên dưới biểu đồ (`#chart-hover-ts` & `#chart-hover-val`).
      if (onInspect) {
        onInspect(
          "Mốc " + tsSlice[inspectIdx].replace("T", " ") + " (" + (inspectIdx + 1) + "/" + count + ")",
          parts.join("  |  ")
        );
      }
    }

    /**
     * Chuyển tọa độ con trỏ chuột/chạm màn hình (`evt.clientX`) thành chỉ số điểm dữ liệu gần nhất
     * và vẽ lại thanh crosshair nếu điểm được chọn thay đổi.
     */
    function inspectFromPointer(evt) {
      if (!state.raw || !state.raw.timestamps || state.raw.timestamps.length === 0) return;
      // Lấy hình chữ nhật hiển thị thực tế của thẻ `<svg>` trên màn hình (đơn vị CSS px).
      const rect = svgElement.getBoundingClientRect();
      if (rect.width <= 0) return;
      // Quy đổi vị trí X từ CSS px sang hệ tọa độ ảo `VIEW_W` (880) của SVG.
      const relX = ((evt.clientX - rect.left) / rect.width) * VIEW_W;
      const plotW = VIEW_W - PAD.left - PAD.right;
      const count = state.sliceEnd - state.sliceStart;
      if (count <= 1) return;
      // Chuẩn hóa tỉ lệ vào đoạn [0, 1] trong vùng vẽ rồi làm tròn ra chỉ số mẫu gần nhất.
      const ratio = Math.max(0, Math.min(1, (relX - PAD.left) / plotW));
      const idx = Math.round(ratio * (count - 1));
      // Chỉ render lại SVG khi con trỏ chuyển sang một mẫu khác (tối ưu hiệu năng CPU).
      if (idx !== state.activeIdx) {
        state.activeIdx = idx;
        render();
      }
    }

    // Đăng ký Pointer Events (hỗ trợ thống nhất cả chuột desktop, cảm ứng điện thoại và bút).
    svgElement.addEventListener("pointermove", inspectFromPointer);
    svgElement.addEventListener("pointerdown", inspectFromPointer);

    // Hỗ trợ điều hướng biểu đồ bằng bàn phím khi khung `#chart-stage` đang có focus (WCAG Keyboard Access):
    //   - ArrowLeft / ArrowRight: lùi / tiến từng mẫu dữ liệu.
    //   - "+" hoặc "=": phóng to ×1.5 (tối đa 8x).
    //   - "-": thu nhỏ ÷1.5 (tối thiểu 1x).
    //   - "0": đặt lại zoom về 1x.
    stageElement.addEventListener("keydown", function (evt) {
      const count = state.sliceEnd - state.sliceStart;
      if (count <= 0) return;
      if (evt.key === "ArrowLeft") {
        evt.preventDefault(); // Ngăn cuộn trang ngang khi nhấn mũi tên.
        state.activeIdx = Math.max(0, state.activeIdx - 1);
        render();
      } else if (evt.key === "ArrowRight") {
        evt.preventDefault();
        state.activeIdx = Math.min(count - 1, state.activeIdx + 1);
        render();
      } else if (evt.key === "+" || evt.key === "=") {
        evt.preventDefault();
        state.zoomLevel = Math.min(8, state.zoomLevel * 1.5);
        state.activeIdx = -1; // Đưa crosshair về điểm mới nhất sau khi đổi cửa sổ zoom.
        render();
      } else if (evt.key === "-") {
        evt.preventDefault();
        state.zoomLevel = Math.max(1, state.zoomLevel / 1.5);
        state.activeIdx = -1;
        render();
      } else if (evt.key === "0") {
        evt.preventDefault();
        state.zoomLevel = 1;
        state.activeIdx = -1;
        render();
      }
    });

    // Trả về đối tượng điều khiển công khai để `app.js` nạp dữ liệu và gắn với các nút Zoom trên toolbar.
    return {
      // Nạp bộ dữ liệu mới từ `/api/charts` và vẽ lại từ điểm cuối cùng.
      setData: function (chartData) {
        state.raw = chartData;
        state.activeIdx = -1;
        render();
      },
      // Phóng to cửa sổ thời gian gần nhất (bước nhân 1.5, giới hạn trần 8x).
      zoomIn: function () {
        state.zoomLevel = Math.min(8, state.zoomLevel * 1.5);
        state.activeIdx = -1;
        render();
      },
      // Thu nhỏ cửa sổ thời gian (bước chia 1.5, giới hạn sàn 1x).
      zoomOut: function () {
        state.zoomLevel = Math.max(1, state.zoomLevel / 1.5);
        state.activeIdx = -1;
        render();
      },
      // Đặt lại mức zoom mặc định 1x (hiển thị toàn bộ lát cắt đã tải).
      resetZoom: function () {
        state.zoomLevel = 1;
        state.activeIdx = -1;
        render();
      },
    };
  }

  // Xuất module ra biến toàn cục `window.Ce224Chart`.
  global.Ce224Chart = { create: createChartController };
})(window);
